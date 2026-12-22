#include "diagnostics/perf_command.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <numeric>
#include <print>
#include <set>

#include <windows.h>

#include "common/file.h"
#include "common/json_read.h"
#include "diagnostics/perf_capture.h"
#include "diagnostics/perf_zones.h"
#include "diagnostics/run.h"

namespace p3fes {

namespace {

using perf::json_metric;
using perf::json_path;

JsonValue load_json(const fs::path& file) {
    if (!fs::exists(file)) fail("{} does not exist", display(file));
    const std::vector<u8> bytes = read_file(file);
    JsonValue value;
    std::string error;
    if (!json_parse({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, value, error))
        fail("{} is not valid JSON: {}", display(file), error);
    return value;
}

// Writes a parsed value back out; the arrays named in `limited` keep their first `top` members.
void write_value(JsonWriter& j, const JsonValue& v, size_t top = SIZE_MAX, std::string_view key = {}) {
    static constexpr std::string_view limited[] = {"guest", "native", "modules", "guest_inclusive"};
    switch (v.kind) {
    case JsonValue::Kind::Null: j.null(); break;
    case JsonValue::Kind::Bool: j.value(v.boolean); break;
    case JsonValue::Kind::Number: j.value(v.number); break;
    case JsonValue::Kind::String: j.value(v.string); break;
    case JsonValue::Kind::Array: {
        const bool cut = std::ranges::find(limited, key) != std::end(limited);
        j.begin_array();
        for (size_t i = 0; i < v.array.size() && (!cut || i < top); ++i) write_value(j, v.array[i], top);
        j.end_array();
        break;
    }
    case JsonValue::Kind::Object:
        j.begin_object();
        for (const auto& [k, member] : v.object) {
            j.key(k);
            write_value(j, member, top, k);
        }
        j.end_object();
        break;
    }
}

double median_of(std::vector<double> v) {
    if (v.empty()) return 0;
    std::ranges::sort(v);
    return v.size() % 2 ? v[v.size() / 2] : 0.5 * (v[v.size() / 2 - 1] + v[v.size() / 2]);
}

double change_percent(double current, double baseline) {
    return baseline != 0 ? 100.0 * (current - baseline) / baseline : (current == 0 ? 0 : 100.0);
}

// A metric of two captures, side by side.
void write_delta(JsonWriter& j, std::string_view name, double current, double baseline) {
    j.begin_object().field("metric", name);
    j.field("current", perf::round4(current)).field("baseline", perf::round4(baseline));
    j.field("delta", perf::round4(current - baseline)).field("change_percent", perf::round4(change_percent(current, baseline)));
    j.end_object();
}

void write_metric_deltas(JsonWriter& j, std::string_view key, const JsonValue& current, const JsonValue& baseline,
                         std::span<const std::string_view> paths) {
    j.key(key).begin_array();
    for (const std::string_view path : paths) {
        const JsonValue* a = json_path(current, path);
        const JsonValue* b = json_path(baseline, path);
        if (!a || !b || !a->is_number() || !b->is_number()) continue;
        write_delta(j, path, a->number, b->number);
    }
    j.end_array();
}

constexpr std::string_view kTimePaths[] = {
    "wall_ms.median", "wall_ms.p99",    "wall_ms.mean",   "wall_ms.max",    "ee_ms.median",  "ee_ms.p99",
    "ee_ms.mean",     "render_ms.median", "render_ms.p99", "render_ms.mean", "gpu_ms.median", "gpu_ms.p99",
    "gpu_ms.mean",    "presents_per_second"};
constexpr std::string_view kCountPaths[] = {"counts.draws.median",          "counts.state_changes.median",
                                            "counts.texture_uploads.median", "counts.vertices.median",
                                            "counts.commands.median",        "counts.mesh_draws.median"};
constexpr std::string_view kRunPaths[] = {"window.warmup_host_seconds", "window.host_seconds", "memory.peak_private_bytes",
                                          "memory.vram_bytes", "memory.peak_working_set_bytes"};

} // namespace

std::vector<std::string> fingerprint_differences(const JsonValue* a, const JsonValue* b) {
    std::vector<std::string> out;
    const bool has_a = a && a->is_object(), has_b = b && b->is_object();
    if (!has_a || !has_b) {
        out.emplace_back(has_a   ? "the other capture has no fingerprint"
                         : has_b ? "this capture has no fingerprint"
                                 : "neither capture has a fingerprint");
        return out;
    }
    std::map<u64, std::string> images_a, images_b;
    const auto collect = [](const JsonValue& f, std::map<u64, std::string>& into) {
        if (const JsonValue* images = f.find("images"); images && images->is_array())
            for (const JsonValue& i : images->array)
                into[static_cast<u64>(i.number_or("present", 0))] = i.string_or("sha256");
    };
    collect(*a, images_a);
    collect(*b, images_b);
    for (const auto& [present, hash] : images_a) {
        const auto it = images_b.find(present);
        if (it == images_b.end()) out.push_back(std::format("image at present {} is not in the other fingerprint", present));
        else if (hash == "unavailable") out.push_back(std::format("image at present {} could not be read back", present));
        else if (it->second != hash) out.push_back(std::format("image at present {} differs ({} against {})", present, hash.substr(0, 12), it->second.substr(0, 12)));
    }
    for (const auto& [present, hash] : images_b)
        if (!images_a.contains(present)) out.push_back(std::format("image at present {} is missing", present));
    const std::string audio_a = a->find("audio") ? a->find("audio")->string_or("sha256") : "";
    const std::string audio_b = b->find("audio") ? b->find("audio")->string_or("sha256") : "";
    if (audio_a.empty() || audio_b.empty()) out.emplace_back("the audio of one of them has no hash");
    else if (audio_a != audio_b)
        out.push_back(std::format("audio differs ({} against {})", audio_a.substr(0, 12), audio_b.substr(0, 12)));
    return out;
}

namespace {

const JsonValue* thread_profile(const JsonValue& capture, std::string_view thread) {
    const JsonValue* threads = json_path(capture, "profile.threads");
    if (!threads || !threads->is_array()) return nullptr;
    for (const JsonValue& t : threads->array)
        if (t.string_or("thread") == thread) return &t;
    return nullptr;
}

std::string row_key(const JsonValue& row, bool guest) {
    return guest ? row.string_or("address") : row.string_or("name");
}

// The functions of one list (guest or native) in the current capture, with the baseline's share of the thread.
void write_function_deltas(JsonWriter& j, std::string_view key, const JsonValue* current, const JsonValue* baseline,
                           std::string_view list, bool guest, size_t top) {
    j.key(key).begin_array();
    const JsonValue* a = current ? current->find(list) : nullptr;
    const JsonValue* b = baseline ? baseline->find(list) : nullptr;
    if (a && a->is_array()) {
        std::map<std::string, double> base;
        if (b && b->is_array())
            for (const JsonValue& r : b->array) base[row_key(r, guest)] = r.number_or("percent", 0);
        for (size_t i = 0; i < a->array.size() && i < top; ++i) {
            const JsonValue& r = a->array[i];
            const auto it = base.find(row_key(r, guest));
            const double now = r.number_or("percent", 0), before = it == base.end() ? 0 : it->second;
            j.begin_object().field(guest ? "address" : "name", row_key(r, guest));
            if (guest) j.field("name", r.string_or("name"));
            j.field("percent", perf::round4(now)).field("baseline_percent", perf::round4(before));
            j.field("delta_points", perf::round4(now - before)).end_object();
        }
    }
    j.end_array();
}

// perf --baseline: the same metrics of two captures, the zones, the top functions and the fingerprint.
bool compare_captures(JsonWriter& j, const JsonValue& current, const JsonValue& baseline, size_t top) {
    j.begin_object();
    j.field("name", baseline.string_or("name")).field("source", baseline.string_or("source"));
    write_metric_deltas(j, "times", current, baseline, kTimePaths);
    write_metric_deltas(j, "counts", current, baseline, kCountPaths);
    write_metric_deltas(j, "run", current, baseline, kRunPaths);
    j.key("zones").begin_array();
    for (const std::string_view zone : perf::kZoneNames) {
        const std::string base = "zones." + std::string(zone);
        const JsonValue* a = json_path(current, base);
        const JsonValue* b = json_path(baseline, base);
        if (!a || !b) continue;
        j.begin_object().field("zone", zone);
        j.field("median_ms", perf::round4(json_metric(current, base + ".per_present_ms.median", 0)))
            .field("baseline_median_ms", perf::round4(json_metric(baseline, base + ".per_present_ms.median", 0)));
        j.field("total_ms", perf::round4(json_metric(current, base + ".total_ms", 0)))
            .field("baseline_total_ms", perf::round4(json_metric(baseline, base + ".total_ms", 0)));
        j.field("percent", perf::round4(json_metric(current, base + ".percent", 0)))
            .field("baseline_percent", perf::round4(json_metric(baseline, base + ".percent", 0)));
        j.end_object();
    }
    j.end_array();
    if (const JsonValue* ee = thread_profile(current, "ee"))
        if (const JsonValue* base_ee = thread_profile(baseline, "ee")) {
            write_function_deltas(j, "guest_functions", ee, base_ee, "guest", true, top);
            write_function_deltas(j, "native_functions", ee, base_ee, "native", false, top);
            write_function_deltas(j, "guest_inclusive", ee, base_ee, "guest_inclusive", true, top);
        }
    // F10's captures have no fingerprint: two of those are compared by their times alone.
    const JsonValue *ours = current.find("fingerprint"), *theirs = baseline.find("fingerprint");
    const bool compared = ours || theirs;
    const auto differences = compared ? fingerprint_differences(ours, theirs) : std::vector<std::string>{};
    j.key("fingerprint").begin_object().field("compared", compared).key("same");
    if (compared) j.value(differences.empty());
    else j.null();
    j.key("differences").begin_array();
    for (const std::string& d : differences) j.value(d);
    j.end_array().end_object();
    j.end_object();
    return differences.empty();
}

// ---------------------------------------------------------------------------------------------------------
// perf
// ---------------------------------------------------------------------------------------------------------

} // namespace

int perf_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    (void)paths;
    const auto file = options.find("file");
    if (file == options.end()) usage_error("perf wants --file <a capture's JSON> (F10's, or run --perf-capture's data/local/reports/perf_<name>.json)");
    const size_t top = options.contains("top") ? std::stoull(options.at("top")) : 15;
    const JsonValue capture = load_json(utf8_path(file->second));
    if (capture.string_or("schema") != "p3fes-perf") fail("{} is not a performance capture (no schema p3fes-perf)", file->second);
    out.begin_object();
    bool ok = true;
    std::string compared;
    JsonWriter comparison;
    if (const auto base = options.find("baseline"); base != options.end()) {
        const JsonValue baseline = load_json(utf8_path(base->second));
        if (baseline.string_or("schema") != "p3fes-perf") fail("{} is not a performance capture", base->second);
        ok = compare_captures(comparison, capture, baseline, top);
        compared = base->second;
    }
    out.field("ok", ok).field("file", file->second);
    out.key("capture").begin_object();
    for (const auto& [key, member] : capture.object) {
        if (key == "frames_detail") continue;
        out.key(key);
        write_value(out, member, top, key);
    }
    out.end_object();
    if (!compared.empty()) {
        out.field("baseline_file", compared);
        out.key("comparison").json(std::string_view(comparison.text()).substr(0, comparison.text().size() - 1));
    }
    out.end_object();
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------------------------------------------------
// bench
// ---------------------------------------------------------------------------------------------------------

namespace {

struct Scenario {
    std::string name;
    bool quick = false;
    std::string input; // relative to the project folder (local-only scripts under data/local/input)
    std::string card;  // optional: a folder of saves the scratch card starts with (run --card-seed), local-only too
    u64 first = 0, count = 0;
    double seconds = 300;
    std::string description;
};

std::vector<Scenario> load_scenarios(const fs::path& file) {
    if (!fs::exists(file)) fail("{} is missing", display(file));
    const std::vector<u8> bytes = read_file(file);
    std::vector<Scenario> out;
    std::vector<std::string> header;
    size_t at = 0;
    const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        size_t p = 0;
        for (;;) {
            const size_t tab = line.find('\t', p);
            cols.push_back(line.substr(p, tab == std::string::npos ? std::string::npos : tab - p));
            if (tab == std::string::npos) break;
            p = tab + 1;
        }
        if (header.empty()) {
            header = cols;
            continue;
        }
        const auto col = [&](std::string_view name) -> std::string {
            for (size_t i = 0; i < header.size() && i < cols.size(); ++i)
                if (header[i] == name) return cols[i];
            return {};
        };
        Scenario s;
        s.name = col("name");
        s.quick = col("quick") == "yes";
        s.input = col("input");
        s.card = col("card");
        try {
            s.first = std::stoull(col("first"));
            s.count = std::stoull(col("count"));
            if (const std::string sec = col("seconds"); !sec.empty()) s.seconds = std::stod(sec);
        } catch (const std::exception&) {
            fail("{}: scenario '{}' has a bad first, count or seconds", display(file), s.name);
        }
        s.description = col("description");
        if (!s.name.empty()) out.push_back(std::move(s));
    }
    return out;
}

struct ChildResult {
    int exit_code = -1;
    bool timed_out = false;
    double seconds = 0;
    std::string error;
};

std::wstring wide(const std::string& s) { return fs::path(utf8_path(s)).wstring(); }

// Runs this program again with `args`, its output in `log`. The child is a whole process, so each run starts from the
// same state and its memory peaks are its own.
ChildResult run_child(const std::vector<std::string>& args, const fs::path& log, double timeout_seconds) {
    ChildResult result;
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    std::wstring command = L"\"" + std::wstring(exe) + L"\"";
    for (const std::string& a : args) command += L" \"" + wide(a) + L"\"";
    fs::create_directories(log.parent_path());
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log_handle = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE null_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = null_in;
    si.hStdOutput = log_handle;
    si.hStdError = log_handle;
    PROCESS_INFORMATION pi{};
    const auto started = std::chrono::steady_clock::now();
    if (!CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        result.error = std::format("the child process could not start (error {})", GetLastError());
    } else {
        if (WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeout_seconds * 1000)) == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 99);
            WaitForSingleObject(pi.hProcess, 10000);
            result.timed_out = true;
            result.error = "the child process ran past its time limit and was ended";
        }
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        result.exit_code = static_cast<int>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(log_handle);
    CloseHandle(null_in);
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return result;
}

