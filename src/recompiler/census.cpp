#include "recompiler/census.h"

#include <map>
#include <set>
#include <cstring>

#include "common/sha256.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/vu.h"

namespace p3fes {

using ee::Analysis;
using ee::Function;

namespace {

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

bool ident_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool ident_char(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

// A function name looks like one: mixed case or an underscore, and not a plain word.
bool looks_like_function(std::string_view id) {
    if (id.size() < 5) return false;
    bool upper = false, lower_case = false, underscore = false;
    for (const char c : id) {
        upper |= c >= 'A' && c <= 'Z';
        lower_case |= c >= 'a' && c <= 'z';
        underscore |= c == '_';
    }
    if (!underscore && !(upper && lower_case)) return false;
    // "Error", "Warning" and the like are words, not names: a name has a capital after its first letter
    // or an underscore.
    if (!underscore) {
        bool inner_upper = false;
        for (size_t i = 1; i < id.size(); ++i) inner_upper |= id[i] >= 'A' && id[i] <= 'Z';
        if (!inner_upper) return false;
    }
    static constexpr std::string_view words[] = {"Internal", "Warning", "CAUTION", "Illegal", "Illigal", "WARNING"};
    for (const auto w : words)
        if (id == w) return false;
    return true;
}

std::string_view read_ident(std::string_view s, size_t at) {
    size_t end = at;
    while (end < s.size() && ident_char(s[end])) ++end;
    return s.substr(at, end - at);
}

// A function name a message gives: "Name: ...", "Name; ...", "Name(...)", "[Name] ...", "E1234567 Name: ...",
// "... (Name)" or "... in Name.".
std::string name_from_message(std::string_view s) {
    size_t at = 0;
    while (at < s.size() && s[at] == ' ') ++at;
    if (at < s.size() && s[at] == '[') {
        const auto id = read_ident(s, at + 1);
        if (at + 1 + id.size() < s.size() && s[at + 1 + id.size()] == ']' && looks_like_function(id))
            return std::string(id);
    }
    // CRI error codes: E followed by digits (and sometimes a letter), then ':' or a space.
    if (at + 2 < s.size() && s[at] == 'E' && s[at + 1] >= '0' && s[at + 1] <= '9') {
        size_t p = at + 1;
        while (p < s.size() && ident_char(s[p])) ++p;
        while (p < s.size() && (s[p] == ':' || s[p] == ' ')) ++p;
        at = p;
    }
    if (at < s.size() && ident_start(s[at])) {
        const auto id = read_ident(s, at);
        size_t p = at + id.size();
        while (p < s.size() && s[p] == ' ') ++p;
        if (p < s.size() && (s[p] == ':' || s[p] == ';' || s[p] == '(') && looks_like_function(id))
            return std::string(id);
    }
    // Trailing forms.
    std::string_view t = s;
    while (!t.empty() && (t.back() == '\n' || t.back() == '.' || t.back() == ' ')) t.remove_suffix(1);
    if (!t.empty() && t.back() == ')') {
        const size_t open = t.rfind('(');
        if (open != std::string_view::npos) {
            const auto id = t.substr(open + 1, t.size() - open - 2);
            if (read_ident(id, 0).size() == id.size() && looks_like_function(id)) return std::string(id);
        }
    }
    if (const size_t in = t.rfind(" in "); in != std::string_view::npos) {
        const auto id = t.substr(in + 4);
        if (!id.empty() && read_ident(id, 0).size() == id.size() && looks_like_function(id)) return std::string(id);
    }
    return {};
}

std::string library_of(std::string_view name) {
    struct Prefix {
        std::string_view prefix, library;
    };
    static constexpr Prefix prefixes[] = {
        {"sceGs", "Sony libgraph"},   {"sceDma", "Sony libdma"},   {"sceCd", "Sony libcdvd"},
        {"scePad", "Sony libpad"},    {"sceDbc", "Sony libdbc"},   {"sceMc", "Sony libmc2"},
        {"sceSd", "Sony libsdr"},     {"sceSif", "Sony libkernl"}, {"sceIpu", "Sony libipu"},
        {"sceVu0", "Sony libvu0"},    {"sce", "Sony SDK"},         {"ADX", "CRI ADX"},
        {"adx", "CRI ADX"},           {"AHX", "CRI ADX"},          {"PS2RNA", "CRI ADX"},
        {"ps2rna", "CRI ADX"},        {"DTX", "CRI ADX"},          {"DTR", "CRI ADX"},
        {"SJ", "CRI ADX"},            {"SVM", "CRI ADX"},          {"MWSF", "CRI Sofdec"},
        {"mwPly", "CRI Sofdec"},      {"mwSfd", "CRI Sofdec"},     {"mwl", "CRI Sofdec"},
        {"SFD", "CRI Sofdec"},        {"MPV", "CRI Sofdec"},       {"M2V", "CRI Sofdec"},
        {"CVFS", "CRI CVFS"},         {"cvFs", "CRI CVFS"},        {"ROFS", "CRI ROFS"},
        {"rofs", "CRI ROFS"},         {"AIXP", "CRI ADX"},         {"LSC_", "CRI ADX"},
        {"dvCi", "CRI CVFS"},         {"htCi", "CRI CVFS"},        {"mfCi", "CRI CVFS"},
        {"mfci", "CRI CVFS"},         {"Mwsfd", "CRI Sofdec"},     {"mwsf", "CRI Sofdec"},
        {"mw_sfd", "CRI Sofdec"},     {"MWSTM", "CRI Sofdec"},     {"sfxcnv", "CRI Sofdec"},
        {"PS2All", "RenderWare"},     {"Rw", "RenderWare"},
        {"Rp", "RenderWare"},         {"_rw", "RenderWare"},       {"Rt", "RenderWare"},
    };
    for (const Prefix& p : prefixes)
        if (name.starts_with(p.prefix)) return std::string(p.library);
    return {};
}

struct StringRef {
    u32 pc, address;
    std::string_view text;
};

std::vector<StringRef> string_refs(const Analysis& a) {
    std::vector<StringRef> refs;
    for (const ee::ConstantRef& c : a.constants()) {
        if (c.kind != ee::RefKind::Address || a.is_code(c.value)) continue;
        const std::string_view t = a.image().text_at(c.value);
        if (t.size() >= 3) refs.push_back({c.pc, c.value, t});
    }
    return refs;
}

// Every printable NUL-terminated string of at least `min` characters in the image.
std::vector<std::pair<u32, std::string_view>> all_strings(const EeImage& image, size_t min) {
    std::vector<std::pair<u32, std::string_view>> out;
    const auto img = image.image();
    size_t i = 0;
    while (i < img.size()) {
        size_t j = i;
        while (j < img.size() &&
               ((img[j] >= 0x20 && img[j] < 0x7f) || img[j] == '\n' || img[j] == '\r' || img[j] == '\t'))
            ++j;
        if (j < img.size() && img[j] == 0 && j - i >= min)
            out.emplace_back(image.base() + static_cast<u32>(i),
                             std::string_view(reinterpret_cast<const char*>(img.data() + i), j - i));
        i = j + 1;
    }
    return out;
}

std::string tsv_text(std::string_view s) {
    std::string t;
    for (const char c : s) t += (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
    return t;
}

}  // namespace

std::map<u32, NamedFunction> identify_functions(const Analysis& a) {
    std::map<u32, NamedFunction> named;
    // Kernel-call stubs: li v1, N; syscall; jr ra (and its delay slot).
    for (const ee::SyscallSite& s : a.syscalls()) {
        const Function* f = a.function_containing(s.pc);
        if (!f || !s.known_number || f->instructions > 6) continue;
        const std::string_view name = ps2::syscall_name(s.number);
        if (name.empty()) continue;
        named[f->start] = {std::string(name), "Sony libkernl", std::format("syscall {}", s.number)};
    }
    // Names messages give.
    std::map<u32, std::map<std::string, std::string>> candidates;  // function -> name -> first message
    for (const StringRef& r : string_refs(a)) {
        const Function* f = a.function_containing(r.pc);
        if (!f) continue;
        const std::string name = name_from_message(r.text);
        if (!name.empty()) candidates[f->start].emplace(name, std::string(r.text));
    }
    std::map<std::string, std::vector<u32>> claims;
    for (const auto& [fn, names] : candidates)
        if (names.size() == 1) claims[names.begin()->first].push_back(fn);
    for (const auto& [name, fns] : claims) {
        if (fns.size() != 1 || named.contains(fns[0])) continue;
        const std::string& message = candidates[fns[0]].begin()->second;
        named[fns[0]] = {name, library_of(name), "message: " + tsv_text(message)};
    }
    return named;
}

namespace {

// A VU microprogram upload: one or more chained DMA packets, each a tag (cnt, next, ret or end) with
// QWC quadwords of inline data, a VIF NOP or FLUSH, and an MPG of that many instructions.
struct VuUpload {
    u32 header = 0;           // the first DMA tag
    u32 chunks = 0;
    u32 load_start = 0, load_end = 0;  // instruction indices in micro memory
    std::vector<u32> code;    // byte address of each chunk's code
    std::vector<u32> counts;  // instructions in each chunk
    u32 instructions = 0, nops = 0, e_bits = 0, xgkicks = 0, loi = 0, invalid = 0;
    std::string dma_ids;
    std::string sha256;
    std::optional<u32> duplicate_of;
};

struct MpgChunk {
    u32 code, count, address;  // byte address of the code, instructions, load address (instruction index)
};

struct CodePacket {
    u32 qwc = 0, dma_id = 0;
    std::vector<MpgChunk> chunks;
};

// A DMA packet (tag with inline data) whose VIF stream, starting in the tag's upper half, holds only
// MPG uploads and the VIF codes that go with them.
std::optional<CodePacket> code_packet(const Analysis& a, u32 q) {
    const EeImage& img = a.image();
    if (!img.contains(q, 16) || (q & 15) || a.is_code(q)) return std::nullopt;
    const u32 tag = img.word(q);
    CodePacket p;
    p.dma_id = (tag >> 28) & 7;
    p.qwc = tag & 0xffff;
    if (!(p.dma_id == 1 || p.dma_id == 2 || p.dma_id == 6 || p.dma_id == 7) || (tag & 0x03ff0000) || p.qwc == 0)
        return std::nullopt;
    const u32 end = q + 16 + p.qwc * 16;
    if (!img.contains(q, end - q)) return std::nullopt;
    u32 at = q + 8;
    while (at < end) {
        const u32 code = img.word(at);
        const u32 cmd = (code >> 24) & 0x7f;
        const u32 num = (code >> 16) & 0xff;
        at += 4;
        switch (cmd) {
            case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07:
            case 0x10: case 0x11: case 0x13:
                break;
            case 0x20: at += 4; break;
            case 0x30: case 0x31: at += 16; break;
            case 0x4a: {
                const u32 count = num ? num : 256;
                if (at & 7) return std::nullopt;  // MPG data is 64-bit aligned
                p.chunks.push_back({at, count, code & 0xffff});
                at += count * 8;
                break;
            }
            default: return std::nullopt;
        }
    }
    if (at != end || p.chunks.empty()) return std::nullopt;
    for (const MpgChunk& c : p.chunks)
        if (c.address + c.count > 2048) return std::nullopt;
    return p;
}

std::vector<VuUpload> find_vu_uploads(const Analysis& a) {
    const EeImage& img = a.image();
    std::vector<VuUpload> uploads;
    std::set<u32> consumed;
    static constexpr std::string_view ids = "rcnr  re";  // refe cnt next ref refs call ret end
    for (u32 q = (img.base() + 15) & ~15u; q + 16 <= img.end(); q += 16) {
        if (consumed.contains(q)) continue;
        auto p = code_packet(a, q);
        if (!p) continue;
        VuUpload u;
        u.header = q;
        u.load_start = p->chunks.front().address;
        u.load_end = u.load_start;
        u32 at = q;
        Sha256 hash;
        std::set<u32> chain;
        while (p && chain.insert(at).second) {
            u.dma_ids += ids[p->dma_id];
            for (const MpgChunk& c : p->chunks) {
                ++u.chunks;
                u.code.push_back(c.code);
                u.counts.push_back(c.count);
                u.load_start = std::min(u.load_start, c.address);
                u.load_end = std::max(u.load_end, c.address + c.count);
                for (u32 i = 0; i < c.count; ++i) {
                    const u32 pc = c.code + i * 8;
                    const vu::Pair pr = vu::decode(img.word(pc), img.word(pc + 4));
                    ++u.instructions;
                    u.invalid += !pr.valid();
                    u.nops += pr.upper == vu::Upper::NOP;
                    u.e_bits += pr.e;
                    u.xgkicks += pr.lower == vu::Lower::XGKICK;
                    u.loi += pr.i;
                }
                hash.update(img.image().subspan(c.code - img.base(), c.count * 8));
            }
            if (p->dma_id == 6 || p->dma_id == 7) break;  // ret and end close the chain
            at = p->dma_id == 2 ? img.word(at + 4) : at + 16 + p->qwc * 16;
            p = code_packet(a, at);
        }
        u.sha256 = hex(hash.finish());
        // Real microcode decodes cleanly; a header-shaped accident in data does not.
        if (p && (p->dma_id == 6 || p->dma_id == 7) && u.invalid * 50 <= u.instructions && u.e_bits > 0) {
            consumed.insert(chain.begin(), chain.end());
            uploads.push_back(std::move(u));
        }
    }
    std::map<std::string, u32> first;
    for (VuUpload& u : uploads) {
        const auto [it, inserted] = first.emplace(u.sha256, u.header);
        if (!inserted) u.duplicate_of = it->second;
    }
    return uploads;
}

// Constant arguments (r4-r11, the EABI's a0-a7) at a call: straight-line code before the call and its
// delay slot.
std::array<std::optional<u32>, 8> call_arguments(const Analysis& a, u32 call_pc) {
    std::array<std::optional<u32>, 32> v{};
    const Function* f = a.function_containing(call_pc);
    u32 from = std::max(a.image().base(), call_pc >= 64 ? call_pc - 64 : 0);
    if (f) from = std::max(from, f->start);
    for (u32 pc = from; pc <= call_pc + 4; pc += 4) {
        if (!a.image().contains(pc, 4)) break;
        if (pc <= call_pc && (a.is_block_entry(pc) || !a.is_code(pc))) v.fill(std::nullopt);
        const ee::Insn in = ee::decode(a.image().word(pc));
        if (pc == call_pc) {
            if (ee::is_link(in.op)) v[ee::gpr_dest(in)] = pc + 8;
            continue;
        }
        if (ee::has_delay_slot(in.op) || in.op == ee::Op::SYSCALL || !a.is_code(pc)) {
            v.fill(std::nullopt);
            continue;
        }
        std::optional<u32> produced;
        int dest = -1;
        switch (in.op) {
            case ee::Op::LUI: produced = in.uimm << 16; dest = in.rt; break;
            case ee::Op::ADDIU: case ee::Op::DADDIU:
                dest = in.rt;
                if (in.rs == 0) produced = static_cast<u32>(in.imm);
                else if (v[in.rs]) produced = *v[in.rs] + static_cast<u32>(in.imm);
                break;
            case ee::Op::ORI:
                dest = in.rt;
                if (in.rs == 0) produced = in.uimm;
                else if (v[in.rs]) produced = *v[in.rs] | in.uimm;
                break;
            case ee::Op::ADDU: case ee::Op::DADDU: case ee::Op::OR:
                dest = in.rd;
                if (in.rt == 0 && v[in.rs]) produced = v[in.rs];
                else if (in.rs == 0 && v[in.rt]) produced = v[in.rt];
                else if (in.rs == 0 && in.rt == 0) produced = 0;
                break;
            default:
                dest = ee::gpr_dest(in);
                break;
        }
        if (dest > 0) v[dest] = produced;
    }
    std::array<std::optional<u32>, 8> args;
    for (int i = 0; i < 8; ++i) args[i] = v[4 + i];
    return args;
}

}  // namespace

std::array<std::optional<u32>, 8> constant_call_arguments(const Analysis& a, u32 call_pc) {
    return call_arguments(a, call_pc);
}

// Reassemble a single known upload in instruction address order. Chunk
// boundaries are not instructions and need not coincide with basic blocks.
std::string read_vu_program(const Analysis& a, u32 header, std::span<u64> code) {
    const EeImage& img = a.image();
    std::set<u32> seen;
    Sha256 hash;
    u32 at = header, loaded = 0;
    for (;;) {
        const auto packet = code_packet(a, at);
        if (!packet || !seen.insert(at).second) fail("bad upload chain at {}", hex32(at));
        for (const auto& c : packet->chunks) {
            // Machine::run_program uses the first instruction's source to name the active upload.
            if (c.address != loaded || (!loaded && c.code != header + 16) || c.address + c.count > code.size())
                fail("unexpected VU load range at {}", hex32(at));
            loaded += c.count;
            const auto bytes = img.image().subspan(c.code - img.base(), c.count * 8);
            hash.update(bytes);
            std::memcpy(code.data() + c.address, bytes.data(), bytes.size());
        }
        if (packet->dma_id == 6 || packet->dma_id == 7) break;
        at = packet->dma_id == 2 ? img.word(at + 4) : at + 16 + packet->qwc * 16;
    }
    if (loaded != code.size()) fail("incomplete VU program at {}", hex32(header));
    return hex(hash.finish());
}

void census_executable(const Analysis& a, const fs::path& knowledge, JsonWriter& out) {
    const EeImage& img = a.image();
    const std::map<u32, NamedFunction> named = identify_functions(a);
    const auto name_of = [&](u32 fn) -> std::string {
        if (auto it = named.find(fn); it != named.end()) return it->second.name;
        return {};
    };
    const auto fn_label = [&](u32 pc) -> std::string {
        const Function* f = a.function_containing(pc);
        if (!f) return "?";
        const std::string n = name_of(f->start);
        return n.empty() ? hex32(f->start) : std::format("{} ({})", hex32(f->start), n);
    };

    // functions.tsv
    {
        std::string t = "start\tend\tinstructions\tseed\tdirect_path_from_entry\tname\tlibrary\tevidence\n";
        for (const auto& [va, f] : a.functions()) {
            const auto it = named.find(va);
            t += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", hex32(f.start), hex32(f.end), f.instructions,
                             ee::seed_name(f.seed), f.from_entry ? "yes" : "no",
                             it != named.end() ? it->second.name : "", it != named.end() ? it->second.library : "",
                             it != named.end() ? it->second.evidence : "");
        }
        write_text(knowledge / "functions.tsv", t);
    }

    // Instructions in reached code.
    std::map<std::string, std::pair<ee::Class, u64>> mnemonics;
    std::map<std::string, std::set<u32>> mnemonic_functions;
    std::map<ee::Class, u64> classes;
    std::vector<std::pair<u32, u32>> vcallms;  // (pc, VU0 micro address)
    for (const auto& [va, f] : a.functions()) {
        for (u32 pc = f.start; pc < f.end; pc += 4) {
            if (!a.is_code(pc)) continue;
            const ee::Insn in = ee::decode(img.word(pc));
            const std::string m = in.word == 0 ? std::string("nop") : ee::mnemonic(in);
            auto& entry = mnemonics[m];
            entry.first = ee::op_class(in.op);
            ++entry.second;
            mnemonic_functions[m].insert(f.start);
            ++classes[ee::op_class(in.op)];
            if (in.op == ee::Op::VCALLMS) vcallms.emplace_back(pc, in.uimm * 8);
            if (in.op == ee::Op::VCALLMSR) vcallms.emplace_back(pc, ~0u);
        }
    }
    {
        std::vector<std::pair<std::string, std::pair<ee::Class, u64>>> rows(mnemonics.begin(), mnemonics.end());
        std::ranges::sort(rows, [](const auto& x, const auto& y) {
            return x.second.second != y.second.second ? x.second.second > y.second.second : x.first < y.first;
        });
        std::string t = "mnemonic\tclass\tcount\tfunctions\n";
        for (const auto& [m, info] : rows)
            t += std::format("{}\t{}\t{}\t{}\n", m, ee::class_name(info.first), info.second,
                             mnemonic_functions[m].size());
        write_text(knowledge / "instruction_mnemonics.tsv", t);
    }

    // syscall_sites.tsv
    std::set<s32> syscall_numbers;
    {
        std::string t = "pc\tnumber\tname\tfunction\n";
        for (const ee::SyscallSite& s : a.syscalls()) {
            if (s.known_number) syscall_numbers.insert(s.number);
            t += std::format("{}\t{}\t{}\t{}\n", hex32(s.pc), s.known_number ? std::to_string(s.number) : "?",
                             s.known_number ? ps2::syscall_name(s.number) : "", fn_label(s.pc));
        }
        write_text(knowledge / "syscall_sites.tsv", t);
    }

    // hardware_sites.tsv: loads, stores and addresses the code builds that are EE hardware.
    std::map<std::string, u64> hardware_units;
    std::set<u32> hardware_functions;
    u64 hardware_sites = 0;
    {
        std::string t = "pc\tkind\tsize\taddress\tunit\tregister\tfunction\n";
        for (const ee::ConstantRef& c : a.constants()) {
            const auto reg = ps2::hardware_register(c.value);
            if (!reg) continue;
            const std::string_view kind = c.kind == ee::RefKind::Load    ? "load"
                                          : c.kind == ee::RefKind::Store ? "store"
                                                                         : "address";
            t += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\n", hex32(c.pc), kind, c.size ? std::to_string(c.size) : "",
                             hex32(c.value), reg->unit, reg->name, fn_label(c.pc));
            ++hardware_units[reg->unit];
            ++hardware_sites;
            if (const Function* f = a.function_containing(c.pc)) hardware_functions.insert(f->start);
        }
        write_text(knowledge / "hardware_sites.tsv", t);
    }

