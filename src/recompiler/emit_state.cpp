#include "recompiler/emit_state.h"

#include <cctype>
#include <format>

#include "common/bytes.h"

namespace p3fes::ee {

namespace {

bool is_gpr_like(unsigned res) { return res < kResFpr; }  // a general register, HI or LO

// The context's own spelling of a register, used when nothing is promoted.
std::string context_lane(unsigned res, unsigned lane) {
    if (res == kResHi) return lane ? "c.hi.hi" : "c.hi.lo";
    if (res == kResLo) return lane ? "c.lo.hi" : "c.lo.lo";
    return lane ? std::format("c.gpr[{}].hi", res) : std::format("c.gpr[{}].lo", res);
}

std::string context_whole(unsigned res) {
    if (res == kResHi) return "c.hi";
    if (res == kResLo) return "c.lo";
    return std::format("c.gpr[{}]", res);
}

std::string context_scalar(unsigned res) {
    if (res >= kResFpr && res < kResFpr + 32) return std::format("c.fpr[{}]", res - kResFpr);
    switch (res) {
        case kResFpuAcc: return "c.fpu_acc";
        case kResFcr: return "c.fcr31";
        case kResVuQ: return "c.vu_q";
        case kResVuI: return "c.vu_i";
        default: break;
    }
    fail("internal error: resource {} is not a 32-bit register", res);
}

std::string context_vector(unsigned res) {
    if (res == kResVuAcc) return "c.vu_acc";
    return std::format("c.vf[{}]", res - kResVf);
}

}  // namespace

std::string Spell::token(char kind, unsigned res) const { return std::format("\x01{}{}\x02", kind, res); }

std::string Spell::lane(unsigned res, unsigned lane_index) {
    if (res == 0) return "0ull";
    fx.reads.set(res);
    if (lane_index) fx.wide.set(res);
    return ctx_.promoted ? token(lane_index ? '1' : '0', res) : context_lane(res, lane_index);
}

std::string Spell::put_lane(unsigned res, unsigned lane_index, const std::string& value, bool effects) {
    if (res == 0) return effects ? std::format("(void)({});", value) : std::string();
    fx.writes.set(res);
    if (lane_index) fx.wide.set(res);
    const std::string target = ctx_.promoted ? token(lane_index ? '1' : '0', res) : context_lane(res, lane_index);
    return std::format("{} = {};", target, value);
}

std::string Spell::whole(unsigned res) {
    if (res == 0) return "V128{}";
    fx.reads.set(res);
    fx.wide.set(res);
    return ctx_.promoted ? token('w', res) : std::format("read128({})", context_whole(res));
}

std::string Spell::put_whole(unsigned res, const std::string& value) {
    if (res == 0) return {};
    fx.writes.set(res);
    fx.wide.set(res);
    if (!ctx_.promoted) return std::format("write128({}, {});", context_whole(res), value);
    if (ctx_.split.test(res))
        return std::format("{{ const V128 w = {}; {} = w[0]; {} = w[1]; }}", value, token('0', res), token('1', res));
    return std::format("{} = {};", token('w', res), value);
}

std::string Spell::scalar(unsigned res) {
    fx.reads.set(res);
    return ctx_.promoted ? token('0', res) : context_scalar(res);
}

std::string Spell::put_scalar(unsigned res, const std::string& value) {
    fx.writes.set(res);
    return std::format("{} = {};", ctx_.promoted ? token('0', res) : context_scalar(res), value);
}

std::string Spell::vector(unsigned res) {
    fx.reads.set(res);  // VF0 is the constant (0, 0, 0, 1): declared when read, never written
    return ctx_.promoted ? token('0', res) : context_vector(res);
}

std::string Spell::vector_out(unsigned res) {
    if (res == kResVf) return "nullptr";
    fx.reads.set(res);   // the lanes outside the write mask keep their value
    fx.writes.set(res);
    return ctx_.promoted ? token('0', res) : context_vector(res);
}

std::string local_name(unsigned res) {
    if (res < 32) return std::format("r{}", res);
    if (res == kResHi) return "rHI";
    if (res == kResLo) return "rLO";
    if (res >= kResFpr && res < kResFpr + 32) return std::format("f{}", res - kResFpr);
    if (res == kResFpuAcc) return "fAcc";
    if (res == kResFcr) return "fCr";
    if (res >= kResVf && res < kResVf + 32) return std::format("v{}", res - kResVf);
    if (res == kResVuAcc) return "vAcc";
    if (res == kResVuQ) return "vQ";
    return "vI";
}

namespace {

bool is_vector(unsigned res) { return (res >= kResVf && res < kResVf + 32) || res == kResVuAcc; }

}  // namespace

std::string declare_local(unsigned res, const Layout& layout) {
    const std::string name = local_name(res);
    if (is_gpr_like(res)) {
        if (layout.is_pair(res))
            return std::format("P3FES_REG u64 {0} = {1}; P3FES_REG u64 {0}h = {2};", name, context_lane(res, 0),
                               context_lane(res, 1));
        return layout.is_vector(res) ? std::format("P3FES_REG V128 {} = read128({});", name, context_whole(res))
                                     : std::format("P3FES_REG u64 {} = {};", name, context_lane(res, 0));
    }
    if (is_vector(res)) {
        if (res == kResVf)
            return std::format("P3FES_REG alignas(16) const u32 {}[4] = {{0, 0, 0, 0x3F800000u}};", name);
        return std::format("P3FES_REG alignas(16) u32 {}[4]; copy_vector({}, {});", name, name, context_vector(res));
    }
    return std::format("P3FES_REG u32 {} = {};", name, context_scalar(res));
}

std::string reload_local(unsigned res, const Layout& layout) {
    const std::string name = local_name(res);
    if (is_gpr_like(res)) {
        if (layout.is_pair(res))
            return std::format("{0} = {1}; {0}h = {2};", name, context_lane(res, 0), context_lane(res, 1));
        return layout.is_vector(res) ? std::format("{} = read128({});", name, context_whole(res))
                                     : std::format("{} = {};", name, context_lane(res, 0));
    }
    if (is_vector(res))
        return res == kResVf ? std::string() : std::format("copy_vector({}, {});", name, context_vector(res));
    return std::format("{} = {};", name, context_scalar(res));
}

std::string writeback_local(unsigned res, const Layout& layout) {
    const std::string name = local_name(res);
    if (is_gpr_like(res)) {
        if (layout.is_pair(res))
            return std::format("{} = {}; {} = {}h;", context_lane(res, 0), name, context_lane(res, 1), name);
        return layout.is_vector(res) ? std::format("write128({}, {});", context_whole(res), name)
                                     : std::format("{} = {};", context_lane(res, 0), name);
    }
    if (is_vector(res)) return std::format("copy_vector({}, {});", context_vector(res), name);
    return std::format("{} = {};", context_scalar(res), name);
}

std::string resolve_tokens(std::string_view text, const Layout& layout, std::string_view writeback,
                           std::string_view reload) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    while (at < text.size()) {
        const size_t mark = text.find('\x01', at);
        if (mark == std::string_view::npos) {
            out.append(text.substr(at));
            break;
        }
        out.append(text.substr(at, mark - at));
        const size_t end = text.find('\x02', mark);
        if (end == std::string_view::npos) fail("internal error: an unterminated register token");
        const char kind = text[mark + 1];
        if (kind == '<') {
            out.append(writeback);
        } else if (kind == '>') {
            out.append(reload);
        } else {
            const unsigned res = static_cast<unsigned>(std::stoul(std::string(text.substr(mark + 2, end - mark - 2))));
            const std::string name = local_name(res);
            const bool pair = layout.is_pair(res), vector = layout.is_vector(res) && is_gpr_like(res);
            if (kind == 'w') out += pair ? std::format("V128{{{0}, {0}h}}", name) : name;
            else if (kind == '1') out += pair ? name + "h" : name + "[1]";
            else out += vector ? name + "[0]" : name;
        }
        at = end + 1;
    }
    return out;
}