struct RunOutcome {
    bool ok = false;
    std::string error;
    fs::path file;
    JsonValue data;
    double host_seconds = 0;
};

RunOutcome run_scenario_once(const Paths& paths, const Scenario& s, const std::string& perf_name, bool profile, bool warp,
                             const std::string& hz, u32 scale, bool widescreen, render::Filters filters) {
    RunOutcome r;
    r.file = paths.local / "reports" / std::format("perf_{}.json", perf_name);
    std::error_code ec;
    fs::remove(r.file, ec);
    const fs::path input = paths.root / utf8_path(s.input);
    if (!fs::exists(input)) {
        r.error = std::format("the input script {} is missing (the scripts are local-only: data/local/input)", s.input);
        return r;
    }
    std::vector<std::string> args = {"run",  "--headless", "--input", display(input), "--perf-capture",
                                     std::format("{}:{}", s.first, s.count), "--perf-name", perf_name, "--seconds",
                                     std::format("{}", s.seconds)};
    if (profile) {
        args.push_back("--profile");
        args.push_back("--profile-hz");
        args.push_back(hz);
    }
    if (!s.card.empty()) {
        const fs::path card = paths.root / utf8_path(s.card);
        if (!fs::is_directory(card)) {
            r.error = std::format("the card seed {} is missing (saves are local-only)", s.card);
            return r;
        }
        args.push_back("--card-seed");
        args.push_back(display(card));
    }
    if (!paths.iso.empty()) args.insert(args.end(), {"--iso", display(paths.iso)});
    if (warp) args.push_back("--warp");
    if (scale != 1) {
        args.push_back("--scale");
        args.push_back(std::format("{}", scale));
    }
    if (widescreen) args.push_back("--widescreen");
    if (filters.anisotropy > 1) args.insert(args.end(), {"--anisotropy", std::to_string(filters.anisotropy)});
    if (filters.msaa > 1) args.insert(args.end(), {"--msaa", std::to_string(filters.msaa)});
    if (filters.fxaa) args.push_back("--fxaa");
    const ChildResult c = run_child(args, paths.local / "bench" / "logs" / (perf_name + ".log"), s.seconds + 180);
    r.host_seconds = c.seconds;
    if (!c.error.empty()) {
        r.error = c.error;
        return r;
    }
    if (!fs::exists(r.file)) {
        r.error = std::format("the run ended with exit code {} and wrote no capture (data/local/bench/logs/{}.log)", c.exit_code, perf_name);
        return r;
    }
    r.data = load_json(r.file);
    const bool complete = r.data.find("window") && r.data.find("window")->bool_or("complete", false);
    if (c.exit_code != 0 || !complete) {
        r.error = std::format("the run ended with exit code {}{} (data/local/bench/logs/{}.log)", c.exit_code,
                              complete ? "" : " before its window was complete", perf_name);
        return r;
    }
    r.ok = true;
    return r;
}