    // indirect_jumps.tsv and undecodable_words.tsv
    u64 table_entries = 0;
    {
        std::string t = "pc\tstatus\ttable\tentries\tbounded\tdetail\tfunction\n";
        for (const ee::JumpTable& j : a.jump_tables()) {
            table_entries += j.targets.size();
            t += std::format("{}\tresolved\t{}\t{}\t{}\t\t{}\n", hex32(j.jr_pc), hex32(j.table), j.targets.size(),
                             j.bounded ? "yes" : "no", fn_label(j.jr_pc));
        }
        for (const ee::PointerJump& p : a.pointer_jumps())
            t += std::format(
                "{}\ttail_call_through_pointer\t\t\t\t{}\t{}\n", hex32(p.pc),
                p.variable ? "the pointer variable at " + hex32(p.variable) : "the structure member " + p.member,
                fn_label(p.pc));
        for (const ee::UnresolvedJump& u : a.unresolved_jumps())
            t += std::format("{}\tunresolved\t\t\t\t{}\t{}\n", hex32(u.pc), u.reason, fn_label(u.pc));
        write_text(knowledge / "indirect_jumps.tsv", t);
    }
    {
        std::string t = "pc\tword\tfunction\n";
        for (const ee::Undecodable& u : a.undecodable())
            t += std::format("{}\t0x{:08x}\t{}\n", hex32(u.pc), u.word, fn_label(u.pc));
        write_text(knowledge / "undecodable_words.tsv", t);
    }

