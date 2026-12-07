#include "system/input_script.h"

#include <algorithm>
#include <charconv>
#include <sstream>

namespace p3fes::system {

namespace {

u16 button_by_name(std::string_view name) {
    struct Entry {
        const char* name;
        u16 bit;
    };
    static constexpr Entry kButtons[] = {
        {"up", pad_button::Up},         {"down", pad_button::Down},
        {"left", pad_button::Left},     {"right", pad_button::Right},
        {"cross", pad_button::Cross},   {"circle", pad_button::Circle},
        {"square", pad_button::Square}, {"triangle", pad_button::Triangle},
        {"l1", pad_button::L1},         {"l2", pad_button::L2},
        {"l3", pad_button::L3},         {"r1", pad_button::R1},
        {"r2", pad_button::R2},         {"r3", pad_button::R3},
        {"start", pad_button::Start},   {"select", pad_button::Select},
    };
    const std::string n = lower(name);
    for (const Entry& e : kButtons)
        if (n == e.name) return e.bit;
    return 0;
}

bool parse_number(std::string_view text, u64& out) {
    const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc() && p == text.data() + text.size();
}

} // namespace

InputScript InputScript::parse(std::string_view text, std::string& error) {
    InputScript script;
    std::istringstream in{std::string(text)};
    std::string line;
    u32 number = 0;
    const auto bad = [&](const std::string& why) {
        error = std::format("input script line {}: {}", number, why);
        script.events_.clear();
        return script;
    };
    while (std::getline(in, line)) {
        ++number;
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        std::vector<std::string> words;
        {
            std::istringstream ls(line);
            std::string w;
            while (ls >> w) words.push_back(lower(w));
        }
        if (words.empty()) continue;
        Event e;
        if (!parse_number(words[0], e.frame) || e.frame == 0)
            return bad("a command starts with its frame number (1 or more)");
        if (words.size() < 2) return bad("a frame number needs a command");
        const std::string& cmd = words[1];
        if (cmd == "press" || cmd == "hold" || cmd == "release") {
            e.op = cmd == "press" ? Op::Press : cmd == "hold" ? Op::Hold : Op::Release;
            e.duration = 3;
            size_t i = 2;
            for (; i < words.size() && words[i] != "for"; ++i) {
                if (words[i] == "all" && e.op == Op::Release) {
                    e.mask = 0xFFFF;
                    continue;
                }
                const u16 bit = button_by_name(words[i]);
                if (!bit) return bad("unknown button '" + words[i] + "'");
                e.mask |= bit;
            }
            if (!e.mask) return bad(cmd + " needs a button");
            if (i < words.size()) { // for N [frames]
                if (e.op != Op::Press) return bad("only press takes a duration");
                if (i + 1 >= words.size() || !parse_number(words[i + 1], e.duration) || e.duration == 0)
                    return bad("for wants a number of frames");
                if (i + 2 < words.size() && words[i + 2] != "frames" && words[i + 2] != "frame")
                    return bad("unexpected '" + words[i + 2] + "'");
            }
            script.events_.push_back(e);
        } else if (cmd == "stick") {
            e.op = Op::Axis;
            const auto value = [&](size_t at, u8& out) {
                u64 v = 0;
                if (at >= words.size() || !parse_number(words[at], v) || v > 255) return false;
                out = static_cast<u8>(v);
                return true;
            };
            if (words.size() >= 3 && (words[2] == "left" || words[2] == "right")) {
                Event x = e, y = e;
                const bool left = words[2] == "left";
                x.axis = left ? 2 : 0, y.axis = left ? 3 : 1;
                if (!value(3, x.value) || !value(4, y.value)) return bad("stick left|right wants x and y (0-255)");
                script.events_.push_back(x);
                script.events_.push_back(y);
            } else {
                static const char* const kAxes[4] = {"rx", "ry", "lx", "ly"};
                bool found = false;
                for (u8 a = 0; words.size() >= 3 && a < 4; ++a)
                    if (words[2] == kAxes[a]) e.axis = a, found = true;
                if (!found || !value(3, e.value)) return bad("stick wants lx, ly, rx or ry and a value (0-255)");
                script.events_.push_back(e);
            }
        } else {
            return bad("unknown command '" + cmd + "' (press, hold, release, stick)");
        }
    }
    return script;
}

u16 InputScript::buttons(u64 frame) const {
    u16 down = 0;
    u16 held = 0;
    // Holds and releases in file order, by frame (a stable order is enough: scripts are short).
    std::vector<const Event*> ordered;
    for (const Event& e : events_)
        if ((e.op == Op::Hold || e.op == Op::Release) && e.frame <= frame) ordered.push_back(&e);
    std::ranges::stable_sort(ordered, [](const Event* a, const Event* b) { return a->frame < b->frame; });
    for (const Event* e : ordered) held = e->op == Op::Hold ? u16(held | e->mask) : u16(held & ~e->mask);
    down = held;
    for (const Event& e : events_)
        if (e.op == Op::Press && frame >= e.frame && frame < e.frame + e.duration) down |= e.mask;
    return down;
}

std::array<u8, 4> InputScript::sticks(u64 frame) const {
    std::array<u8, 4> axes = {0x80, 0x80, 0x80, 0x80};
    std::array<u64, 4> at{};
    for (const Event& e : events_)
        if (e.op == Op::Axis && e.frame <= frame && e.frame >= at[e.axis]) axes[e.axis] = e.value, at[e.axis] = e.frame;
    return axes;
}

u64 InputScript::last_frame() const {
    u64 last = 0;
    for (const Event& e : events_) last = std::max(last, e.frame + (e.op == Op::Press ? e.duration : 0));
    return last;
}

} // namespace p3fes::system