struct Spread {
    std::vector<double> values;
    double min() const { return *std::ranges::min_element(values); }
    double max() const { return *std::ranges::max_element(values); }
    double median() const { return median_of(values); }
    double percent() const { return median() != 0 ? 100.0 * (max() - min()) / median() : 0; }
};

constexpr std::string_view kStatKeys[] = {"median", "p99", "mean", "max"};
constexpr std::string_view kSeries[] = {"wall_ms", "ee_ms", "render_ms", "gpu_ms"};
constexpr std::string_view kSpreadPaths[] = {"wall_ms.median", "wall_ms.p99", "wall_ms.mean", "ee_ms.median",
                                             "render_ms.median", "gpu_ms.median", "presents_per_second"};

void write_fingerprint(JsonWriter& j, const std::vector<const JsonValue*>& runs, bool& stable) {
    stable = true;
    std::vector<std::string> differences;
    const JsonValue* reference = nullptr;
    for (const JsonValue* run : runs) {
        const JsonValue* f = run->find("fingerprint");
        if (!reference) reference = f;
        for (const std::string& d : fingerprint_differences(reference, f)) differences.push_back(d);
    }
    stable = differences.empty();
    j.key("fingerprint").begin_object();
    j.field("stable", stable).field("runs_compared", runs.size());
    if (reference) {
        j.key("images");
        if (const JsonValue* images = reference->find("images")) write_value(j, *images);
        else j.begin_array().end_array();
        j.key("audio");
        if (const JsonValue* audio = reference->find("audio")) write_value(j, *audio);
        else j.null();
    }
    j.key("differences").begin_array();
    for (const std::string& d : differences) j.value(d);
    j.end_array().end_object();
}