    // VU microcode.
    const std::vector<VuUpload> vu_uploads = find_vu_uploads(a);
    std::map<std::string, u64> vu_upper, vu_lower;
    u64 vu_instructions = 0, vu_distinct_instructions = 0, vu_e = 0, vu_xgkick = 0, vu_invalid = 0;
    {
        std::string t = "header\tchunks\tdma_tags\tinstructions\tload_address\tload_end\tsha256\tduplicate_of\tupper_"
                        "nops\te_bits\txgkicks\tloi\tinvalid\n";
        for (const VuUpload& u : vu_uploads) {
            t += std::format("{}\t{}\t{}\t{}\t0x{:x}\t0x{:x}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", hex32(u.header), u.chunks,
                             u.dma_ids, u.instructions, u.load_start * 8, u.load_end * 8, u.sha256,
                             u.duplicate_of ? hex32(*u.duplicate_of) : "", u.nops, u.e_bits, u.xgkicks, u.loi,
                             u.invalid);
            vu_instructions += u.instructions;
            vu_e += u.e_bits;
            vu_xgkick += u.xgkicks;
            vu_invalid += u.invalid;
            if (u.duplicate_of) continue;
            vu_distinct_instructions += u.instructions;
            for (size_t c = 0; c < u.code.size(); ++c)
                for (u32 i = 0; i < u.counts[c]; ++i) {
                    const u32 p = u.code[c] + i * 8;
                    const vu::Pair pr = vu::decode(img.word(p), img.word(p + 4));
                    ++vu_upper[vu::upper_mnemonic(pr)];
                    ++vu_lower[std::string(vu::lower_mnemonic(pr.lower))];
                }
        }
        write_text(knowledge / "vu_code.tsv", t);
        std::string m = "slot\tmnemonic\tcount\n";
        const auto emit = [&](std::string_view slot, const std::map<std::string, u64>& counts) {
            std::vector<std::pair<std::string, u64>> rows(counts.begin(), counts.end());
            std::ranges::sort(rows, [](const auto& x, const auto& y) {
                return x.second != y.second ? x.second > y.second : x.first < y.first;
            });
            for (const auto& [name, n] : rows) m += std::format("{}\t{}\t{}\n", slot, name, n);
        };
        emit("upper", vu_upper);
        emit("lower", vu_lower);
        write_text(knowledge / "vu_instructions.tsv", m);
    }

