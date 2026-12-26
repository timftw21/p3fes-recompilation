#include "diagnostics/vu1_machine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "cpu/ps2float.h"
#include "cpu/vu0.h"
#include "recompiler/vu.h"
#include "system/guest_memory.h"

namespace p3fes::vu1check {

namespace {

using vu::Lower;
using vu::Upper;
namespace v0 = cpu::vu0;

constexpr u32 kMaxPairsPerRun = 2'000'000;
constexpr u64 kFmacLatency = 4;

u32 sext(u32 v, unsigned bits) { return static_cast<u32>(static_cast<s32>(v << (32 - bits)) >> (32 - bits)); }

// The DMA address of a tag's ADDR field or of a chain's start: the scratchpad when SPR is set (or the address is in it),
// main RAM (physical) otherwise.
u32 dma_address(u32 a, bool spr) {
    if (spr || (a >= 0x7000'0000 && a < 0x7000'4000)) return 0x7000'0000 | (a & 0x3FF0);
    return a & 0x01FF'FFF0;
}

// The fields an upper or lower instruction names (VU User's Manual encodings, as src/recompiler/vu.cpp decodes them).
struct Fields {
    u32 dest, ft, fs, fd, bc;
};
Fields upper_fields(u32 w) { return {(w >> 21) & 15, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31, w & 3}; }

u8 field_of(u32 two_bits) { return static_cast<u8>(8 >> two_bits); } // x = 0 -> mask 8

} // namespace

Machine::Machine() {
    vu_.vf[0][3] = 0x3F80'0000;
    vu_.vu_r = 0x3F80'0000;
    flags_.push_back({0, 0, 0, 0, 0});
}

Machine::Flags Machine::visible_flags() const {
    Flags v = flags_.front();
    for (const Flags& f : flags_) { // in the order of issue, so in the order of `at`
        if (f.at > cycle_) break;
        if (f.set & kMac) v.mac = f.mac;
        if (f.set & kStatus) v.status = f.status;
        if (f.set & kClip) v.clip = f.clip;
    }
    return v;
}

void Machine::push_flags(u8 set) {
    flags_.push_back({cycle_ + kFmacLatency, vu_.vu_mac, vu_.vu_status, vu_.vu_clip, set});
    // Keep the history short: only entries that may still become visible, and what is visible now.
    if (flags_.size() > 16) {
        const Flags v = visible_flags();
        std::erase_if(flags_, [&](const Flags& f) { return f.at <= cycle_; });
        flags_.insert(flags_.begin(), v);
    }
}

std::vector<Kick> Machine::take_kicks() { return std::exchange(kicks_, {}); }

// ---- DMA and VIF1 ----

void Machine::send_chain(u32 address) {
    ++chains_;
    std::vector<u32> words, phase, source;
    std::array<u32, 2> stack{};
    u32 depth = 0, tag = dma_address(address, false);
    for (u32 guard = 0; guard < 65536; ++guard) {
        const u32 t0 = system::rd32(tag), t1 = system::rd32(tag + 4);
        const u32 qwc = t0 & 0xFFFF, id = (t0 >> 28) & 7, addr = dma_address(t1 & 0x7FFF'FFFF, (t1 >> 31) != 0);
        // TTE: the tag's upper 64 bits go to VIF1 as two words, in the second half of the tag's quadword.
        words.push_back(system::rd32(tag + 8)), phase.push_back(2), source.push_back(tag + 8);
        words.push_back(system::rd32(tag + 12)), phase.push_back(3), source.push_back(tag + 12);
        const bool inline_data = id == 1 || id == 2 || id == 5 || id == 6 || id == 7;
        const u32 data = inline_data ? tag + 16 : addr;
        for (u32 i = 0; i < qwc * 4; ++i) {
            words.push_back(system::rd32(data + 4 * i));
            phase.push_back(i & 3);
            source.push_back(data + 4 * i);
        }
        u32 next = 0;
        bool end = false;
        switch (id) {
        case 0: end = true; break;                        // refe
        case 1: next = tag + 16 + qwc * 16; break;        // cnt
        case 2: next = addr; break;                       // next
        case 3: case 4: next = tag + 16; break;           // ref, refs
        case 5:                                           // call
            if (depth == 2) { problem_ = "DMA call nested more than twice"; end = true; break; }
            stack[depth++] = tag + 16 + qwc * 16;
            next = addr;
            break;
        case 6: if (depth == 0) end = true; else next = stack[--depth]; break; // ret
        case 7: end = true; break;                        // end
        }
        if (end) break;
        tag = dma_address(next, false);
    }
    vif_run(words, phase, source);
}

void Machine::send_normal(u32 address, u32 qwc) {
    ++chains_;
    const u32 data = dma_address(address, false);
    std::vector<u32> words, phase, source;
    for (u32 i = 0; i < qwc * 4; ++i) {
        words.push_back(system::rd32(data + 4 * i));
        phase.push_back(i & 3);
        source.push_back(data + 4 * i);
    }
    vif_run(words, phase, source);
}

// The stream as VIF1 sees it, with each word's quadword phase (DIRECT data starts on a quadword, MPG on 64 bits) and the
// address it came from (the source of uploaded microcode).
void Machine::vif_run(const std::vector<u32>& words, const std::vector<u32>& phase, const std::vector<u32>& source) {
    size_t at = 0;
    const auto aligned = [&](u32 unit) {
        while (at < words.size() && (phase[at] % unit) != 0) ++at;
    };
    while (at < words.size()) {
        const u32 code = words[at++];
        const u32 cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
        switch (cmd) {
        case 0x00: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13: break; // NOP, MSKPATH3, MARK, FLUSHes
        case 0x01: cycle_cl_ = imm & 0xFF, cycle_wl_ = (imm >> 8) & 0xFF; break;
        case 0x02: offset_ = imm & 0x3FF, dbf_ = false, tops_ = base_; break;
        case 0x03: base_ = imm & 0x3FF; break;
        case 0x04: itops_ = imm & 0x3FF; break;
        case 0x05: mode_ = imm & 3; break;
        case 0x14: case 0x15: case 0x17: { // MSCAL, MSCALF, MSCNT
            top_ = tops_, itop_ = itops_;
            dbf_ = !dbf_;
            tops_ = base_ + (dbf_ ? offset_ : 0);
            auto& usage = usage_[current_upload()];
            if (cmd == 0x17) ++usage.resumes;
            else ++usage.starts;
            if (running_) run_program(cmd == 0x17 ? program_ : imm & 0x7FF);
            break;
        }
        case 0x20: if (at < words.size()) mask_ = words[at++]; break;
        case 0x30: for (u32 i = 0; i < 4 && at < words.size(); ++i) row_[i] = words[at++]; break;
        case 0x31: for (u32 i = 0; i < 4 && at < words.size(); ++i) col_[i] = words[at++]; break;
        case 0x4A: { // MPG: num instructions (0: 256) at the instruction address imm, 64-bit aligned
            aligned(2);
            const u32 count = num ? num : 256;
            for (u32 i = 0; i < count && at + 1 < words.size(); ++i, at += 2) {
                const u32 slot = (imm + i) & 2047;
                code_[slot] = words[at] | (u64{words[at + 1]} << 32);
                decoded_ok_[slot] = false;
                code_from_[slot] = source[at];
                if (slot == 0) ++usage_[current_upload()].loads;
            }
            break;
        }
        case 0x50: case 0x51: { // DIRECT, DIRECTHL: GIF data on PATH2, quadword aligned: its register writes are kept
            aligned(4);
            const size_t qwords = std::min<size_t>(imm ? imm : 65536, (words.size() - std::min(at, words.size())) / 4);
            gif_registers(words, at, qwords);
            at += size_t{imm ? imm : 65536} * 4;
            break;
        }
        default:
            if (cmd >= 0x60) {
                at = vif_unpack(words, at, code);
                break;
            }
            ++vif_unsupported_;
            problem_ = std::format("VIF1 code 0x{:08x} is not understood", code);
            return;
        }
    }
}

size_t Machine::vif_unpack(const std::vector<u32>& w, size_t at, u32 code) {
    const u32 cmd = (code >> 24) & 0x7F, num = ((code >> 16) & 0xFF) ? ((code >> 16) & 0xFF) : 256;
    const u32 vn = (cmd >> 2) & 3, vl = cmd & 3, imm = code & 0xFFFF;
    const bool masked = (cmd & 0x10) != 0, usn = (imm & 0x4000) != 0;
    u32 addr = imm & 0x3FF;
    if (imm & 0x8000) addr += tops_;
    const bool v45 = vl == 3;
    const u32 element_bits = v45 ? 16 : 32u >> vl, elements = v45 ? 1 : vn + 1;
    // A bit reader over the words that follow the code.
    u64 bit = 0;
    const auto read = [&](u32 bits) -> u32 {
        const size_t word = at + bit / 32;
        const u32 shift = bit % 32;
        u32 v = word < w.size() ? w[word] >> shift : 0;
        if (shift + bits > 32 && word + 1 < w.size()) v |= w[word + 1] << (32 - shift);
        bit += bits;
        return bits == 32 ? v : v & ((1u << bits) - 1);
    };
    const auto expand = [&](u32 v) -> u32 {
        if (element_bits == 32) return v;
        return usn ? v : sext(v, element_bits);
    };
    const u32 cl = cycle_cl_ ? cycle_cl_ : 1, wl = cycle_wl_ ? cycle_wl_ : 1;
    const bool filling = wl > cl;
    const u32 mode = v45 ? 0 : mode_; // V4-5 ignores STMOD
    for (u32 n = 0; n < num; ++n) {
        const u32 k = n % wl;
        const bool has_data = !filling || k < cl;
        const u32 dest = filling ? addr + n : addr + (n / wl) * cl + k;
        std::array<u32, 4> value{};
        if (has_data) {
            if (v45) {
                const u32 p = read(16);
                value = {(p & 0x1F) << 3, ((p >> 5) & 0x1F) << 3, ((p >> 10) & 0x1F) << 3, ((p >> 15) & 1) << 7};
            } else {
                for (u32 e = 0; e < elements; ++e) value[e] = expand(read(element_bits));
                if (vn == 0) value[1] = value[2] = value[3] = value[0];         // S: the scalar in every field
                else if (vn == 1) value[2] = value[0], value[3] = value[1];     // V2: x y x y (UNVERIFIED)
                else if (vn == 2) {                                              // V3: w is the next element (UNVERIFIED)
                    const u64 saved = bit;
                    value[3] = expand(read(element_bits));
                    bit = saved;
                }
            }
        } else {
            ++vif_unsupported_; // a filling write's extra quadwords (UNVERIFIED rules: written from the mask below)
        }
        u8* q = mem_.data() + size_t{dest & 0x3FF} * 16;
        for (u32 c = 0; c < 4; ++c) {
            u32 m = masked ? (mask_ >> ((std::min(k, 3u) * 4 + c) * 2)) & 3 : 0;
            if (!has_data && m == 0) m = 1;
            u32 out = 0;
            if (m == 0) {
                out = value[c];
                if (mode == 1) out += row_[c];
                else if (mode == 2) out += row_[c], row_[c] = out;
                else if (mode == 3) row_[c] = out; // reserved in the manual (UNVERIFIED)
            } else if (m == 1) {
                out = row_[c];
            } else if (m == 2) {
                out = col_[std::min(k, 3u)];
            } else {
                continue; // write-protected
            }
            std::memcpy(q + 4 * c, &out, 4);
        }
    }
    return at + (bit + 31) / 32;
}

// ---- VU1 ----

void Machine::run_program(u32 pc, u32 stop_before) {
    pc &= 2047;
    program_ = pc;
    late_vi_ = 0;
    ++run_serial_;
    // MSCNT resumes at another PC, and a later upload can reuse the same slot.
    entry_ = {current_upload(), pc};
    ProgramStats& stats = programs_[entry_];
    stats.source = code_from_[pc];
    stats_ = &stats;
    ++stats.runs;
    const u64 start = cycle_;
    bool ending = false, branch_pending = false;
    u32 end_countdown = 0, branch_target = 0, pairs = 0;
    const u32 started_at = pc;
    while (true) {
        if (++pairs > kMaxPairsPerRun) {
            ++stats.overruns;
            problem_ = std::format("the program at {} ran past {} instructions", started_at, kMaxPairsPerRun);
            break;
        }
        const bool was_ending = ending;
        step(pc, ending, end_countdown, branch_pending, branch_target);
        if (pc == stop_before) break; // isolated arithmetic loop in inspect --vu-programs
        if (was_ending) break; // the pair after the one with the E bit has run
    }
    program_ = pc; // MSCNT continues here
    stats.cycles += cycle_ - start;
}

// One instruction pair: the upper reads the registers as they were before the pair and its result is written last (it wins
// over the lower's write of the same register); flags, Q and P become visible after their latencies.
void Machine::step(u32& pc, bool& ending, u32& end_countdown, bool& branch_pending, u32& branch_target) {
    (void)end_countdown;
    const u64 word = code_[pc & 2047];
    if (listing_) {
        Executed& x = executed_[entry_][pc & 2047];
        if (!x.count) x.code = word, x.source = code_from_[pc & 2047];
        ++x.count;
    }
    // Decoded once per upload of the slot (MPG clears the mark).
    const u32 slot = pc & 2047;
    if (!decoded_ok_[slot]) decoded_[slot] = vu::decode(static_cast<u32>(word), static_cast<u32>(word >> 32)), decoded_ok_[slot] = true;
    const vu::Pair& p = decoded_[slot];
    ProgramStats& stats = *stats_;
    const Fields u = upper_fields(p.upper_word);
    const u32 lw = p.lower_word;
    const u32 l_ft = (lw >> 16) & 31, l_fs = (lw >> 11) & 31, l_fd = (lw >> 6) & 31, l_dest = (lw >> 21) & 15;
    const u32 it = l_ft & 15, is = l_fs & 15, id = l_fd & 15;
    // Stalls: a field of a VF register read before the op that writes it has completed (each field is checked by itself; Q,
    // P, I and ACC are never checked); an ILW's register tested by a branch; DIV and EFU waits.
    u64 need = cycle_;
    const auto needs = [&](u32 r, u32 mask) {
        if (!r) return;
        for (u32 c = 0; c < 4; ++c)
            if (mask & (8 >> c)) need = std::max(need, vf_ready_[r][c]);
    };
    switch (p.upper) {
    case Upper::NOP: break;
    case Upper::CLIP: needs(u.fs, 0xE), needs(u.ft, 1); break;
    case Upper::OPMULA: case Upper::OPMSUB: needs(u.fs, 0xE), needs(u.ft, 0xE); break;
    case Upper::ADDbc: case Upper::SUBbc: case Upper::MADDbc: case Upper::MSUBbc: case Upper::MULbc: case Upper::MAXbc:
    case Upper::MINIbc: case Upper::ADDAbc: case Upper::SUBAbc: case Upper::MADDAbc: case Upper::MSUBAbc: case Upper::MULAbc:
        needs(u.fs, u.dest), needs(u.ft, field_of(u.bc));
        break;
    case Upper::ADD: case Upper::SUB: case Upper::MADD: case Upper::MSUB: case Upper::MUL: case Upper::MAX: case Upper::MINI:
    case Upper::ADDA: case Upper::SUBA: case Upper::MADDA: case Upper::MSUBA: case Upper::MULA:
        needs(u.fs, u.dest), needs(u.ft, u.dest);
        break;
    default: needs(u.fs, u.dest); break; // the Q and I forms, ABS, ITOF and FTOI: ft is not a source
    }
    const u32 l_fsf = field_of((lw >> 21) & 3), l_ftf = field_of((lw >> 23) & 3);
    bool efu_wait = false;
    switch (p.lower) {
    case Lower::SQ: case Lower::SQI: case Lower::SQD: case Lower::MOVE: needs(l_fs, l_dest); break;
    case Lower::MR32: needs(l_fs, (l_dest >> 1) | ((l_dest & 1) << 3)); break; // x takes y, ..., w takes x
    case Lower::MTIR: case Lower::RINIT: case Lower::RXOR: needs(l_fs, l_fsf); break;
    case Lower::DIV: case Lower::RSQRT: needs(l_fs, l_fsf), needs(l_ft, l_ftf); break;
    case Lower::SQRT: needs(l_ft, l_ftf); break;
    case Lower::ESADD: case Lower::ERSADD: case Lower::ELENG: case Lower::ERLENG: case Lower::EATANxy: case Lower::EATANxz:
    case Lower::ESUM: needs(l_fs, l_dest), efu_wait = true; break;
    case Lower::ESQRT: case Lower::ERSQRT: case Lower::ERCPR: case Lower::ESIN: case Lower::EATAN: case Lower::EEXP:
        needs(l_fs, l_fsf), efu_wait = true;
        break;
    case Lower::WAITQ: need = std::max(need, q_ready_); break;
    case Lower::WAITP: efu_wait = true; break;
    case Lower::IBEQ: case Lower::IBNE: need = std::max({need, vi_ready_[it], vi_ready_[is]}); break;
    case Lower::IBLTZ: case Lower::IBGTZ: case Lower::IBLEZ: case Lower::IBGEZ: case Lower::JR: case Lower::JALR:
        need = std::max(need, vi_ready_[is]);
        break;
    default: break;
    }
    if (p.lower == Lower::DIV || p.lower == Lower::SQRT || p.lower == Lower::RSQRT) need = std::max(need, q_ready_);
    // An EFU stall ends a cycle before P is written; nothing can read P in that cycle.
    if (efu_wait && p_ready_) need = std::max(need, p_ready_ - 1);
    cycle_ = need;
    if (q_ready_ && cycle_ >= q_ready_) vu_.vu_q = q_pending_, q_ready_ = 0;
    if (p_ready_ && cycle_ + efu_wait >= p_ready_) p_ = p_pending_, p_ready_ = 0;

    // ---- upper: computed into a temporary from the registers before this pair ----
    alignas(16) u32 upper_out[4];
    bool upper_writes = false;
    u32 upper_reg = 0;
    u8 upper_mask = 0;
    u8 flags_changed = 0;
    {
        const u8 dest = static_cast<u8>(u.dest);
        const u32* s = vf(u.fs);
        const u32* t = vf(u.ft);
        const u32 bc = t[u.bc];
        std::memcpy(upper_out, vf(u.fd), 16);
        using F = v0::Fmac;
        const auto fmac = [&](F op, bool to_acc) {
            u32* out = to_acc ? vu_.vu_acc : upper_out;
            v0::exact::fmac(vu_, op, out, s, t, dest);
            if (!to_acc) upper_writes = true, upper_reg = u.fd, upper_mask = dest;
            flags_changed = kMac | kStatus;
        };
        const auto fmac_s = [&](F op, u32 scalar, bool to_acc) {
            u32* out = to_acc ? vu_.vu_acc : upper_out;
            v0::exact::fmac_scalar(vu_, op, out, s, scalar, dest);
            if (!to_acc) upper_writes = true, upper_reg = u.fd, upper_mask = dest;
            flags_changed = kMac | kStatus;
        };
        const u32 q = vu_.vu_q, i = vu_.vu_i;
        switch (p.upper) {
        case Upper::ADDbc: fmac_s(F::Add, bc, false); break;
        case Upper::SUBbc: fmac_s(F::Sub, bc, false); break;
        case Upper::MADDbc: fmac_s(F::Madd, bc, false); break;
        case Upper::MSUBbc: fmac_s(F::Msub, bc, false); break;
        case Upper::MULbc: fmac_s(F::Mul, bc, false); break;
        case Upper::ADDq: fmac_s(F::Add, q, false); break;
        case Upper::SUBq: fmac_s(F::Sub, q, false); break;
        case Upper::MADDq: fmac_s(F::Madd, q, false); break;
        case Upper::MSUBq: fmac_s(F::Msub, q, false); break;
        case Upper::MULq: fmac_s(F::Mul, q, false); break;
        case Upper::ADDi: fmac_s(F::Add, i, false); break;
        case Upper::SUBi: fmac_s(F::Sub, i, false); break;
        case Upper::MADDi: fmac_s(F::Madd, i, false); break;
        case Upper::MSUBi: fmac_s(F::Msub, i, false); break;
        case Upper::MULi: fmac_s(F::Mul, i, false); break;
        case Upper::ADD: fmac(F::Add, false); break;
        case Upper::SUB: fmac(F::Sub, false); break;
        case Upper::MADD: fmac(F::Madd, false); break;
        case Upper::MSUB: fmac(F::Msub, false); break;
        case Upper::MUL: fmac(F::Mul, false); break;
        case Upper::ADDAbc: fmac_s(F::Add, bc, true); break;
        case Upper::SUBAbc: fmac_s(F::Sub, bc, true); break;
        case Upper::MADDAbc: fmac_s(F::Madd, bc, true); break;
        case Upper::MSUBAbc: fmac_s(F::Msub, bc, true); break;
        case Upper::MULAbc: fmac_s(F::Mul, bc, true); break;
        case Upper::ADDAq: fmac_s(F::Add, q, true); break;
        case Upper::SUBAq: fmac_s(F::Sub, q, true); break;
        case Upper::MADDAq: fmac_s(F::Madd, q, true); break;
        case Upper::MSUBAq: fmac_s(F::Msub, q, true); break;
        case Upper::MULAq: fmac_s(F::Mul, q, true); break;
        case Upper::ADDAi: fmac_s(F::Add, i, true); break;
        case Upper::SUBAi: fmac_s(F::Sub, i, true); break;
        case Upper::MADDAi: fmac_s(F::Madd, i, true); break;
        case Upper::MSUBAi: fmac_s(F::Msub, i, true); break;
        case Upper::MULAi: fmac_s(F::Mul, i, true); break;
        case Upper::ADDA: fmac(F::Add, true); break;
        case Upper::SUBA: fmac(F::Sub, true); break;
        case Upper::MADDA: fmac(F::Madd, true); break;
        case Upper::MSUBA: fmac(F::Msub, true); break;
        case Upper::MULA: fmac(F::Mul, true); break;
        case Upper::OPMULA: v0::exact::opmula(vu_, s, t); flags_changed = kMac | kStatus; break;
        case Upper::OPMSUB:
            v0::exact::opmsub(vu_, upper_out, s, t);
            upper_writes = true, upper_reg = u.fd, upper_mask = 0xE;
            flags_changed = kMac | kStatus;
            break;
        case Upper::MAXbc: v0::vmax_scalar(upper_out, s, bc, dest), upper_writes = true, upper_reg = u.fd, upper_mask = dest; break;
        case Upper::MINIbc: v0::vmini_scalar(upper_out, s, bc, dest), upper_writes = true, upper_reg = u.fd, upper_mask = dest; break;
        case Upper::MAXi: v0::vmax_scalar(upper_out, s, i, dest), upper_writes = true, upper_reg = u.fd, upper_mask = dest; break;
        case Upper::MINIi: v0::vmini_scalar(upper_out, s, i, dest), upper_writes = true, upper_reg = u.fd, upper_mask = dest; break;
        case Upper::MAX: v0::vmax(upper_out, s, t, dest), upper_writes = true, upper_reg = u.fd, upper_mask = dest; break;
        case Upper::MINI: v0::vmini(upper_out, s, t, dest), upper_writes = true, upper_reg = u.fd, upper_mask = dest; break;
        case Upper::ABS: case Upper::ITOF0: case Upper::ITOF4: case Upper::ITOF12: case Upper::ITOF15:
        case Upper::FTOI0: case Upper::FTOI4: case Upper::FTOI12: case Upper::FTOI15: {
            std::memcpy(upper_out, vf(u.ft), 16);
            if (p.upper == Upper::ABS) v0::vabs(upper_out, s, dest);
            else if (p.upper >= Upper::ITOF0 && p.upper <= Upper::ITOF15)
                v0::vitof(upper_out, s, std::array{0u, 4u, 12u, 15u}[static_cast<u32>(p.upper) - static_cast<u32>(Upper::ITOF0)], dest);
            else
                v0::vftoi(upper_out, s, std::array{0u, 4u, 12u, 15u}[static_cast<u32>(p.upper) - static_cast<u32>(Upper::FTOI0)], dest);
            upper_writes = true, upper_reg = u.ft, upper_mask = dest;
            break;
        }
        case Upper::CLIP: v0::vclip(vu_, s, t[3]); flags_changed = kClip; break;
        case Upper::NOP: break;
        default: ++stats.unsupported; break;
        }
    }
    if (flags_changed) push_flags(flags_changed);

    // ---- lower ----
    const auto mem_q = [&](u32 qword) { return mem_.data() + size_t{qword & 0x3FF} * 16; };
    const auto load_q = [&](u32 reg, u32 qword, u32 dest) {
        if (!reg) return;
        const u8* m = mem_q(qword);
        for (u32 c = 0; c < 4; ++c)
            if (dest & (8 >> c)) std::memcpy(&vu_.vf[reg][c], m + 4 * c, 4), vf_ready_[reg][c] = cycle_ + kFmacLatency;
    };
    const auto store_q = [&](u32 reg, u32 qword, u32 dest) {
        u8* m = mem_q(qword);
        for (u32 c = 0; c < 4; ++c)
            if (dest & (8 >> c)) std::memcpy(m + 4 * c, &vu_.vf[reg][c], 4);
    };
    const auto set_vf = [&](u32 reg, const u32* v, u32 dest) {
        if (!reg) return;
        for (u32 c = 0; c < 4; ++c)
            if (dest & (8 >> c)) vu_.vf[reg][c] = v[c], vf_ready_[reg][c] = cycle_ + kFmacLatency;
    };
    u16* vi = vu_.vi;
    const u32 imm11 = sext(lw & 0x7FF, 11), imm15 = ((lw >> 10) & 0x7800) | (lw & 0x7FF), imm24 = lw & 0xFF'FFFF,
              imm12 = ((lw >> 10) & 0x800) | (lw & 0x7FF), imm5 = sext((lw >> 6) & 31, 5);
    const u32 fsf = (lw >> 21) & 3, ftf = (lw >> 23) & 3;
    const auto efu = [&](double value, u32 latency) {
        ++stats.efu_ops;
        float f = static_cast<float>(value);
        u32 bits;
        std::memcpy(&bits, &f, 4);
        p_pending_ = cpu::ps2f::flush(bits);
        p_ready_ = cycle_ + latency;
    };
    const auto fl = [&](u32 reg, u32 c) {
        float f;
        std::memcpy(&f, &vu_.vf[reg][c], 4);
        return static_cast<double>(f);
    };
    // A conditional branch in the cycle after an integer operation still reads that register's old value.
    const auto tested = [&](u32 r) { return r && r == late_vi_ && cycle_ == late_cycle_ ? late_value_ : vi[r]; };
    const u16 old_it = vi[it], old_is = vi[is], old_id = vi[id];
    bool branch = false;
    u32 target = 0;
    const u32 next = (pc + 1) & 2047;
    switch (p.lower) {
    case Lower::LoiImmediate: vu_.vu_i = lw; break;
    case Lower::LQ: load_q(l_ft, vi[is] + imm11, l_dest); break;
    case Lower::SQ: store_q(l_fs, vi[it] + imm11, l_dest); break;
    case Lower::LQI: load_q(l_ft, vi[is], l_dest); if (is) ++vi[is]; break;
    case Lower::SQI: store_q(l_fs, vi[it], l_dest); if (it) ++vi[it]; break;
    case Lower::LQD: if (is) --vi[is]; load_q(l_ft, vi[is], l_dest); break;
    case Lower::SQD: if (it) --vi[it]; store_q(l_fs, vi[it], l_dest); break;
    case Lower::ILW: case Lower::ILWR: {
        const u32 q = p.lower == Lower::ILW ? vi[is] + imm11 : vi[is];
        u32 c = 0;
        while (c < 3 && !(l_dest & (8 >> c))) ++c;
        u32 v;
        std::memcpy(&v, mem_q(q) + 4 * c, 4);
        if (it) vi[it] = static_cast<u16>(v);
        break;
    }
    case Lower::ISW: case Lower::ISWR: {
        const u32 q = p.lower == Lower::ISW ? vi[is] + imm11 : vi[is];
        const u32 v = vi[it];
        for (u32 c = 0; c < 4; ++c)
            if (l_dest & (8 >> c)) std::memcpy(mem_q(q) + 4 * c, &v, 4);
        break;
    }
    case Lower::IADDIU: if (it) vi[it] = static_cast<u16>(vi[is] + imm15); break;
    case Lower::ISUBIU: if (it) vi[it] = static_cast<u16>(vi[is] - imm15); break;
    case Lower::IADD: if (id) vi[id] = static_cast<u16>(vi[is] + vi[it]); break;
    case Lower::ISUB: if (id) vi[id] = static_cast<u16>(vi[is] - vi[it]); break;
    case Lower::IADDI: if (it) vi[it] = static_cast<u16>(vi[is] + imm5); break;
    case Lower::IAND: if (id) vi[id] = vi[is] & vi[it]; break;
    case Lower::IOR: if (id) vi[id] = vi[is] | vi[it]; break;
    case Lower::MOVE: set_vf(l_ft, vf(l_fs), l_dest); break;
    case Lower::MR32: {
        const u32* s = vf(l_fs);
        const u32 r[4] = {s[1], s[2], s[3], s[0]};
        set_vf(l_ft, r, l_dest);
        break;
    }
    case Lower::MFIR: {
        const u32 v = sext(vi[is], 16);
        const u32 r[4] = {v, v, v, v};
        set_vf(l_ft, r, l_dest);
        break;
    }
    case Lower::MTIR: if (it) vi[it] = static_cast<u16>(vf(l_fs)[fsf]); break;
    case Lower::MFP: { const u32 r[4] = {p_, p_, p_, p_}; set_vf(l_ft, r, l_dest); break; }
    case Lower::DIV: q_pending_ = v0::vdiv_flags(vu_, vf(l_fs)[fsf], vf(l_ft)[ftf]), q_ready_ = cycle_ + 7; break;
    case Lower::SQRT: q_pending_ = v0::vsqrt_flags(vu_, vf(l_ft)[ftf]), q_ready_ = cycle_ + 7; break;
    case Lower::RSQRT: q_pending_ = v0::vrsqrt_flags(vu_, vf(l_fs)[fsf], vf(l_ft)[ftf]), q_ready_ = cycle_ + 13; break;
    case Lower::WAITQ: case Lower::WAITP: break; // the stall above
    case Lower::FCEQ: vi[1] = (visible_flags().clip & 0xFF'FFFF) == imm24; break;
    case Lower::FCAND: vi[1] = (visible_flags().clip & imm24) != 0; break;
    case Lower::FCOR: vi[1] = ((visible_flags().clip | imm24) & 0xFF'FFFF) == 0xFF'FFFF; break;
    case Lower::FCSET: vu_.vu_clip = imm24; push_flags(kClip); break;
    case Lower::FCGET: if (it) vi[it] = static_cast<u16>(visible_flags().clip & 0xFFF); break;
    case Lower::FSEQ: if (it) vi[it] = (visible_flags().status & 0xFFF) == imm12; break;
    case Lower::FSAND: if (it) vi[it] = static_cast<u16>(visible_flags().status & imm12); break;
    case Lower::FSOR: if (it) vi[it] = static_cast<u16>((visible_flags().status & 0xFFF) | imm12); break;
    case Lower::FSSET: vu_.vu_status = (vu_.vu_status & 0x3F) | (imm12 & 0xFC0); push_flags(kStatus); break;
    case Lower::FMEQ: if (it) vi[it] = (visible_flags().mac & 0xFFFF) == vi[is]; break;
    case Lower::FMAND: if (it) vi[it] = static_cast<u16>(visible_flags().mac & vi[is]); break;
    case Lower::FMOR: if (it) vi[it] = static_cast<u16>(visible_flags().mac | vi[is]); break;
    case Lower::B: branch = true, target = (next + imm11) & 2047; break;
    case Lower::BAL: if (it) vi[it] = static_cast<u16>((pc + 2) & 2047); branch = true, target = (next + imm11) & 2047; break;
    case Lower::JR: branch = true, target = vi[is] & 2047; break;
    case Lower::JALR: { const u32 to = vi[is]; if (it) vi[it] = static_cast<u16>((pc + 2) & 2047); branch = true, target = to & 2047; break; }
    case Lower::IBEQ: branch = tested(it) == tested(is), target = (next + imm11) & 2047; break;
    case Lower::IBNE: branch = tested(it) != tested(is), target = (next + imm11) & 2047; break;
    case Lower::IBLTZ: branch = static_cast<s16>(tested(is)) < 0, target = (next + imm11) & 2047; break;
    case Lower::IBGTZ: branch = static_cast<s16>(tested(is)) > 0, target = (next + imm11) & 2047; break;
    case Lower::IBLEZ: branch = static_cast<s16>(tested(is)) <= 0, target = (next + imm11) & 2047; break;
    case Lower::IBGEZ: branch = static_cast<s16>(tested(is)) >= 0, target = (next + imm11) & 2047; break;
    case Lower::XTOP: if (it) vi[it] = static_cast<u16>(top_); break;
    case Lower::XITOP: if (it) vi[it] = static_cast<u16>(itop_); break;
    case Lower::XGKICK: xgkick(vi[is]); break;
    case Lower::RINIT: vu_.vu_r = 0x3F80'0000 | (vf(l_fs)[fsf] & 0x7F'FFFF); break;
    case Lower::RXOR: vu_.vu_r = 0x3F80'0000 | ((vu_.vu_r ^ vf(l_fs)[fsf]) & 0x7F'FFFF); break;
    case Lower::RGET: case Lower::RNEXT: {
        if (p.lower == Lower::RNEXT) {
            u32 x = vu_.vu_r & 0x7F'FFFF;
            x = ((x << 1) | (((x >> 4) ^ (x >> 22)) & 1)) & 0x7F'FFFF; // UNVERIFIED generator
            vu_.vu_r = 0x3F80'0000 | x;
        }
        const u32 r[4] = {vu_.vu_r, vu_.vu_r, vu_.vu_r, vu_.vu_r};
        set_vf(l_ft, r, l_dest);
        break;
    }
    // EFU: computed in double precision and flushed (UNVERIFIED: the unit's own series are not modelled bit for bit).
    case Lower::ESADD: efu(fl(l_fs, 0) * fl(l_fs, 0) + fl(l_fs, 1) * fl(l_fs, 1) + fl(l_fs, 2) * fl(l_fs, 2), 11); break;
    case Lower::ERSADD: efu(1.0 / (fl(l_fs, 0) * fl(l_fs, 0) + fl(l_fs, 1) * fl(l_fs, 1) + fl(l_fs, 2) * fl(l_fs, 2)), 18); break;
    case Lower::ELENG: efu(std::sqrt(fl(l_fs, 0) * fl(l_fs, 0) + fl(l_fs, 1) * fl(l_fs, 1) + fl(l_fs, 2) * fl(l_fs, 2)), 18); break;
    case Lower::ERLENG: efu(1.0 / std::sqrt(fl(l_fs, 0) * fl(l_fs, 0) + fl(l_fs, 1) * fl(l_fs, 1) + fl(l_fs, 2) * fl(l_fs, 2)), 24); break;
    case Lower::ESUM: efu(fl(l_fs, 0) + fl(l_fs, 1) + fl(l_fs, 2) + fl(l_fs, 3), 12); break;
    case Lower::ESQRT: efu(std::sqrt(std::abs(fl(l_fs, fsf))), 12); break;
    case Lower::ERSQRT: efu(1.0 / std::sqrt(std::abs(fl(l_fs, fsf))), 18); break;
    case Lower::ERCPR: efu(1.0 / fl(l_fs, fsf), 12); break;
    case Lower::ESIN: efu(std::sin(fl(l_fs, fsf)), 29); break;
    case Lower::EATAN: efu(std::atan(fl(l_fs, fsf)), 54); break;
    case Lower::EATANxy: efu(std::atan2(fl(l_fs, 1), fl(l_fs, 0)), 54); break;
    case Lower::EATANxz: efu(std::atan2(fl(l_fs, 2), fl(l_fs, 0)), 54); break;
    case Lower::EEXP: efu(std::exp(-fl(l_fs, fsf)), 44); break;
    default: ++stats.unsupported; break;
    }
    vi[0] = 0;
    late_vi_ = 0;
    switch (p.lower) {
    case Lower::IADD: case Lower::ISUB: case Lower::IAND: case Lower::IOR: late_vi_ = id, late_value_ = old_id; break;
    case Lower::IADDI: case Lower::IADDIU: case Lower::ISUBIU: case Lower::MTIR: case Lower::SQI: case Lower::SQD:
        late_vi_ = it, late_value_ = old_it;
        break;
    case Lower::LQI: case Lower::LQD: late_vi_ = is, late_value_ = old_is; break;
    case Lower::ILW: case Lower::ILWR: vi_ready_[it] = it ? cycle_ + kFmacLatency : 0; break;
    default: break; // a branch may follow a flag test at once; no upload has one right after XTOP or XITOP
    }
    late_cycle_ = cycle_ + 1;

    // The upper's result: written after the lower's (the upper wins a shared destination), valid FMAC latency later.
    if (upper_writes && upper_reg) {
        for (u32 c = 0; c < 4; ++c)
            if (upper_mask & (8 >> c)) vu_.vf[upper_reg][c] = upper_out[c], vf_ready_[upper_reg][c] = cycle_ + kFmacLatency;
    }
    vu_.vf[0][0] = vu_.vf[0][1] = vu_.vf[0][2] = 0, vu_.vf[0][3] = 0x3F80'0000;

    // Control flow: a branch takes effect after its delay slot; the E bit ends the program after the next pair.
    ++cycle_;
    if (p.e) ending = true;
    if (branch_pending) {
        branch_pending = false;
        pc = branch_target;
    } else {
        pc = next;
    }
    if (branch) branch_pending = true, branch_target = target;
}

// ---- GIF register writes from PATH2 and PATH3 ----

void Machine::register_write(u8 reg, u64 value) {
    if (reg == 0x18) xyoffset_ = value; // XYOFFSET_1
}

// The GIF packets in `qwords` quadwords of `words` from `first`: only the registers they write are kept (A+D in PACKED
// mode, REGLIST); IMAGE data is skipped.
void Machine::gif_registers(const std::vector<u32>& words, size_t first, size_t qwords) {
    const auto w = [&](size_t q, u32 i) { return first + q * 4 + i < words.size() ? words[first + q * 4 + i] : 0u; };
    size_t q = 0;
    while (q < qwords) {
        const u64 lo = w(q, 0) | (u64{w(q, 1)} << 32), hi = w(q, 2) | (u64{w(q, 3)} << 32);
        ++q;
        const u32 nloop = lo & 0x7FFF, flg = (lo >> 58) & 3;
        const u32 nreg = ((lo >> 60) & 15) ? static_cast<u32>((lo >> 60) & 15) : 16;
        if (flg == 0) {
            for (u32 n = 0; n < nloop && q < qwords; ++n)
                for (u32 r = 0; r < nreg && q < qwords; ++r, ++q)
                    if (((hi >> (4 * r)) & 15) == 0xE) register_write(static_cast<u8>(w(q, 2)), w(q, 0) | (u64{w(q, 1)} << 32));
        } else if (flg == 1) {
            const u32 count = nloop * nreg;
            for (u32 n = 0; n < count; ++n) {
                const size_t at = q + n / 2;
                register_write(static_cast<u8>((hi >> (4 * (n % nreg))) & 15), w(at, (n & 1) * 2) | (u64{w(at, (n & 1) * 2 + 1)} << 32));
            }
            q += (count + 1) / 2;
        } else {
            q += nloop;
        }
    }
}

void Machine::send_gif(u32 address, u32 qwc) {
    std::vector<u32> words;
    if (qwc) {
        const u32 data = dma_address(address, false);
        for (u32 i = 0; i < qwc * 4; ++i) words.push_back(system::rd32(data + 4 * i));
    } else {
        std::array<u32, 2> stack{};
        u32 depth = 0, tag = dma_address(address, false);
        for (u32 guard = 0; guard < 65536; ++guard) {
            const u32 t0 = system::rd32(tag), t1 = system::rd32(tag + 4);
            const u32 n = t0 & 0xFFFF, id = (t0 >> 28) & 7, addr = dma_address(t1 & 0x7FFF'FFFF, (t1 >> 31) != 0);
            const bool inline_data = id == 1 || id == 2 || id == 5 || id == 6 || id == 7;
            const u32 data = inline_data ? tag + 16 : addr;
            for (u32 i = 0; i < n * 4; ++i) words.push_back(system::rd32(data + 4 * i));
            u32 next = 0;
            bool end = false;
            switch (id) {
            case 0: case 7: end = true; break;
            case 1: next = tag + 16 + n * 16; break;
            case 2: next = addr; break;
            case 3: case 4: next = tag + 16; break;
            case 5: if (depth == 2) end = true; else stack[depth++] = tag + 16 + n * 16, next = addr; break;
            case 6: if (depth == 0) end = true; else next = stack[--depth]; break;
            }
            if (end) break;
            tag = dma_address(next, false);
        }
    }
    gif_registers(words, 0, words.size() / 4);
}

// ---- GIF (PATH1) ----

void Machine::xgkick(u32 address) {
    Kick kick;
    kick.program = program_;
    kick.upload = entry_.first;
    kick.code_source = code_from_[program_ & 2047];
    kick.run = run_serial_;
    kick.xyoffset = xyoffset_;
    if (capture_constants_) {
        kick.constants.resize(64 * 4);
        std::memcpy(kick.constants.data(), mem_.data() + 960 * 16, 64 * 16);
    }
    ProgramStats& stats = *stats_;
    ++stats.kicks;
    u32 qa = address & 0x3FF;
    const auto qword = [&](u32 index, u32 w) {
        u32 v;
        std::memcpy(&v, mem_.data() + size_t{index & 0x3FF} * 16 + 4 * w, 4);
        return v;
    };
    for (u32 i = 0; i < 4; ++i) kick.view_axis[i] = qword(1008 + i, 3);
    bool first_vertex = true;
    const auto vertex = [&](GifVertex v) {
        v.prim = static_cast<u16>(prim_), v.queued = ++queued_;
        if (first_vertex) kick.prim = static_cast<u32>(prim_), first_vertex = false;
        kick.vertices.push_back(v);
        ++stats.vertices;
    };
    const auto a_d = [&](u8 reg, u64 value) {
        kick.registers.emplace_back(reg, value);
        register_write(reg, value);
        if (reg == 0x18) kick.xyoffset = value;
        switch (reg) {
        case 0x00: prim_ = value & 0x7FF, queued_ = 0; break;
        case 0x01:
            current_.r = static_cast<u8>(value), current_.g = static_cast<u8>(value >> 8);
            current_.b = static_cast<u8>(value >> 16), current_.a = static_cast<u8>(value >> 24);
            current_.q = static_cast<u32>(value >> 32);
            break;
        case 0x02: current_.s = static_cast<u32>(value), current_.t = static_cast<u32>(value >> 32); break;
        case 0x0A: current_.fog = static_cast<u8>(value >> 56); break;
        case 0x04: case 0x0C: { // XYZF2, XYZF3
            GifVertex v = current_;
            v.x = static_cast<u16>(value), v.y = static_cast<u16>(value >> 16);
            v.z = static_cast<u32>((value >> 32) & 0xFF'FFFF), v.fog = static_cast<u8>(value >> 56);
            v.drawing = reg == 0x04;
            vertex(v);
            break;
        }
        case 0x05: case 0x0D: { // XYZ2, XYZ3
            GifVertex v = current_;
            v.x = static_cast<u16>(value), v.y = static_cast<u16>(value >> 16), v.z = static_cast<u32>(value >> 32);
            v.drawing = reg == 0x05;
            vertex(v);
            break;
        }
        default: break;
        }
    };
    for (u32 tags = 0; tags < 1024; ++tags) {
        const u64 lo = qword(qa, 0) | (u64{qword(qa, 1)} << 32), hi = qword(qa, 2) | (u64{qword(qa, 3)} << 32);
        ++qa;
        const u32 nloop = lo & 0x7FFF, nreg = static_cast<u32>((lo >> 60) & 15) ? static_cast<u32>((lo >> 60) & 15) : 16;
        const bool eop = (lo >> 15) & 1, pre = (lo >> 46) & 1;
        const u32 flg = (lo >> 58) & 3;
        if (nloop) { // with NLOOP 0 only EOP counts
            q_gif_ = 0x3F80'0000;
            if (pre && flg == 0) a_d(0x00, (lo >> 47) & 0x7FF); // PRE is for PACKED data
        }
        if (flg == 0) { // PACKED
            for (u32 n = 0; n < nloop; ++n)
                for (u32 r = 0; r < nreg; ++r, ++qa) {
                    const u32 desc = static_cast<u32>((hi >> (4 * r)) & 15);
                    const u32 w0 = qword(qa, 0), w1 = qword(qa, 1), w2 = qword(qa, 2), w3 = qword(qa, 3);
                    switch (desc) {
                    case 0x0: a_d(0x00, w0 & 0x7FF); break;
                    case 0x1:
                        a_d(0x01, (w0 & 0xFF) | ((w1 & 0xFF) << 8) | ((w2 & 0xFF) << 16) | (u64{w3 & 0xFF} << 24) |
                                      (u64{q_gif_} << 32));
                        break;
                    case 0x2: q_gif_ = w2, a_d(0x02, w0 | (u64{w1} << 32)); break;
                    case 0x3: break; // UV
                    case 0x4: {
                        const bool adc = (w3 >> 15) & 1;
                        a_d(adc ? 0x0C : 0x04, (w0 & 0xFFFF) | ((w1 & 0xFFFF) << 16) | (u64{(w2 >> 4) & 0xFF'FFFF} << 32) |
                                                   (u64{(w3 >> 4) & 0xFF} << 56));
                        break;
                    }
                    case 0x5: {
                        const bool adc = (w3 >> 15) & 1;
                        a_d(adc ? 0x0D : 0x05, (w0 & 0xFFFF) | ((w1 & 0xFFFF) << 16) | (u64{w2} << 32));
                        break;
                    }
                    case 0xA: current_.fog = static_cast<u8>((w3 >> 4) & 0xFF); break;
                    case 0xE: a_d(static_cast<u8>(w2 & 0xFF), w0 | (u64{w1} << 32)); break;
                    case 0xF: break;
                    default: a_d(static_cast<u8>(desc), w0 | (u64{w1} << 32)); break; // TEX0, CLAMP and the like
                    }
                }
        } else if (flg == 1) { // REGLIST: 64-bit values, two a quadword
            const u32 count = nloop * nreg;
            for (u32 n = 0; n < count; ++n) {
                const u32 q = qa + n / 2, h = (n & 1) * 2;
                const u64 value = qword(q, h) | (u64{qword(q, h + 1)} << 32);
                a_d(static_cast<u8>((hi >> (4 * (n % nreg))) & 15), value);
            }
            qa += (count + 1) / 2;
        } else {
            qa += nloop; // IMAGE
        }
        if (eop) break;
    }
    kicks_.push_back(std::move(kick));
}

} // namespace p3fes::vu1check