// One scenario's block of the report. Returns whether its runs all completed and agreed.
bool write_scenario(JsonWriter& j, const Paths& paths, const Scenario& s, size_t repeat, bool profile, bool warp,
                    const std::string& hz, u32 scale, bool widescreen, render::Filters filters, JsonValue& first_run_data) {
    std::println(stderr, "bench: scenario {} (presents {}..{}, {} run{}{})", s.name, s.first, s.first + s.count - 1, repeat,
                 repeat == 1 ? "" : "s", profile ? " and a profiled run" : "");
    j.begin_object();
    j.field("name", s.name).field("description", s.description).field("input", s.input);
    j.key("window").begin_object().field("first_present", s.first).field("presents", s.count).end_object();
    std::vector<RunOutcome> runs;
    bool ok = true;
    std::string error;
    for (size_t k = 1; k <= repeat; ++k) {
        runs.push_back(run_scenario_once(paths, s, std::format("bench_{}_{}", s.name, k), false, warp, hz, scale, widescreen, filters));
        std::println(stderr, "bench:   run {} {} ({:.1f} s)", k, runs.back().ok ? "done" : runs.back().error, runs.back().host_seconds);
        if (!runs.back().ok && error.empty()) error = runs.back().error;
        ok &= runs.back().ok;
    }
    RunOutcome profiled;
    if (profile && ok) {
        profiled = run_scenario_once(paths, s, std::format("bench_{}_profile", s.name), true, warp, hz, scale, widescreen, filters);
        std::println(stderr, "bench:   profiled run {} ({:.1f} s)", profiled.ok ? "done" : profiled.error, profiled.host_seconds);
        if (!profiled.ok) {
            ok = false;
            error = profiled.error;
        }
    }
    j.field("ok", ok);
    if (!error.empty()) j.field("error", error);
    std::vector<const JsonValue*> good;
    for (const RunOutcome& r : runs)
        if (r.ok) good.push_back(&r.data);
    if (good.empty()) {
        j.end_object();
        return false;
    }
    first_run_data = *good.front();

    // The result: the median over the repeats of each statistic.
    j.key("result").begin_object();
    for (const std::string_view series : kSeries) {
        j.key(series).begin_object();
        for (const std::string_view stat : kStatKeys) {
            std::vector<double> v;
            for (const JsonValue* r : good) v.push_back(json_metric(*r, std::format("{}.{}", series, stat), -1));
            j.field(stat, perf::round4(median_of(v)));
        }
        j.end_object();
    }
    const auto field_of = [&](std::string_view key, std::string_view path, bool take_max = false) {
        std::vector<double> v;
        for (const JsonValue* r : good) v.push_back(json_metric(*r, path, 0));
        j.field(key, perf::round4(take_max ? *std::ranges::max_element(v) : median_of(v)));
    };
    field_of("presents_per_second", "presents_per_second");
    field_of("draws_per_present", "counts.draws.median");
    field_of("draws_per_present_mean", "counts.draws.mean");
    field_of("state_changes_per_present", "counts.state_changes.median");
    field_of("texture_uploads_per_present_mean", "counts.texture_uploads.mean");
    field_of("vertices_per_present", "counts.vertices.median");
    field_of("over_budget_presents", "over_budget");
    field_of("peak_private_bytes", "memory.peak_private_bytes", true);
    field_of("vram_bytes", "memory.vram_bytes", true);
    field_of("warmup_host_seconds", "window.warmup_host_seconds");
    field_of("window_host_seconds", "window.host_seconds");
    j.key("zones_percent").begin_object();
    for (const std::string_view zone : perf::kZoneNames) {
        const std::string path = "zones." + std::string(zone) + ".percent";
        if (json_path(*good.front(), path)) field_of(zone, path);
    }
    j.end_object();
    j.key("zones_median_ms").begin_object();
    for (const std::string_view zone : perf::kZoneNames) {
        const std::string path = "zones." + std::string(zone) + ".per_present_ms.median";
        if (json_path(*good.front(), path)) field_of(zone, path);
    }
    j.end_object();
    j.key("verdict");
    if (const JsonValue* v = good.front()->find("verdict")) write_value(j, *v);
    else j.null();
    j.end_object();

    // The spread between the repeats (the size of a change that is noise).
    j.key("spread").begin_object().field("runs", good.size());
    for (const std::string_view path : kSpreadPaths) {
        Spread sp;
        for (const JsonValue* r : good) sp.values.push_back(json_metric(*r, path, 0));
        j.key(path).begin_object();
        j.field("min", perf::round4(sp.min())).field("max", perf::round4(sp.max())).field("median", perf::round4(sp.median()));
        j.field("spread_percent", perf::round4(sp.percent()));
        j.key("runs").begin_array();
        for (const double v : sp.values) j.value(perf::round4(v));
        j.end_array().end_object();
    }
    j.end_object();

    // Fingerprint: every run of the scenario, the profiled one included, must agree.
    std::vector<const JsonValue*> all = good;
    if (profiled.ok) all.push_back(&profiled.data);
    bool stable = true;
    write_fingerprint(j, all, stable);
    ok &= stable;

    if (profiled.ok) {
        j.key("profile").begin_object();
        j.field("file", std::format("data/local/reports/perf_bench_{}_profile.json", s.name));
        j.field("profiled_wall_ms_median", perf::round4(json_metric(profiled.data, "wall_ms.median", -1)));
        j.field("unprofiled_wall_ms_median", perf::round4(json_metric(*good.front(), "wall_ms.median", -1)));
        j.field("hz", json_metric(profiled.data, "profile.hz", 0))
            .field("achieved_hz", perf::round4(json_metric(profiled.data, "profile.achieved_hz", 0)))
            .field("pause_us_mean", perf::round4(json_metric(profiled.data, "profile.pause_us_mean", 0)));
        j.key("verdict");
        if (const JsonValue* v = profiled.data.find("verdict")) write_value(j, *v);
        else j.null();
        j.key("threads");
        if (const JsonValue* t = json_path(profiled.data, "profile.threads")) write_value(j, *t, 15);
        else j.null();
        j.end_object();
    }
    j.key("runs").begin_array();
    for (const RunOutcome& r : runs) {
        j.begin_object().field("file", display(r.file)).field("ok", r.ok).field("host_seconds", perf::round4(r.host_seconds));
        if (r.ok) {
            j.field("wall_ms_median", perf::round4(json_metric(r.data, "wall_ms.median", -1)));
            j.field("presents_per_second", perf::round4(json_metric(r.data, "presents_per_second", -1)));
        }
        j.end_object();
    }
    j.end_array();
    j.end_object();
    return ok;
}