    // Library stamps and the strings step 1 asks about.
    const auto strings = all_strings(img, 5);
    std::map<u32, std::vector<u32>> referenced_by;  // string address -> functions
    for (const StringRef& r : string_refs(a))
        if (const Function* f = a.function_containing(r.pc)) referenced_by[r.address].push_back(f->start);
    for (auto& [s, fns] : referenced_by) {
        std::ranges::sort(fns);
        fns.erase(std::unique(fns.begin(), fns.end()), fns.end());
    }
    const auto refs_text = [&](u32 address) {
        std::string t;
        if (auto it = referenced_by.find(address); it != referenced_by.end())
            for (const u32 fn : it->second) {
                const Function& f = a.functions().at(fn);
                const std::string n = name_of(fn);
                t += std::format("{}{}{}{}", t.empty() ? "" : ", ", hex32(fn), n.empty() ? "" : " " + n,
                                 f.from_entry ? "" : " [no direct path from entry]");
            }
        return t;
    };
    std::vector<std::pair<u32, std::string_view>> stamps;
    {
        std::string t = "address\tstamp\treferenced_by\n";
        // Sony's stamps: "PsII", an 8-character library name and the 4-digit SDK version, not always
        // NUL-terminated.
        const auto image = img.image();
        for (size_t i = 0; i + 16 <= image.size(); ++i) {
            if (std::memcmp(image.data() + i, "PsII", 4) != 0) continue;
            const std::string_view text(reinterpret_cast<const char*>(image.data() + i), 16);
            if (!std::ranges::all_of(text, [](char c) { return c >= 0x20 && c < 0x7f; })) continue;
            const u32 at = img.base() + static_cast<u32>(i);
            stamps.emplace_back(at, text);
            t += std::format("{}\t{}\t{}\n", hex32(at), tsv_text(text), refs_text(at));
        }
        for (const auto& [addr, s] : strings) {
            const size_t psii = s.find("PsII");
            if (psii != std::string_view::npos) continue;  // above
            const bool cri = (s.find(" Ver.") != std::string_view::npos || s.find("Ver ") != std::string_view::npos) &&
                             (s.find("Build") != std::string_view::npos || s.find("ROFS") != std::string_view::npos);
            if (psii == std::string_view::npos && !cri) continue;
            const u32 at = addr + static_cast<u32>(psii == std::string_view::npos ? 0 : psii);
            const std::string_view text = psii == std::string_view::npos ? s : s.substr(psii);
            stamps.emplace_back(at, text);
            t += std::format("{}\t{}\t{}\n", hex32(at), tsv_text(text), refs_text(at));
        }
        write_text(knowledge / "library_stamps.tsv", t);
    }
    struct Interest {
        std::string_view category, needle;
    };
    static constexpr Interest interests[] = {
        {"save_name", "BASLUS-"},       {"iop_path", "LIB31"},          {"iop_path", "IRX_NEW"},
        {"iop_path", "FTP_IRX"},        {"iop_module", ".IRX"},          {"iop_module", ".IMG"},
        {"host_path", "host0:"},        {"host_path", "host:"},          {"disc_path", "cdrom0:"},
        {"archive", ".cvm"},            {"archive", ".CVM"},             {"renderware", ".csl"},
        {"renderware", "PS2All"},       {"display", "sceGs"},            {"display", "DispEnv"},
    };
    {
        std::string t = "category\taddress\ttext\treferenced_by\n";
        for (const auto& [addr, s] : strings)
            for (const Interest& i : interests)
                if (s.find(i.needle) != std::string_view::npos) {
                    t += std::format("{}\t{}\t{}\t{}\n", i.category, hex32(addr), tsv_text(s), refs_text(addr));
                    break;
                }
        write_text(knowledge / "strings_of_interest.tsv", t);
    }

