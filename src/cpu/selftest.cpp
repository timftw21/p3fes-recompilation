#include "cpu/selftest.h"

#include <optional>

#include "cpu/arena.h"
#include "cpu/guest.h"

// EE Core Instruction Set Manual and VU User's Manual describe the instruction cases below.
// knowledge/fp_semantics.md links the real-console captures used for hardware-specific expected values.

namespace p3fes::cpu {

namespace {

struct Cases {
    const CheckFn& check;
    bool all = true;

    void operator()(std::string_view name, bool ok, std::string_view detail = {}) { all &= check(name, ok, detail); }

    template <class T>
    void equal(std::string_view name, T got, T want) {
        (*this)(name, got == want, std::format("got 0x{:x}, want 0x{:x}", got, want));
    }
};

V128 words(u32 a, u32 b, u32 c, u32 d) { return as<V128>(U32x4{a, b, c, d}); }
V128 halves(u16 a, u16 b, u16 c, u16 d, u16 e, u16 f, u16 g, u16 h) { return as<V128>(U16x8{a, b, c, d, e, f, g, h}); }
std::string show(V128 v) {
    return std::format("{:08x}_{:08x}_{:08x}_{:08x}", as<U32x4>(v)[3], as<U32x4>(v)[2], as<U32x4>(v)[1],
                       as<U32x4>(v)[0]);
}
bool same(V128 a, V128 b) { return a[0] == b[0] && a[1] == b[1]; }

// The stop `f` raises, if any.
template <class F>
std::optional<GuestStop> stopped(F&& f) {
    try {
        f();
    } catch (const GuestStop& s) {
        return s;
    }
    return std::nullopt;
}

void check_vector(Cases& t, std::string_view name, V128 got, V128 want) {
    t(name, same(got, want), std::format("got {}, want {}", show(got), show(want)));
}

// ---- the arena ----

void test_arena(Cases& t, const fs::path& executable) {
    std::optional<Arena> arena;
    try {
        arena.emplace();
    } catch (const Failure& e) {
        t("arena: reserve the guest window", false, e.what());
        return;
    }
    t("arena: reserve the guest window", true);

    // Main RAM is one object seen at five addresses (ps2tek EE memory map; DESIGN.txt section 2).
    poke<u32>(0x2010'0000, 0xDEAD'BEEF);
    t("arena: a write at 0x20100000 is visible at every RAM mirror",
      peek<u32>(0x0010'0000) == 0xDEAD'BEEF && peek<u32>(0x3010'0000) == 0xDEAD'BEEF &&
          peek<u32>(0x8010'0000) == 0xDEAD'BEEF && peek<u32>(0xA010'0000) == 0xDEAD'BEEF);
    poke<u8>(0xA1FF'FFFF, 0x5A);
    t("arena: the last byte of RAM aliases at 0x01ffffff", peek<u8>(0x01FF'FFFF) == 0x5A);

    const Arena& a = *arena;
    t("arena: RAM is accessible",
      a.accessible(0x0000'0000, layout::kRamSize) && a.accessible(0x8000'0000, layout::kRamSize));
    t("arena: nothing follows the 32 MiB of RAM",
      !a.accessible(0x0200'0000, 1) && !a.accessible(0x01FF'FFFC, 8) && !a.accessible(0x2200'0000, 1));
    // The hardware register page, VU1's memory and the GS registers have no mapping (DESIGN.txt section 2).
    t("arena: 0x10000000 (hardware registers) is inaccessible",
      !a.accessible(0x1000'0000, 1) && !a.accessible(0x1000'F000, 4));
    t("arena: 0x11008000 (VU1 micro memory) is inaccessible",
      !a.accessible(0x1100'8000, 1) && !a.accessible(0x1100'C000, 1));
    t("arena: 0x12000000 (GS registers) is inaccessible", !a.accessible(0x1200'0000, 1));
    t("arena: VU0 micro and data memory are 4 KiB each",
      a.accessible(0x1100'0000, 0x1000) && !a.accessible(0x1100'0FFF, 2) && !a.accessible(0x1100'1000, 1) &&
          !a.accessible(0x1100'3FFF, 1) && a.accessible(0x1100'4000, 0x1000) && !a.accessible(0x1100'5000, 1));
    t("arena: the scratchpad is 16 KiB at 0x70000000",
      a.accessible(0x7000'0000, 0x4000) && !a.accessible(0x7000'3FFF, 2) && !a.accessible(0x6FFF'FFFF, 1) &&
          !a.accessible(0x7000'4000, 1));
    t("arena: the top of the address space and the BIOS ROM are inaccessible",
      !a.accessible(0xFFFF'FFFF, ~u64{0}) && !a.accessible(0xFFFF'FFFF, 1) && !a.accessible(0xBFC0'0000, 1) && !a.accessible(0x7000'0000, u64{1} << 32));
    poke<u32>(0x7000'0000, 0x1234'5678);
    poke<u32>(0x1100'4000, 0x9ABC'DEF0);
    t("arena: the scratchpad and VU0 data memory hold data separately from RAM",
      peek<u32>(0x7000'0000) == 0x1234'5678 && peek<u32>(0x1100'4000) == 0x9ABC'DEF0 && peek<u32>(0x0000'0000) == 0);

    // Unaligned helpers (MIPS III, LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR, little-endian): memory 0x1000 holds
    // the bytes 11 22 33 44 55 66 77 88.
    for (u32 i = 0; i < 8; ++i) poke<u8>(0x1000 + i, static_cast<u8>(0x11 * (i + 1)));
    t.equal<u64>("memory: lwl 0x1002 keeps rt's low byte", lwl(0xAABB'CCDD, 0x1002), 0x3322'11DD);
    t.equal<u64>("memory: lwl 0x1000", lwl(0xAABB'CCDD, 0x1000), 0x11BB'CCDD);
    t.equal<u64>("memory: lwl 0x1003 loads the whole word", lwl(0xAABB'CCDD, 0x1003), 0x4433'2211);
    poke<u32>(0x1010, 0x8000'0001);
    t.equal<u64>("memory: lwl sign-extends", lwl(0, 0x1013), 0xFFFF'FFFF'8000'0001ull);
    t.equal<u64>("memory: lwr 0x1002 keeps bits 63:32", lwr(0xFFFF'FFFF'AABB'CCDDull, 0x1002),
                 0xFFFF'FFFF'AABB'4433ull);
    t.equal<u64>("memory: lwr 0x1003", lwr(0xFFFF'FFFF'AABB'CCDDull, 0x1003), 0xFFFF'FFFF'AABB'CC44ull);
    t.equal<u64>("memory: lwr 0x1000 loads and sign-extends the whole word", lwr(0xFFFF'FFFF'AABB'CCDDull, 0x1000),
                 0x4433'2211);
    t.equal<u64>("memory: ldl 0x1003", ldl(0xFFEE'DDCC'BBAA'9988ull, 0x1003), 0x4433'2211'BBAA'9988ull);
    t.equal<u64>("memory: ldr 0x1003", ldr(0xFFEE'DDCC'BBAA'9988ull, 0x1003), 0xFFEE'DD88'7766'5544ull);
    poke<u32>(0x1020, 0x4433'2211);
    swl(0x1021, 0xAABB'CCDD);
    t.equal<u32>("memory: swl 0x1021 stores rt's high two bytes", peek<u32>(0x1020), 0x4433'AABB);
    poke<u32>(0x1020, 0x4433'2211);
    swr(0x1021, 0xAABB'CCDD);
    t.equal<u32>("memory: swr 0x1021 stores rt's low three bytes", peek<u32>(0x1020), 0xBBCC'DD11);
    poke<u64>(0x1040, 0x8877'6655'4433'2211ull);
    sdl(0x1043, 0xFFEE'DDCC'BBAA'9988ull);
    t.equal<u64>("memory: sdl 0x1043", peek<u64>(0x1040), 0x8877'6655'FFEE'DDCCull);
    poke<u64>(0x1040, 0x8877'6655'4433'2211ull);
    sdr(0x1043, 0xFFEE'DDCC'BBAA'9988ull);
    t.equal<u64>("memory: sdr 0x1043", peek<u64>(0x1040), 0xCCBB'AA99'8833'2211ull);

    // LQ and SQ ignore the low four address bits (DESIGN.txt section 2).
    for (u32 i = 0; i < 16; ++i) poke<u8>(0x2000 + i, static_cast<u8>(i));
    check_vector(t, "memory: lq 0x200b reads the quadword at 0x2000", lq(0x200B),
                 words(0x0302'0100, 0x0706'0504, 0x0B0A'0908, 0x0F0E'0D0C));
    sq(0x300F, words(1, 2, 3, 4));
    t("memory: sq 0x300f writes the quadword at 0x3000", peek<u32>(0x3000) == 1 && peek<u32>(0x300C) == 4);

    // Misaligned LH, LW, LD, SH, SW, SD stop with an address error.
    const auto bad_load = stopped([] { lw(0x1002, 0x0010'0004); });
    t("memory: a misaligned lw is an address error",
      bad_load && bad_load->reason == StopReason::AddressError && bad_load->pc == 0x0010'0004 &&
          bad_load->arg0 == 0x1002 && bad_load->arg1 == 4);
    const auto bad_store = stopped([] { sd(0x1004, 0, 0x0010'0008); });
    t("memory: a misaligned sd is an address error",
      bad_store && bad_store->reason == StopReason::AddressError && bad_store->arg1 == (8 | 0x100));
    t("memory: aligned accesses do not stop", !stopped([] {
          lh(0x1002, 0);
          lhu(0x1002, 0);
          lw(0x1004, 0);
          ld(0x1008, 0);
      }));

    // A four-byte LOAD with a BSS tail, followed by a separate zero-fill LOAD.
    std::vector<u8> elf(120);
    const auto put = [&]<class T>(size_t at, T value) { std::memcpy(elf.data() + at, &value, sizeof value); };
    std::memcpy(elf.data(), "\x7F" "ELF\1\1\1", 7);
    put(20, u32{1}); put(40, u16{52});
    put(16, u16{2}); put(18, u16{8}); put(28, u32{52}); put(42, u16{32}); put(44, u16{2});
    put(52, u32{1}); put(56, u32{116}); put(60, u32{0x4000}); put(68, u32{4}); put(72, u32{8});
    put(84, u32{1}); put(92, u32{0x5000}); put(104, u32{4}); put(116, u32{0xABCD});
    poke<u64>(0x4000, ~u64{0}); poke<u64>(0x5000, ~u64{0});
    arena->load_image(EeImage(elf));
    t("arena: LOAD clears its BSS tail and separate zero-fill segments",
      peek<u64>(0x4000) == 0xABCD && peek<u64>(0x5000) == 0xFFFFFFFF00000000ull);
    put(92, u32{0x01FFFFFE});
    poke<u32>(0x4000, 0x1234);
    bool rejected = false;
    try { arena->load_image(EeImage(elf)); } catch (const Failure&) { rejected = true; }
    t("arena: an invalid final LOAD leaves the first segment untouched", rejected && peek<u32>(0x4000) == 0x1234);

    if (!executable.empty()) {
        try {
            const EeImage image(read_file(executable));
            arena.value().load_image(image);
            // Compare through kseg1, a different mirror than the one the image was written through.
            const bool same_bytes = image.base() == 0x0010'0000 &&
                std::memcmp(host(0xA000'0000 + image.base()), image.image().data(), image.image().size()) == 0;
            t("arena: the executable's image loads at 0x00100000 and shows through the mirrors", same_bytes);
        } catch (const Failure& e) {
            t("arena: the executable's image loads at 0x00100000 and shows through the mirrors", false, e.what());
        }
    }
}

// ---- integer instructions ----

void test_integer(Cases& t) {
    // MIPS III: ADDU wraps and sign-extends; ADD traps on overflow.
    t.equal<u64>("integer: addu wraps into a sign-extended word", addu(0x7FFF'FFFF, 1), 0xFFFF'FFFF'8000'0000ull);
    const auto ov = stopped([] { add(0x7FFF'FFFF, 1, 0x0010'0010); });
    t("integer: add overflow stops", ov && ov->reason == StopReason::IntegerOverflow && ov->pc == 0x0010'0010);
    t("integer: add without overflow does not stop", !stopped([] { add(0xFFFF'FFFF'FFFF'FFFFull, 1, 0); }));
    t("integer: sub overflow stops", stopped([] { sub(0x8000'0000, 1, 0); }).has_value());
    t("integer: dadd overflow stops", stopped([] { dadd(0x7FFF'FFFF'FFFF'FFFFull, 1, 0); }).has_value());
    t("integer: dsub overflow stops", stopped([] { dsub(0x8000'0000'0000'0000ull, 1, 0); }).has_value());
    // Shifts take their count modulo 32 (SLL..SRAV) and 64 (DSLL..DSRAV).
    t.equal<u64>("integer: sll by 32 is sll by 0", sll(1, 32), 1);
    t.equal<u64>("integer: sra sign-extends", sra(0xFFFF'FFFF'8000'0000ull, 31), 0xFFFF'FFFF'FFFF'FFFFull);
    t.equal<u64>("integer: srl works on the low word", srl(0xFFFF'FFFF'8000'0000ull, 1), 0x4000'0000);
    t.equal<u64>("integer: dsra", dsra(0x8000'0000'0000'0000ull, 63), ~0ull);
    t.equal<u64>("integer: dsll by 64 is dsll by 0", dsll(3, 64), 3);
    // MULT and its family: 32-bit halves sign-extended (EE manual, MULT).
    const LoHi m = mult32(0x7FFF'FFFF, 2);
    t("integer: mult 0x7fffffff * 2", m.lo == 0xFFFF'FFFF'FFFF'FFFEull && m.hi == 0,
      std::format("{:x} {:x}", m.lo, m.hi));
    const LoHi mn = mult32(sx32(0xFFFF'FFFB), 3);
    t("integer: mult -5 * 3", mn.lo == 0xFFFF'FFFF'FFFF'FFF1ull && mn.hi == ~0ull);
    const LoHi mu = multu32(0xFFFF'FFFF, 0xFFFF'FFFF);
    t("integer: multu 0xffffffff squared", mu.lo == 1 && mu.hi == 0xFFFF'FFFF'FFFF'FFFEull);
    const LoHi ma = madd32(5, 0, 3, 4);
    t("integer: madd accumulates", ma.lo == 17 && ma.hi == 0);
    const LoHi mau = maddu32(0xFFFF'FFFF'FFFF'FFFFull, 0, 1, 1);
    t("integer: maddu carries into HI", mau.lo == 0 && mau.hi == 1, std::format("{:x} {:x}", mau.lo, mau.hi));
    // DIV and DIVU: results with no host trap. 7 / 2 is exact arithmetic; the zero and INT_MIN / -1 results are
    // F-INT-DIV, including the zero-divisor results seen in the EE multiply/divide captures.
    const LoHi d1 = div32(7, 2);
    t("integer: div 7 / 2", d1.lo == 3 && d1.hi == 1);
    const LoHi d2 = div32(sx32(0xFFFF'FFF9), 2);
    t("integer: div -7 / 2", d2.lo == 0xFFFF'FFFF'FFFF'FFFDull && d2.hi == ~0ull);
    const LoHi d3 = div32(sx32(0x8000'0000), ~0ull);
    t("integer: div INT_MIN / -1 (F-INT-DIV)", d3.lo == 0xFFFF'FFFF'8000'0000ull && d3.hi == 0);
    const LoHi d4 = div32(5, 0);
    t("integer: div 5 / 0 (F-INT-DIV)", d4.lo == ~0ull && d4.hi == 5);
    const LoHi d5 = div32(sx32(0xFFFF'FFFB), 0);
    t("integer: div -5 / 0 (F-INT-DIV)", d5.lo == 1 && d5.hi == 0xFFFF'FFFF'FFFF'FFFBull);
    const LoHi d6 = divu32(5, 0);
    t("integer: divu 5 / 0 (F-INT-DIV)", d6.lo == ~0ull && d6.hi == 5);
    const LoHi d7 = divu32(0xFFFF'FFFF, 2);
    t("integer: divu 0xffffffff / 2", d7.lo == 0x7FFF'FFFF && d7.hi == 1);
    // Traps and BREAK stop the run.
    const auto trap = stopped([] { teq(3, 3, 0x0010'0020); });
    t("integer: teq fires on equal operands", trap && trap->reason == StopReason::Trap);
    t("integer: tne does not fire on equal operands", !stopped([] { tne(3, 3, 0); }));
    t("integer: tge is signed, tgeu unsigned",
      stopped([] { tge(1, ~0ull, 0); }).has_value() && !stopped([] { tgeu(1, ~0ull, 0); }));
    const auto b = stopped([] { brk(0x0010'0030, 7); });
    t("integer: break stops with its code", b && b->reason == StopReason::Break && b->arg0 == 7);
    t.equal<u32>("integer: mtsab takes the byte count", mtsab(0x13, 0x01), 0x3 ^ 0x1);
    t.equal<u32>("integer: mtsah takes the halfword count in bytes", mtsah(0x5, 0x0), 5 * 2);
}

// ---- multimedia instructions (EE manual, MMI) ----

void test_mmi(Cases& t) {
    check_vector(t, "mmi: paddsw saturates both ways",
                 paddsw(words(0x7FFF'FFFF, 0x8000'0000, 5, 0xFFFF'FFFF), words(1, 0xFFFF'FFFF, 7, 2)),
                 words(0x7FFF'FFFF, 0x8000'0000, 12, 1));
    check_vector(t, "mmi: psubuw floors at zero", psubuw(words(5, 0, 0xFFFF'FFFF, 10), words(7, 1, 1, 3)),
                 words(0, 0, 0xFFFF'FFFE, 7));
    check_vector(t, "mmi: psubsh saturates",
                 psubsh(halves(0x8000, 1, 0, 0, 0, 0, 0, 0x7FFF), halves(1, 0xFFFF, 0, 0, 0, 0, 0, 0xFFFF)),
                 halves(0x8000, 2, 0, 0, 0, 0, 0, 0x7FFF));
    check_vector(t, "mmi: paddub saturates", paddub(as<V128>(U8x16{200, 100}), as<V128>(U8x16{100, 100})),
                 as<V128>(U8x16{255, 200}));
    check_vector(t, "mmi: pcgtw is signed", pcgtw(words(1, 0xFFFF'FFFF, 5, 5), words(0xFFFF'FFFF, 1, 5, 4)),
                 words(~0u, 0, 0, ~0u));
    check_vector(t, "mmi: pextlw", pextlw(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(5, 1, 6, 2));
    check_vector(t, "mmi: pextuw", pextuw(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(7, 3, 8, 4));
    check_vector(t, "mmi: ppacw", ppacw(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(5, 7, 1, 3));
    check_vector(t, "mmi: pextlh", pextlh(halves(10, 11, 12, 13, 14, 15, 16, 17), halves(0, 1, 2, 3, 4, 5, 6, 7)),
                 halves(0, 10, 1, 11, 2, 12, 3, 13));
    check_vector(t, "mmi: ppach", ppach(halves(10, 11, 12, 13, 14, 15, 16, 17), halves(0, 1, 2, 3, 4, 5, 6, 7)),
                 halves(0, 2, 4, 6, 10, 12, 14, 16));
    check_vector(t, "mmi: pinth", pinth(halves(10, 11, 12, 13, 14, 15, 16, 17), halves(0, 1, 2, 3, 4, 5, 6, 7)),
                 halves(0, 14, 1, 15, 2, 16, 3, 17));
    check_vector(t, "mmi: pinteh", pinteh(halves(10, 11, 12, 13, 14, 15, 16, 17), halves(0, 1, 2, 3, 4, 5, 6, 7)),
                 halves(0, 10, 2, 12, 4, 14, 6, 16));
    check_vector(t, "mmi: pcpyld", pcpyld(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(5, 6, 1, 2));
    check_vector(t, "mmi: pcpyud", pcpyud(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(3, 4, 7, 8));
    check_vector(t, "mmi: pexew", pexew(words(1, 2, 3, 4)), words(3, 2, 1, 4));
    check_vector(t, "mmi: pexcw", pexcw(words(1, 2, 3, 4)), words(1, 3, 2, 4));
    check_vector(t, "mmi: prot3w", prot3w(words(1, 2, 3, 4)), words(2, 3, 1, 4));
    check_vector(t, "mmi: prevh", prevh(halves(0, 1, 2, 3, 4, 5, 6, 7)), halves(3, 2, 1, 0, 7, 6, 5, 4));
    check_vector(t, "mmi: pexeh", pexeh(halves(0, 1, 2, 3, 4, 5, 6, 7)), halves(2, 1, 0, 3, 6, 5, 4, 7));
    check_vector(t, "mmi: pexch", pexch(halves(0, 1, 2, 3, 4, 5, 6, 7)), halves(0, 2, 1, 3, 4, 6, 5, 7));
    check_vector(t, "mmi: pcpyh", pcpyh(halves(9, 1, 2, 3, 8, 5, 6, 7)), halves(9, 9, 9, 9, 8, 8, 8, 8));
    check_vector(t, "mmi: pnor", pnor(words(0xF0F0'F0F0, 0, 0, 0), words(0x0F0F'0000, 0, 0, 0)),
                 words(0x0000'0F0F, ~0u, ~0u, ~0u));
    check_vector(t, "mmi: pabsw saturates INT_MIN", pabsw(words(0x8000'0000, 0xFFFF'FFFB, 5, 0)),
                 words(0x7FFF'FFFF, 5, 5, 0));
    check_vector(t, "mmi: pabsh saturates", pabsh(halves(0x8000, 0xFFFB, 5, 0, 0, 0, 0, 0)),
                 halves(0x7FFF, 5, 5, 0, 0, 0, 0, 0));
    check_vector(t, "mmi: padsbh subtracts then adds",
                 padsbh(halves(10, 10, 10, 10, 10, 10, 10, 10), halves(1, 2, 3, 4, 5, 6, 7, 8)),
                 halves(9, 8, 7, 6, 15, 16, 17, 18));
    check_vector(t, "mmi: psllh", psllh(halves(1, 2, 0x8000, 0xFFFF, 0, 0, 0, 0), 4),
                 halves(0x10, 0x20, 0, 0xFFF0, 0, 0, 0, 0));
    check_vector(t, "mmi: psrah", psrah(halves(0x8000, 0x7FFF, 0, 0, 0, 0, 0, 0), 15),
                 halves(0xFFFF, 0, 0, 0, 0, 0, 0, 0));
    check_vector(t, "mmi: psraw", psraw(words(0x8000'0000, 0x7FFF'FFFF, 0, 0), 31), words(~0u, 0, 0, 0));
    check_vector(t, "mmi: psllvw sign-extends doublewords", psllvw(words(1, 0, 0, 0), words(0x4000'0000, 0, 3, 0)),
                 words(0x8000'0000, ~0u, 0x0000'0003, 0));
    check_vector(t, "mmi: psravw", psravw(words(31, 0, 1, 0), words(0x8000'0000, 0, 0x8000'0002, 0)),
                 words(~0u, ~0u, 0xC000'0001, ~0u));
    // 1:5:5:5 pixel 0xFC00 has A = 1, B = 31, G = 0, R = 0.
    check_vector(t, "mmi: pext5", pext5(words(0xFC00, 0x001F, 0, 0)), words(0x80F8'0000, 0x0000'00F8, 0, 0));
    check_vector(t, "mmi: ppac5 undoes pext5", ppac5(words(0x80F8'0000, 0x0000'00F8, 0, 0)),
                 words(0xFC00, 0x001F, 0, 0));
    // QFSRV: rs:rt shifted right by SA bits; rt holds bytes 0..15, rs bytes 16..31.
    const V128 lo_bytes = as<V128>(U8x16{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15});
    const V128 hi_bytes = as<V128>(U8x16{16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31});
    check_vector(t, "mmi: qfsrv by 0 is rt", qfsrv(hi_bytes, lo_bytes, 0), lo_bytes);
    check_vector(t, "mmi: qfsrv by 8 bits", qfsrv(hi_bytes, lo_bytes, 1),
                 as<V128>(U8x16{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}));
    check_vector(t, "mmi: qfsrv by 64 bits", qfsrv(hi_bytes, lo_bytes, 8),
                 as<V128>(U8x16{8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23}));
    t.equal<u64>("mmi: plzcw counts sign bits", plzcw(words(1, 0xFFFF'FFF0, 7, 7)), 30ull | (27ull << 32));
    t.equal<u64>("mmi: plzcw of zero and minus one", plzcw(words(0, 0xFFFF'FFFF, 0, 0)), 31ull | (31ull << 32));

    // PMULTW and PMADDW: the 64-bit product goes to rd; HI and LO hold its sign-extended halves.
    MmiMul r = pmultw(words(3, 9, 4, 9), words(5, 9, 6, 9));
    t("mmi: pmultw", r.rd[0] == 15 && r.rd[1] == 24 && r.lo[0] == 15 && r.lo[1] == 24 && r.hi[0] == 0 && r.hi[1] == 0);
    r = pmultw(words(0xFFFF'FFFE, 0, 0, 0), words(3, 0, 0, 0));
    t("mmi: pmultw sign-extends the halves",
      r.rd[0] == 0xFFFF'FFFF'FFFF'FFFAull && r.lo[0] == 0xFFFF'FFFF'FFFF'FFFAull && r.hi[0] == ~0ull);
    r = pmaddw(words(0, 0, 0, 0), words(10, 0, 20, 0), words(3, 0, 4, 0), words(5, 0, 6, 0));
    t("mmi: pmaddw accumulates in LO", r.rd[0] == 25 && r.rd[1] == 44 && r.lo[0] == 25 && r.lo[1] == 44);
    r = pmsubw(words(0, 0, 0, 0), words(10, 0, 20, 0), words(3, 0, 4, 0), words(2, 0, 5, 0));
    t("mmi: pmsubw subtracts", r.rd[0] == 4 && r.rd[1] == 0);
    r = pmultuw(words(0xFFFF'FFFF, 0, 2, 0), words(0xFFFF'FFFF, 0, 3, 0));
    t("mmi: pmultuw is unsigned",
      r.rd[0] == 0xFFFF'FFFE'0000'0001ull && r.lo[0] == 1 && r.hi[0] == 0xFFFF'FFFF'FFFF'FFFEull && r.rd[1] == 6);
    r = pmaddh(words(0, 0, 0, 0), words(0, 0, 0, 0), halves(1, 2, 3, 4, 5, 6, 7, 8), halves(2, 2, 2, 2, 2, 2, 2, 2));
    check_vector(t, "mmi: pmaddh rd", r.rd, words(2, 6, 10, 14));
    check_vector(t, "mmi: pmaddh LO", r.lo, words(2, 4, 10, 12));
    check_vector(t, "mmi: pmaddh HI", r.hi, words(6, 8, 14, 16));
    r = phmadh(words(0, 0, 0, 0), words(0, 0, 0, 0), halves(1, 2, 3, 4, 5, 6, 7, 8), halves(1, 1, 1, 1, 1, 1, 1, 1));
    check_vector(t, "mmi: phmadh adds pairs", r.rd, words(3, 7, 11, 15));
    check_vector(t, "mmi: phmadh writes odd products in LO", r.lo, words(3, 2, 11, 6));
    r = phmsbh(words(0, 0, 0, 0), words(0, 0, 0, 0), halves(1, 2, 3, 4, 5, 6, 7, 8), halves(1, 1, 1, 1, 1, 1, 1, 1));
    check_vector(t, "mmi: phmsbh subtracts pairs", r.rd, words(1, 1, 1, 1));
    check_vector(t, "mmi: phmsbh complements odd products in HI", r.hi, words(1, ~4u, 1, ~8u));
    HiLo q = pdivw(words(7, 0, 0xFFFF'FFF8, 0), words(2, 0, 3, 0));
    t("mmi: pdivw",
      q.lo[0] == 3 && q.hi[0] == 1 && q.lo[1] == 0xFFFF'FFFF'FFFF'FFFEull && q.hi[1] == 0xFFFF'FFFF'FFFF'FFFEull);
    q = pdivuw(words(0xFFFF'FFFF, 0, 9, 0), words(2, 0, 0, 0));
    t("mmi: pdivuw (zero divisor: F-INT-DIV)",
      q.lo[0] == 0x7FFF'FFFF && q.hi[0] == 1 && q.lo[1] == ~0ull && q.hi[1] == 9);
    q = pdivbw(words(100, 0xFFFF'FF9C, 7, 0), words(0xFFFF'FFFD, 0, 0, 0));  // divisor: halfword 0 = -3
    check_vector(t, "mmi: pdivbw quotients", q.lo, words(0xFFFF'FFDF, 33, 0xFFFF'FFFE, 0));
    check_vector(t, "mmi: pdivbw remainders", q.hi, words(1, 0xFFFF'FFFF, 1, 0));
    check_vector(t, "mmi: pmfhl.lw", pmfhl_lw(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(5, 1, 7, 3));
    check_vector(t, "mmi: pmfhl.uw", pmfhl_uw(words(1, 2, 3, 4), words(5, 6, 7, 8)), words(6, 2, 8, 4));
    check_vector(t, "mmi: pmfhl.slw saturates",
                 pmfhl_slw(words(0, 0, 0xFFFF'FFFF, 0), words(0x8000'0000, 0, 0x7FFF'FFFF, 0)),
                 words(0x7FFF'FFFF, 0, 0x8000'0000, 0xFFFF'FFFF));
    check_vector(t, "mmi: pmfhl.lh", pmfhl_lh(halves(10, 11, 12, 13, 14, 15, 16, 17), halves(0, 1, 2, 3, 4, 5, 6, 7)),
                 halves(0, 2, 10, 12, 4, 6, 14, 16));
    check_vector(t, "mmi: pmfhl.sh saturates to 16 bits",
                 pmfhl_sh(words(70000, 0xFFFF'0000, 0, 0), words(5, 0xFFFF'0000 | 0x7000, 0, 0)),
                 halves(5, 0x8000, 0x7FFF, 0x8000, 0, 0, 0, 0));
    const HiLo thl = pmthl_lw(words(1, 2, 3, 4), words(5, 6, 7, 8), words(10, 11, 12, 13));
    check_vector(t, "mmi: pmthl.lw writes words 0 and 2", thl.lo, words(10, 6, 12, 8));
    check_vector(t, "mmi: pmthl.lw HI", thl.hi, words(11, 2, 13, 4));
}

// ---- the float model ----

constexpr u32 kOne = 0x3F80'0000, kTwo = 0x4000'0000, kHalf = 0x3F00'0000, kMinusOne = 0xBF80'0000, kMax = 0x7FFF'FFFF;

u32 run(u32 (*op)(u32, u32, u8&), u32 a, u32 b, u8* raised = nullptr) {
    u8 r = 0;
    const u32 v = op(a, b, r);
    if (raised) *raised = r;
    return v;
}

void test_float(Cases& t) {
    // ps2tek, EE COP1 floating point format: 3F800000h is 1.0f.
    u32 st = 0;
    t.equal<u32>("float: 1.0 + 1.0 = 2.0", fpu::add_s(kOne, kOne, st), kTwo);
    t.equal<u32>("float: an exact result raises nothing", st, 0);
    t.equal<u32>("float: 3.0 - 1.0 = 2.0", fpu::sub_s(0x4040'0000, kOne, st), kTwo);
    // ps2tek: "For every arithmetic operation, a denormal is automatically truncated to zero."
    t.equal<u32>("float: a denormal input is flushed (1.0 + denormal)", fpu::add_s(kOne, 0x0040'0000, st), kOne);
    t.equal<u32>("float: a denormal times a denormal is zero", fpu::mul_s(0x0000'0001, 0x0000'0001, st), 0);
    t.equal<u32>("float: a negative denormal flushes to -0", ps2f::flush(0x8000'0001), 0x8000'0000);
    t.equal<u32>("float: -0 + -0 = -0", run(ps2f::add, 0x8000'0000, 0x8040'0000), 0x8000'0000);
    t.equal<u32>("float: +0 + -0 = +0", run(ps2f::add, 0, 0x8000'0000), 0);
    // ps2tek: exponent 255 is a normal value; 2^128 * 0.5 = 2^127, an ordinary result.
    t.equal<u32>("float: exponent 255 is an ordinary number", run(ps2f::mul, 0x7F80'0000, kHalf), 0x7F00'0000);
    // DESIGN.txt section 2: overflow saturates to +/-max with the flags set.
    st = 0;
    t.equal<u32>("float: max + max saturates", fpu::add_s(kMax, kMax, st), kMax);
    t.equal<u32>("float: overflow sets O and SO", st & (fpu::fcr31::O | fpu::fcr31::SO),
                 fpu::fcr31::O | fpu::fcr31::SO);
    st = 0;
    t.equal<u32>("float: max * -2 saturates negative", fpu::mul_s(kMax, 0xC000'0000, st), 0xFFFF'FFFF);
    t.equal<u32>("float: the overflow flag clears on the next operation but SO stays",
                (fpu::add_s(kOne, kOne, st), st & (fpu::fcr31::O | fpu::fcr31::SO)), fpu::fcr31::SO);
    st = 0;
    t.equal<u32>("float: underflow flushes to +0", fpu::mul_s(0x0080'0000, kHalf, st), 0);
    t.equal<u32>("float: underflow sets U and SU", st, fpu::fcr31::U | fpu::fcr31::SU);
    // ps2tek: rounding is always toward zero. 1.5 * (1 + 2^-23) = 1.5 + 1.5 ulp: round-to-nearest gives
    // 0x3FC00002, truncation 0x3FC00001.
    t.equal<u32>("float: an inexact product is truncated", run(ps2f::mul, 0x3FC0'0000, 0x3F80'0001), 0x3FC0'0001);
    t.equal<u32>("float: hardware quotient just above 0.5", run(ps2f::div, kOne, 0x3FFF'FFFF), 0x3F00'0001);
    t.equal<u32>("float: 1 times 129.5 loses the multiplier carry", fpu::mul_v(kOne, 0x4301'8000), 0x4301'7FFF);
    t.equal<u32>("float: 129.5 times 1 retains the carry", fpu::mul_v(0x4301'8000, kOne), 0x4301'8000);
    t.equal<u32>("float: adder underflow retains its low bits", fpu::sub_s(0x0080'008B, 0x0080'00EA, st), 0x803E'0000);
    t.equal<u32>("float: sqrt(3) hardware result", fpu::sqrt_s(0x4040'0000, st), 0x3FDD'B3D7);
    t.equal<u32>("float: rsqrt(1,25) hardware result", fpu::rsqrt_s(kOne, 0x41C8'0000, st), 0x3E4C'CCCD);
    u8 ov = 0;
    const u32 acc = fpu::acc_op<fastf::mul, true>(ov, nullptr, kMax, kTwo);
    t("float: an overflowing ACC controls the following multiply-add with flags disabled",
      ov && fpu::acc_op<fastf::madd, false>(ov, nullptr, acc, kMax, kMinusOne) == kMax);
    t.equal<u32>("float: 1 + 2^-24 truncates to 1", run(ps2f::add, kOne, 0x3380'0000), kOne);
    t.equal<u32>("float: 1 - 2^-24 is exact", run(ps2f::sub, kOne, 0x3380'0000), 0x3F7F'FFFF);
    t.equal<u32>("float: -1.5 * 1.5 is negative and truncated", run(ps2f::mul, 0xBFC0'0000, 0x3FC0'0000), 0xC010'0000);
    t.equal<u32>("float: sqrt(4) = 2", (st = 0, fpu::sqrt_s(0x4080'0000, st)), kTwo);
    t.equal<u32>("float: sqrt(2) truncated", fpu::sqrt_s(kTwo, st), 0x3FB5'04F3);
    t.equal<u32>("float: rsqrt(1, 4) = 0.5", fpu::rsqrt_s(kOne, 0x4080'0000, st), kHalf);
    t.equal<u32>("float: rsqrt(3, 9) = 1", fpu::rsqrt_s(0x4040'0000, 0x4110'0000, st), kOne);
    // Results recorded on consoles: ps2autotests cpu/ee_fpu, sqrt.expected (RSQRT) and arithmetic.expected (MAX, MIN).
    struct Captured {
        u32 fs, ft, result;
    };
    const Captured rsqrt_rows[] = {
        {0x0000'0000, 0x8000'0000, 0x7FFF'FFFF}, {0x8000'0000, 0x0000'0000, 0xFFFF'FFFF},
        {0x8000'0000, 0x8000'0000, 0xFFFF'FFFF}, {0x0000'0000, 0x3F80'0000, 0x0000'0000},
        {0x4000'0000, 0x4000'0000, 0x3FB5'04F3}, {0x4040'0000, 0x4040'0000, 0x3FDD'B3D7},
        {0x7FFF'FFFF, 0x7FFF'FFFF, 0x5FB5'04F2}, {0xFFFF'FFFF, 0x7FFF'FFFF, 0xDFB5'04F2},
        {0x7FFF'FFFF, 0x0000'0000, 0x7FFF'FFFF}, {0x0000'0000, 0x7FFF'FFFF, 0x0000'0000},
        {0x7F80'0000, 0x7F80'0000, 0x5F80'0000}, {0xFF80'0000, 0x7F80'0000, 0xDF80'0000},
        {0x40A0'0000, 0x41C8'0000, 0x3F80'0000}, {0x41C8'0000, 0x41C8'0000, 0x40A0'0000},
        {0x3F80'0000, 0xBF80'0000, 0x3F80'0000}, {0x3FFF'FFFF, 0x3F80'0000, 0x3FFF'FFFF},
        {0x7F80'0001, 0x3F80'0000, 0x7F80'0001}, {0x0000'0001, 0x3F80'0000, 0x0000'0000},
        {0x3F80'0000, 0x3FFF'FFFF, 0x3F35'04F3}, {0x3F80'0000, 0x7F80'0001, 0x1F80'0000},
        {0x3F80'0000, 0x0000'0001, 0x7FFF'FFFF}, {0x3F80'0000, 0xFFFF'FFFF, 0x1F35'04F3},
        {0x0000'1337, 0xDEAD'BEEF, 0x0000'0000}};
    for (const Captured& c : rsqrt_rows)
        t.equal<u32>(std::format("float: captured rsqrt({:08x}, {:08x})", c.fs, c.ft), fpu::rsqrt_v(c.fs, c.ft),
                     c.result);
    const Captured max_rows[] = {
        {0x0000'0000, 0x8000'0000, 0x0000'0000}, {0x8000'0000, 0x0000'0000, 0x0000'0000},
        {0x8000'0000, 0x8000'0000, 0x8000'0000}, {0x7FFF'FFFF, 0xFFFF'FFFF, 0x7FFF'FFFF},
        {0xFFFF'FFFF, 0xFFFF'FFFF, 0xFFFF'FFFF}, {0x0000'0000, 0x7F80'0000, 0x7F80'0000},
        {0xFF80'0000, 0x7F80'0000, 0x7F80'0000}, {0x3F80'0000, 0xBF80'0000, 0x3F80'0000},
        {0x7F80'0001, 0x3F80'0000, 0x7F80'0001}, {0x0000'0001, 0x3F80'0000, 0x3F80'0000},
        {0xFFFF'FFFF, 0x3F80'0000, 0x3F80'0000}, {0x0000'1337, 0xDEAD'BEEF, 0x0000'1337}};
    for (const Captured& c : max_rows)
        t.equal<u32>(std::format("float: captured max({:08x}, {:08x})", c.fs, c.ft), fpu::max_v(c.fs, c.ft), c.result);
    const Captured min_rows[] = {
        {0x0000'0000, 0x8000'0000, 0x8000'0000}, {0x8000'0000, 0x0000'0000, 0x8000'0000},
        {0x7FFF'FFFF, 0x7FFF'FFFF, 0x7FFF'FFFF}, {0x7FFF'FFFF, 0xFFFF'FFFF, 0xFFFF'FFFF},
        {0x0000'0000, 0x7F80'0000, 0x0000'0000}, {0xFF80'0000, 0x7F80'0000, 0xFF80'0000},
        {0x3F80'0000, 0xBF80'0000, 0xBF80'0000}, {0x7F80'0001, 0x3F80'0000, 0x3F80'0000},
        {0x0000'0001, 0x3F80'0000, 0x0000'0001}, {0x3F80'0000, 0x0000'0001, 0x0000'0001},
        {0xFFFF'FFFF, 0x3F80'0000, 0xFFFF'FFFF}, {0x0000'1337, 0xDEAD'BEEF, 0xDEAD'BEEF}};
    for (const Captured& c : min_rows)
        t.equal<u32>(std::format("float: captured min({:08x}, {:08x})", c.fs, c.ft), fpu::min_v(c.fs, c.ft), c.result);
    // The product is rounded before the add (DESIGN.txt section 2): (1+2^-23)^2 is truncated to 1 + 2^-22,
    // so adding -(1 + 2^-22) leaves exactly zero. A fused multiply-add would leave 2^-46.
    t.equal<u32>("float: madd.s does not fuse", fpu::madd_s(0xBF80'0002, 0x3F80'0001, 0x3F80'0001, st), 0);
    t.equal<u32>("float: msub.s does not fuse", fpu::msub_s(0x3F80'0002, 0x3F80'0001, 0x3F80'0001, st), 0);
    // CVT.W.S truncates and saturates (DESIGN.txt section 2).
    t.equal<u32>("float: cvt.w.s 1.5", fpu::cvt_w_s(0x3FC0'0000), 1);
    t.equal<u32>("float: cvt.w.s -1.5", fpu::cvt_w_s(0xBFC0'0000), 0xFFFF'FFFF);
    t.equal<u32>("float: cvt.w.s 0.99999994", fpu::cvt_w_s(0x3F7F'FFFF), 0);
    t.equal<u32>("float: cvt.w.s 2^32 saturates", fpu::cvt_w_s(0x4F80'0000), 0x7FFF'FFFF);
    t.equal<u32>("float: cvt.w.s -2^32 saturates", fpu::cvt_w_s(0xCF80'0000), 0x8000'0000);
    t.equal<u32>("float: cvt.w.s 2^31 - 128", fpu::cvt_w_s(0x4EFF'FFFF), 0x7FFF'FF80);
    t.equal<u32>("float: cvt.w.s exponent 255 saturates", fpu::cvt_w_s(0x7F80'0000), 0x7FFF'FFFF);
    t.equal<u32>("float: cvt.s.w 3", fpu::cvt_s_w(3), 0x4040'0000);
    t.equal<u32>("float: cvt.s.w -1", fpu::cvt_s_w(0xFFFF'FFFF), kMinusOne);
    t.equal<u32>("float: cvt.s.w truncates 2^24 + 3", fpu::cvt_s_w(0x0100'0003), 0x4B80'0001);
    t.equal<u32>("float: cvt.s.w INT_MIN", fpu::cvt_s_w(0x8000'0000), 0xCF00'0000);
    // Division by zero and the flags it raises (ps2tek, VU status flags: D for x/0, I for 0/0; the result is
    // F-DIV-ZERO).
    st = 0;
    t.equal<u32>("float: 1 / 0 = +max", fpu::div_s(kOne, 0, st), kMax);
    t.equal<u32>("float: 1 / 0 sets D and SD", st, fpu::fcr31::D | fpu::fcr31::SD);
    t.equal<u32>("float: -1 / 0 = -max", fpu::div_s(kMinusOne, 0, st), 0xFFFF'FFFF);
    t.equal<u32>("float: 1 / -0 = -max", fpu::div_s(kOne, 0x8000'0000, st), 0xFFFF'FFFF);
    st = 0;
    t.equal<u32>("float: 0 / 0 = +max", fpu::div_s(0, 0, st), kMax);
    t.equal<u32>("float: 0 / 0 sets I and SI, not D", st, fpu::fcr31::I | fpu::fcr31::SI);
    st = 0;
    t.equal<u32>("float: sqrt(-4) = 2", fpu::sqrt_s(0xC080'0000, st), kTwo);
    t.equal<u32>("float: sqrt(-4) sets I and SI", st, fpu::fcr31::I | fpu::fcr31::SI);
    st = 0;
    t("float: rsqrt of two exponent-zero operands raises invalid",
      fpu::rsqrt_s(0x007FFFFF, 0x007FFFFF, st) == kMax && st == (fpu::fcr31::I | fpu::fcr31::SI));
    // The flags of a negative radicand as an SCPH-75001 reports them (PCSX2 pull request 15228).
    st = 0;
    t("float: rsqrt(1, -1) = 1 raises invalid only",
      fpu::rsqrt_s(kOne, kMinusOne, st) == kOne && st == (fpu::fcr31::I | fpu::fcr31::SI));
    st = 0;
    t("float: rsqrt(-1, 1) = -1 raises nothing", fpu::rsqrt_s(kMinusOne, kOne, st) == kMinusOne && st == 0);
    st = 0;
    t("float: rsqrt with a negative-zero divisor raises invalid and divide by zero",
      fpu::rsqrt_s(kOne, 0x80000000, st) == kMax &&
      st == (fpu::fcr31::I | fpu::fcr31::SI | fpu::fcr31::D | fpu::fcr31::SD));
    // Comparisons use the numeric order of flushed values.
    t("float: c.eq treats -0 and +0 as equal", fpu::c_eq_s(0x8000'0000, 0) && fpu::c_eq_s(0x0000'0001, 0));
    t("float: c.lt and c.le", fpu::c_lt_s(kMinusOne, kOne) && !fpu::c_lt_s(kOne, kOne) && fpu::c_le_s(kOne, kOne) &&
                                  fpu::c_lt_s(0xBFC0'0000, kMinusOne) && !fpu::c_f_s(kOne, kOne));
    t.equal<u32>("float: max orders -0 below +0", ps2f::max(0x8000'0000, 0), 0);
    t.equal<u32>("float: min orders -0 below +0", ps2f::min(0x8000'0000, 0), 0x8000'0000);
    // FCR31 (EE manual, FCR31): CFC1 reports FS and RM bits; CTC1 keeps only the implemented bits.
    t.equal<u32>("float: cfc1 fcr31 reads the flush and rounding bits", fpu::cfc1(31, 0), 0x0100'0001);
    t.equal<u32>("float: ctc1 fcr31 keeps C, the flags and the sticky bits", fpu::ctc1_status(0xFFFF'FFFF),
                 0x0083'C078);
    t.equal<u32>("float: cfc1 fcr0 is the revision", fpu::cfc1(0, 0), 0x2E30);
    t("float: CFC1 aliases select the revision or the status by index bit 4",
      fpu::cfc1(15, 0) == 0x2E30 && fpu::cfc1(16, fpu::fcr31::C) == 0x01800001);
    // F-ADD-ALIGN: an operand 25 or more binades below the other does not take part.
    t.equal<u32>("float: 1 - 2^-25 (F-ADD-ALIGN)", run(ps2f::sub, kOne, 0x3300'0000), kOne);
}

// ---- VU0 macro mode ----

void test_vu0(Cases& t) {
    using vu0::Fmac;
    Context c;
    context_reset(c);
    t("vu0: vf0 reads (0, 0, 0, 1.0)", c.vf[0][0] == 0 && c.vf[0][3] == kOne);

    const u32 s[4] = {kOne, kTwo, 0x4040'0000, 0x4080'0000}, ones[4] = {kOne, kOne, kOne, kOne};
    u32 out[4] = {};
    vu0::fmac(c, Fmac::Add, out, s, ones, 0xF);
    t("vu0: vadd", out[0] == kTwo && out[1] == 0x4040'0000 && out[2] == 0x4080'0000 && out[3] == 0x40A0'0000);
    t("vu0: a plain result sets no flags", c.vu_mac == 0 && c.vu_status == 0);

    // A result beyond the finite exponent range sets lane overflow. STATUS follows the
    // MAC flags and the sticky bit (bit 9) keeps it.
    context_reset(c);
    const u32 big[4] = {kMax, kMax, kMax, kMax};
    u32 dst[4] = {0xDEAD'BEEF, 0xDEAD'BEEF, 0xDEAD'BEEF, 0xDEAD'BEEF};
    vu0::fmac(c, Fmac::Add, dst, big, big, vu0::kX);
    t("vu0: an overflowing lane saturates and sets O in the MAC and status flags",
      dst[0] == kMax && dst[1] == 0xDEAD'BEEF && c.vu_mac == 0x8000 && c.vu_status == 0x208,
      std::format("mac 0x{:x} status 0x{:x}", c.vu_mac, c.vu_status));
    // ps2tek: zero is set for a zero result; sign for a result with bit 31 set.
    context_reset(c);
    const u32 neg1[4] = {kMinusOne, kMinusOne, kMinusOne, kMinusOne};
    vu0::fmac(c, Fmac::Add, dst, ones, neg1, vu0::kX);
    t("vu0: a zero result sets Z (bit 3 for x) and ZS", dst[0] == 0 && c.vu_mac == 0x8 && c.vu_status == 0x41);
    context_reset(c);
    vu0::fmac(c, Fmac::Add, dst, neg1, neg1, vu0::kW);
    t("vu0: a negative result sets S (bit 4 for w) and SS",
      dst[3] == 0xC000'0000 && c.vu_mac == 0x10 && c.vu_status == 0x82);
    // Destination masks: only the lanes in `dest` are written and flagged (F-VU-MAC-MASK).
    context_reset(c);
    dst[0] = dst[1] = dst[2] = dst[3] = 0xDEAD'BEEF;
    vu0::fmac(c, Fmac::Add, dst, ones, neg1, vu0::kY | vu0::kW);
    t("vu0: dest masks the write and the flags",
      dst[0] == 0xDEAD'BEEF && dst[1] == 0 && dst[2] == 0xDEAD'BEEF && dst[3] == 0 && c.vu_mac == 0x5);
    context_reset(c);
    const u32 tiny[4] = {0x0080'0000, 0, 0, 0}, halves4[4] = {kHalf, 0, 0, 0};
    vu0::fmac(c, Fmac::Mul, dst, tiny, halves4, vu0::kX);
    t("vu0: an underflowing lane flushes and sets U and Z (F-VU-MAC)",
      dst[0] == 0 && c.vu_mac == 0x808 && c.vu_status == 0x145,
      std::format("mac 0x{:x} status 0x{:x}", c.vu_mac, c.vu_status));
    // MADD adds the product to ACC, MSUB subtracts it from ACC.
    context_reset(c);
    c.vu_acc[0] = kTwo;
    const u32 three[4] = {0x4040'0000, 0, 0, 0}, four[4] = {0x4080'0000, 0, 0, 0};
    vu0::fmac(c, Fmac::Madd, dst, three, four, vu0::kX);
    t.equal<u32>("vu0: vmadd is ACC + s * t", dst[0], 0x4160'0000);
    vu0::fmac(c, Fmac::Msub, dst, three, four, vu0::kX);
    t.equal<u32>("vu0: vmsub is ACC - s * t", dst[0], 0xC120'0000);
    // OPMULA and OPMSUB build a cross product: (1,2,3) x (4,5,6) = (-3, 6, -3).
    context_reset(c);
    const u32 a[4] = {kOne, kTwo, 0x4040'0000, 0}, b[4] = {0x4080'0000, 0x40A0'0000, 0x40C0'0000, 0};
    u32 cross[4] = {};
    vu0::opmula(c, a, b);
    vu0::opmsub(c, cross, b, a);
    t("vu0: opmula and opmsub make a cross product", cross[0] == 0xC040'0000 && cross[1] == 0x40C0'0000 &&
                                                         cross[2] == 0xC040'0000 && c.vu_acc[0] == 0x4140'0000 &&
                                                         c.vu_acc[2] == 0x40A0'0000);
    // FTOI and ITOF with fraction bits.
    const u32 one_and_half[4] = {0x3FC0'0000, 0xBFC0'0000, 0, 0};
    vu0::vftoi(dst, one_and_half, 4, 0xF);
    t("vu0: vftoi4 of 1.5 and -1.5", dst[0] == 24 && dst[1] == 0xFFFF'FFE8);
    vu0::vftoi(dst, one_and_half, 12, vu0::kY);
    t.equal<u32>("vu0: vftoi12 of -1.5", dst[1], 0xFFFF'E800);
    const u32 ints[4] = {0x1800, 0xFFFF'FFFF, 0, 1};
    vu0::vitof(dst, ints, 12, 0xF);
    t("vu0: vitof12", dst[0] == 0x3FC0'0000 && dst[1] == 0xB980'0000 && dst[2] == 0 && dst[3] == 0x3980'0000);
    // CLIP: the six results of one instruction go into the low bits of the history (ps2tek, clip flags).
    context_reset(c);
    const u32 pos[4] = {kTwo, kHalf, 0xC040'0000, 0};
    vu0::vclip(c, pos, kOne);
    t.equal<u32>("vu0: clip sets +x and -z", c.vu_clip, 0x21);
    const u32 inside[4] = {0, 0, 0, 0};
    vu0::vclip(c, inside, 0xBF80'0000);
    t.equal<u32>("vu0: clip history shifts by six bits", c.vu_clip, 0x21 << 6);
    // DIV, SQRT and RSQRT: Q and the I and D bits.
    context_reset(c);
    vu0::vdiv(c, kOne, 0);
    t("vu0: vdiv by zero gives max and sets D and DS", c.vu_q == kMax && c.vu_status == 0x820);
    vu0::vdiv(c, 0, 0);
    t("vu0: vdiv 0/0 sets I and IS and clears D", c.vu_status == (0x10 | 0x400 | 0x800),
      std::format("status 0x{:x}", c.vu_status));
    vu0::vsqrt(c, 0x4080'0000);
    t("vu0: vsqrt clears D and I", c.vu_q == kTwo && (c.vu_status & 0x30) == 0);
    vu0::vsqrt(c, 0xC080'0000);
    t("vu0: vsqrt of a negative number sets I", c.vu_q == kTwo && (c.vu_status & 0x10) != 0);
    context_reset(c);
    vu0::vrsqrt(c, kOne, kMinusOne);  // the same SCPH-75001 capture as the FPU's RSQRT flags
    t("vu0: vrsqrt(1, -1) = 1 sets I and IS only", c.vu_q == kOne && c.vu_status == 0x410,
      std::format("status 0x{:x}", c.vu_status));
    // CFC2 and CTC2.
    context_reset(c);
    vu0::ctc2(c, 21, 0x3F80'0000, 0);
    vu0::ctc2(c, 5, 0x1'2345, 0);
    vu0::ctc2(c, 0, 9, 0);
    t("vu0: ctc2 writes I and a 16-bit VI, ignores VI0",
      vu0::cfc2(c, 21, 0) == 0x3F80'0000 && vu0::cfc2(c, 5, 0) == 0x2345 && vu0::cfc2(c, 0, 0) == 0);
    vu0::ctc2(c, 16, ~0u, 0);
    vu0::ctc2(c, 17, ~0u, 0);
    vu0::ctc2(c, 20, ~0u, 0);
    t("vu0: STATUS sticky bits and R mantissa are writable, MAC is read-only",
      vu0::cfc2(c, 16, 0) == 0xFC0 && vu0::cfc2(c, 17, 0) == 0 && vu0::cfc2(c, 20, 0) == 0x7FFFFF);
    vu0::ctc2(c, 28, 0x0C0C, 0);
    t("vu0: FBRST retains D/T enables while VPU_STAT stays idle", vu0::cfc2(c, 28, 0) == 0x0C0C && !vu0::cfc2(c, 29, 0));
    vu0::ctc2(c, 24, 0x101, 0x1000);
    t("vu0: both forced breaks latch even when idle", vu0::cfc2(c, 29, 0x1004) == 0x808);
    vu0::ctc2(c, 28, 0xC0E, 0x1010);
    t("vu0: VU0 reset leaves VU1 alone and clears its own enables after two following pairs",
      vu0::cfc2(c, 25, 0x1014) == 0x800 && vu0::cfc2(c, 24, 0x1024) == 0xC0C &&
      vu0::cfc2(c, 28, 0x1028) == 0xC00);
    vu0::ctc2(c, 24, 0xE00, 0x1034);
    t("vu0: a second-slot reset observes the same aligned boundary",
      vu0::cfc2(c, 28, 0x1044) == 0xC00 && !vu0::cfc2(c, 24, 0x1048) && !vu0::cfc2(c, 29, 0x104C));
    vu0::ctc2(c, 27, 0x12345, 0);
    t("vu0: CMSAR reads share the low half and revision follows FCR0",
      vu0::cfc2(c, 31, 0) == 0x2345 && vu0::cfc2(c, 19, 0) == fpu::cfc1(0, 0) && !vu0::cfc2(c, 23, 0));
    const auto cmsar1 = stopped([&] { vu0::ctc2(c, 31, 1, 0x0010'0044); });
    t("vu0: ctc2 of CMSAR1 (which would start a VU1 microprogram) stops at the instruction",
      cmsar1 && cmsar1->reason == StopReason::UnsupportedInstruction && cmsar1->pc == 0x0010'0044);
    // A destination of VF0 (nullptr) discards the result but still sets the flags.
    context_reset(c);
    vu0::fmac(c, vu0::Fmac::Add, nullptr, ones, neg1, vu0::kX);
    t("vu0: a VF0 destination still updates the flags", c.vu_mac == 0x8 && c.vf[0][0] == 0);
    u32 broadcast_out[4] = {};
    vu0::fmac_scalar(c, vu0::Fmac::Mul, broadcast_out, ones, kTwo, 0xF);
    t("vu0: a scalar operand is broadcast", broadcast_out[0] == kTwo && broadcast_out[3] == kTwo);
    // MOVE, MR32 and MFIR write only the lanes in dest.
    const u32 lanes[4] = {1, 2, 3, 4};
    u32 moved[4] = {9, 9, 9, 9};
    vu0::vmr32(moved, lanes, vu0::kX | vu0::kW);
    t("vu0: vmr32 rotates the lanes and honours dest",
      moved[0] == 2 && moved[1] == 9 && moved[2] == 9 && moved[3] == 1);
    vu0::vbroadcast(moved, 7, vu0::kY | vu0::kZ);
    t("vu0: vbroadcast fills the lanes in dest", moved[0] == 2 && moved[1] == 7 && moved[2] == 7 && moved[3] == 1);
    const u32 floats[4] = {kOne, kTwo, 0x4040'0000, 0x4080'0000};
    vu0::vmax_scalar(moved, floats, kTwo, 0xF);
    t("vu0: vmax against a broadcast scalar",
      moved[0] == kTwo && moved[1] == kTwo && moved[2] == 0x4040'0000 && moved[3] == 0x4080'0000);
}

// ---- the runtime hooks ----

void noop_function(Context&) {}

void test_runtime(Cases& t) {
    static const FunctionEntry table[] = {
        {0x0010'0000, noop_function}, {0x0010'0010, noop_function, 0x0010'0024},
        {0x0010'0018, noop_function, 0}, {0x0020'0000, noop_function}};
    size_t prior_count;
    const auto* prior_table = function_table(prior_count);
    set_function_table(table, std::size(table));
    t("runtime: extra targets retain their owner and gaps have none",
      lookup_function(0x0010'0018) && function_containing(0x0010'0018) == 0x0010'0010 &&
          !function_containing(0x0010'0024) && !function_containing(0x0020'0004));
    t("runtime: the function table finds its entries",
      lookup_function(0x0010'0000) && lookup_function(0x0010'0010) && lookup_function(0x0020'0000));
    t("runtime: the function table rejects other addresses",
      !lookup_function(0x0010'0004) && !lookup_function(0) && !lookup_function(0x0030'0000));
    const auto miss = stopped([] { resolve_function(0x0010'0004, 0x0010'0020); });
    t("runtime: a call to an unverified target stops with UnknownIndirectTarget",
      miss && miss->reason == StopReason::UnknownIndirectTarget && miss->arg0 == 0x0010'0004 &&
          miss->pc == 0x0010'0020);
    // Every stop raised from guest code names the function its pc is in, in the report too.
    const auto unaligned = stopped([] { lw(0x1002, 0x0010'0014); });
    t("runtime: a stop names the function that holds its pc",
      miss && miss->function == 0x0010'0010 && unaligned && unaligned->function == 0x0010'0010 &&
          stop_report_json(*unaligned).find("\"function\": \"0x00100010\"") != std::string::npos);
    const auto outside = stopped([] { lw(0x1002, 0x000F'FFFC); });
    t("runtime: a stop below the first function names none", outside && outside->function == 0);
    set_function_table(nullptr, 0);
    t("runtime: an empty function table rejects every address", !lookup_function(0) && !function_containing(1));
    set_function_table(prior_table, prior_count);

    Context c;
    context_reset(c);
    c.gpr[3].lo = 2;  // the kernel call number is in $v1; PS2SDK names number 2 SetGsCrt
    const auto call = stopped([&] { syscall(c, 0x0010'0030); });
    t("runtime: an unbound syscall stops naming the number and the call",
      call && call->reason == StopReason::UnboundKernelCall && call->arg0 == 2 &&
          std::string_view(call->text) == "SetGsCrt");
    const auto hardware = stopped([] { hardware_access(0x0010'0040, 0x1000'F000, 4, false); });
    t("runtime: a hardware access stops naming the register",
      hardware && hardware->reason == StopReason::HardwareReached && hardware->arg0 == 0x1000'F000 &&
          hardware->text[0] != 0);
    const auto reserved = stopped([&] { mfc0(c, 31, 0x100040, 0x4002F800); });
    t("runtime: an unsupported COP0 read reports its register, PC and instruction",
      reserved && reserved->reason == StopReason::UnsupportedInstruction && reserved->pc == 0x100040 &&
      reserved->arg0 == 0x4002F800 && reserved->arg1 == 31);
    const u32 first = mfc0(c, cop0reg::Count);
    t("runtime: COP0 Count advances between reads", mfc0(c, cop0reg::Count) != first);
    t("runtime: BC0 needs a system binding", stopped([&] { cop0_condition(c, 0); }).has_value());
    t("runtime: BC2 sees the idle native VU1", !vu1_busy());
    request_stop();
    const auto interrupted = stopped([&] { safe_point(c, 0x100); });
    clear_stop_request();
    t("runtime: a stop request reaches the next safe point", interrupted && interrupted->reason == StopReason::TimeLimit);
}

// ---- the context and the stop report ----

void test_context(Cases& t) {
    Context c;
    context_reset(c);
    t("context: reset enables interrupts", interrupts_enabled(c));
    di(c);
    t("context: di clears EIE", !interrupts_enabled(c));
    ei(c);
    t("context: ei sets EIE", interrupts_enabled(c));
    c.cop0[cop0reg::Status] |= status_bit::EXL;
    t("context: EXL disables interrupts", !interrupts_enabled(c));

    const GuestStop s(StopReason::AddressError, 0x0010'0004, 0x1002, 4, {});
    const std::string json = stop_report_json(s, &c);
    t("stop: the report names the reason, pc and address",
      json.find("\"address_error\"") != std::string::npos && json.find("0x00100004") != std::string::npos &&
          json.find("0x00001002") != std::string::npos);
}

}  // namespace

bool selftest(const CheckFn& check, const fs::path& executable) {
    Cases t{check};
    test_context(t);
    test_integer(t);
    test_mmi(t);
    test_float(t);
    test_vu0(t);
    test_runtime(t);
    test_arena(t, executable);
    return t.all;
}

}  // namespace p3fes::cpu