std::string timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    return std::format("{:04}{:02}{:02}_{:02}{:02}{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

// bench --baseline: each scenario's result against the baseline's.
bool compare_bench(JsonWriter& j, const JsonValue& current, const JsonValue& baseline) {
    bool ok = true;
    j.begin_object();
    j.key("scenarios").begin_array();
    const JsonValue* cs = current.find("scenarios");
    const JsonValue* bs = baseline.find("scenarios");
    if (cs && cs->is_array())
        for (const JsonValue& c : cs->array) {
            const std::string name = c.string_or("name");
            const JsonValue* match = nullptr;
            if (bs && bs->is_array())
                for (const JsonValue& b : bs->array)
                    if (b.string_or("name") == name) match = &b;
            j.begin_object().field("name", name);
            if (!match) { // nothing to compare is not a passed comparison
                j.field("baseline", "none").end_object();
                ok = false;
                continue;
            }
            const JsonValue* cr = c.find("result");
            const JsonValue* br = match->find("result");
            j.key("metrics").begin_array();
            if (cr && br) {
                constexpr std::string_view paths[] = {
                    "wall_ms.median", "wall_ms.p99", "wall_ms.mean", "wall_ms.max", "ee_ms.median", "ee_ms.p99",
                    "render_ms.median", "render_ms.p99", "gpu_ms.median", "gpu_ms.p99", "presents_per_second",
                    "draws_per_present", "state_changes_per_present", "texture_uploads_per_present_mean",
                    "vertices_per_present", "peak_private_bytes", "vram_bytes", "warmup_host_seconds"};
                for (const std::string_view path : paths) {
                    const JsonValue* a = json_path(*cr, path);
                    const JsonValue* b = json_path(*br, path);
                    if (a && b && a->is_number() && b->is_number()) write_delta(j, path, a->number, b->number);
                }
            }
            j.end_array();
            const std::vector<std::string> differences = fingerprint_differences(c.find("fingerprint"), match->find("fingerprint"));
            j.key("fingerprint").begin_object().field("same", differences.empty());
            j.key("differences").begin_array();
            for (const std::string& d : differences) j.value(d);
            j.end_array().end_object();
            ok &= differences.empty();
            j.end_object();
        }
    j.end_array();
    j.field("fingerprints_same", ok);
    j.end_object();
    return ok;
}

} // namespace