    // Constant arguments at calls to the display set-up: SetGsCrt and the functions that call it.
    std::set<u32> display_callees;
    for (const auto& [fn, n] : named)
        if (n.name == "SetGsCrt" || n.name.starts_with("sceGsSetDef") || n.name.starts_with("sceGsResetGraph") ||
            n.name.starts_with("sceGsDef"))
            display_callees.insert(fn);
    // The functions that call or tail-call SetGsCrt (libgraph's sceGsResetGraph).
    for (const auto& [va, f] : a.functions())
        for (u32 pc = f.start; pc < f.end; pc += 4) {
            if (!a.is_code(pc)) continue;
            const ee::Insn in = ee::decode(img.word(pc));
            if (in.op != ee::Op::JAL && in.op != ee::Op::J) continue;
            if (auto it = named.find(ee::jump_target(in, pc)); it != named.end() && it->second.name == "SetGsCrt")
                display_callees.insert(va);
        }
    {
        std::string t = "callee\tcallee_name\tcall_pc\tcaller\ta0\ta1\ta2\ta3\ta4\ta5\ta6\ta7\n";
        for (const auto& [va, f] : a.functions())
            for (u32 pc = f.start; pc < f.end; pc += 4) {
                if (!a.is_code(pc)) continue;
                const ee::Insn in = ee::decode(img.word(pc));
                if (in.op != ee::Op::JAL && in.op != ee::Op::J) continue;  // calls and tail calls
                const u32 target = ee::jump_target(in, pc);
                if (!display_callees.contains(target)) continue;
                const auto args = call_arguments(a, pc);
                t += std::format("{}\t{}\t{}\t{}", hex32(target), name_of(target), hex32(pc), fn_label(pc));
                for (const auto& arg : args) t += arg ? std::format("\t0x{:x}", *arg) : std::string("\t?");
                t += '\n';
            }
        write_text(knowledge / "call_arguments.tsv", t);
    }