void count_register_uses(std::string_view text, std::array<u32, kResCount>& halves,
                         std::array<u32, kResCount>& wholes) {
    for (size_t at = text.find('\x01'); at != std::string_view::npos; at = text.find('\x01', at + 1)) {
        const char kind = text[at + 1];
        if (kind == '<' || kind == '>') continue;
        const size_t end = text.find('\x02', at);
        const unsigned res = static_cast<unsigned>(std::stoul(std::string(text.substr(at + 2, end - at - 2))));
        if (!is_gpr_like(res)) continue;
        ++(kind == 'w' ? wholes : halves)[res];
    }
}

void count_context_accesses(std::string_view text, u64& loads, u64& stores) {
    static constexpr std::string_view kFields[] = {"gpr", "hi", "lo", "fpr", "fpu_acc", "fcr31", "vf", "vu_",
                                                   "vi", "sa", "cop0", "pending_event", "budget"};
    const auto identifier = [](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '.';
    };
    for (size_t at = text.find("c."); at != std::string_view::npos; at = text.find("c.", at + 2)) {
        if (at > 0 && identifier(text[at - 1])) continue;
        const std::string_view rest = text.substr(at + 2);
        size_t length = 0;
        for (const std::string_view field : kFields)
            if (rest.starts_with(field)) {
                length = field.size();
                break;
            }
        if (length == 0) continue;
        size_t end = at + 2 + length;
        while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_')) ++end;
        while (end < text.size() && text[end] == '[') {
            end = text.find(']', end);
            if (end == std::string_view::npos) break;
            ++end;
        }
        if (end == std::string_view::npos) break;
        if (text.substr(end).starts_with(".lo") || text.substr(end).starts_with(".hi")) end += 3;
        size_t next = end;
        while (next < text.size() && text[next] == ' ') ++next;
        const bool assigned = next + 1 < text.size() && text[next] == '=' && text[next + 1] != '=';
        const std::string_view before = text.substr(at >= 12 ? at - 12 : 0, at >= 12 ? 12 : at);
        const bool destination = before.ends_with("write128(") || before.ends_with("copy_vector(");
        ++(assigned || destination ? stores : loads);
    }
}

}  // namespace p3fes::ee