int bench_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    const std::vector<Scenario> all = load_scenarios(paths.knowledge / "bench_scenarios.tsv");
    std::vector<Scenario> chosen;
    if (const auto it = options.find("scenario"); it != options.end()) {
        for (const Scenario& s : all)
            if (s.name == it->second) chosen.push_back(s);
        if (chosen.empty()) {
            std::string names;
            for (const Scenario& s : all) names += (names.empty() ? "" : ", ") + s.name;
            usage_error("bench has no scenario '{}' (knowledge/bench_scenarios.tsv: {})", it->second, names);
        }
    } else {
        for (const Scenario& s : all)
            if (!options.contains("quick") || s.quick) chosen.push_back(s);
    }
    const size_t repeat = options.contains("repeat") ? std::max<size_t>(1, std::stoull(options.at("repeat"))) : 1;
    const bool profile = !options.contains("no-profile");
    const bool warp = options.contains("warp");
    const std::string hz = options.contains("profile-hz") ? options.at("profile-hz") : "1000";
    (void)parse_profile_hz(hz);
    // The internal resolution scale (an enhancement, R-SCALE): its fingerprints compare only with a baseline at the same scale.
    u32 scale = 1;
    if (const auto it = options.find("scale"); it != options.end()) {
        const u64 wanted = whole_number(it->second, "--scale");
        if (wanted < 1 || wanted > 8) usage_error("bench --scale wants a whole number from 1 to 8, not '{}'", it->second);
        scale = static_cast<u32>(wanted);
    }
    // Widescreen (R-WIDE) likewise.
    const bool widescreen = options.contains("widescreen");
    const auto filters = parse_filters(options);
    if (const auto base = options.find("baseline"); base != options.end()) {
        const JsonValue baseline = load_json(utf8_path(base->second));
        if (baseline.number_or("anisotropy", 1) != filters.anisotropy || baseline.number_or("msaa", 1) != filters.msaa ||
            baseline.bool_or("fxaa", false) != filters.fxaa)
            fail("bench --baseline {} used different anisotropic filtering or anti-aliasing settings", base->second);
        const u32 base_scale = static_cast<u32>(baseline.number_or("scale", 1));
        if (base_scale != scale)
            fail("bench --baseline {} was run at scale {}, this run is at scale {}: the fingerprints cannot agree",
                 base->second, base_scale, scale);
        if (baseline.bool_or("widescreen", false) != widescreen)
            fail("bench --baseline {} was run {} widescreen, this run {}: the fingerprints cannot agree", base->second,
                 widescreen ? "without" : "in", widescreen ? "in it" : "without it");
    }

    bool ok = true;
    JsonWriter scenarios;
    scenarios.begin_array();
    JsonValue machine_source;
    for (const Scenario& s : chosen) {
        JsonValue data;
        ok &= write_scenario(scenarios, paths, s, repeat, profile, warp, hz, scale, widescreen, filters, data);
        if (machine_source.is_null() && !data.is_null()) machine_source = std::move(data);
    }
    scenarios.end_array();

    // The scenarios as a parsed value, for the comparison with the baseline.
    JsonValue scenarios_value, current;
    std::string parse_error;
    json_parse(scenarios.text(), scenarios_value, parse_error);
    current.kind = JsonValue::Kind::Object;
    current.object.emplace_back("scenarios", scenarios_value);
    JsonWriter comparison;
    bool compared = false;
    if (const auto base = options.find("baseline"); base != options.end()) {
        const JsonValue baseline = load_json(utf8_path(base->second));
        ok &= compare_bench(comparison, current, baseline);
        compared = true;
    }

    out.begin_object();
    out.field("ok", ok).field("timestamp", timestamp());
    out.field("quick", options.contains("quick")).field("repeat", repeat).field("profiled", profile);
    out.field("scale", scale).field("widescreen", widescreen);
    out.field("anisotropy", filters.anisotropy).field("msaa", filters.msaa).field("fxaa", filters.fxaa);
    out.field("budget_ms", perf::round4(perf::kBudgetMs));
    out.key("machine");
    if (const JsonValue* m = machine_source.find("machine")) write_value(out, *m);
    else out.null();
    out.key("scenarios").json(std::string_view(scenarios.text()).substr(0, scenarios.text().size() - 1));
    if (compared) {
        out.field("baseline_file", options.at("baseline"));
        out.key("comparison").json(std::string_view(comparison.text()).substr(0, comparison.text().size() - 1));
    }
    out.end_object();
    try {
        const fs::path dir = paths.local / "bench";
        fs::create_directories(dir);
        write_text(dir / std::format("bench_{}.json", timestamp()), out.text());
        if (const auto file = options.find("out"); file != options.end()) write_text(utf8_path(file->second), out.text());
    } catch (const std::exception& e) {
        std::println(stderr, "bench: the copy could not be written: {}", e.what());
    }
    return ok ? 0 : 1;
}

} // namespace p3fes