    // Summary.
    std::map<ee::Seed, u64> seeds;
    u64 from_entry = 0;
    for (const auto& [va, f] : a.functions()) {
        ++seeds[f.seed];
        from_entry += f.from_entry;
    }
    std::map<std::string, u64> libraries;
    for (const auto& [fn, n] : named) ++libraries[n.library.empty() ? std::string("game or unattributed") : n.library];

    out.key("executable").begin_object();
    out.field("image_start", hex32(img.base())).field("image_end", hex32(img.end()));
    out.field("code_start", hex32(a.code_start())).field("code_end", hex32(a.code_end()));
    out.field("code_words", a.code_words());
    out.field("functions", a.functions().size()).field("functions_reached_from_entry", from_entry);
    out.key("functions_by_seed").begin_object();
    for (const auto& [s, n] : seeds) out.field(ee::seed_name(s), n);
    out.end_object();
    out.field("named_functions", named.size());
    out.key("named_by_library").begin_object();
    for (const auto& [lib, n] : libraries) out.field(lib, n);
    out.end_object();
    out.key("instruction_classes").begin_object();
    for (const auto& [c, n] : classes) out.field(ee::class_name(c), n);
    out.end_object();
    out.field("distinct_mnemonics", mnemonics.size());
    out.field("jump_tables", a.jump_tables().size()).field("jump_table_entries", table_entries);
    out.field("pointer_jumps", a.pointer_jumps().size());
    out.field("unresolved_indirect_jumps", a.unresolved_jumps().size());
    out.field("indirect_call_sites", a.indirect_calls().size());
    out.field("undecodable_reached_words", a.undecodable().size());
    out.field("branch_targets_outside_image", a.bad_targets().size());
    out.field("data_words_holding_function_starts", a.data_pointers().size());
    out.field("syscall_sites", a.syscalls().size()).field("syscall_numbers", syscall_numbers.size());
    out.field("hardware_sites", hardware_sites).field("hardware_functions", hardware_functions.size());
    out.key("hardware_sites_by_unit").begin_object();
    for (const auto& [u, n] : hardware_units) out.field(u, n);
    out.end_object();
    out.key("vcallms_sites").begin_array();
    for (const auto& [pc, target] : vcallms)
        out.value(std::format("{} -> {} in {}", hex32(pc),
                              target == ~0u ? std::string("CMSAR0") : std::format("0x{:x}", target), fn_label(pc)));
    out.end_array();
    out.end_object();

    out.key("vu_microcode").begin_object();
    out.field("uploads", vu_uploads.size());
    out.field("distinct_uploads", std::ranges::count_if(vu_uploads, [](const VuUpload& u) { return !u.duplicate_of; }));
    out.field("instructions", vu_instructions).field("distinct_instructions", vu_distinct_instructions);
    out.field("e_bits", vu_e).field("xgkicks", vu_xgkick).field("undecodable_pairs", vu_invalid);
    if (!vu_uploads.empty())
        out.field("first_header", hex32(vu_uploads.front().header))
            .field("last_header", hex32(vu_uploads.back().header));
    out.end_object();

    out.key("library_stamps").begin_array();
    for (const auto& [addr, s] : stamps) out.value(std::format("{} {}", hex32(addr), s));
    out.end_array();
}

}  // namespace p3fes
