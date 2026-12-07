#include "recompiler/bindings.h"

#include <sstream>

#include "recompiler/ps2_tables.h"
#include "recompiler/r5900.h"
#include "system/kernel.h"
#include "system/natives.h"

namespace p3fes {

bool register_by_name(std::string_view name, unsigned& resource) {
    for (unsigned r = 1; r < 32; ++r)
        if (ee::gpr_name(r) == name) {
            resource = ee::kResGpr + r;
            return true;
        }
    if (name == "hi") return resource = ee::kResHi, true;
    if (name == "lo") return resource = ee::kResLo, true;
    if (name == "facc") return resource = ee::kResFpuAcc, true;
    if (name == "fcr31") return resource = ee::kResFcr, true;
    if (name.size() >= 2 && name[0] == 'f') {
        unsigned n = 0;
        for (const char ch : name.substr(1)) {
            if (ch < '0' || ch > '9') return false;
            n = n * 10 + static_cast<unsigned>(ch - '0');
        }
        if (n < 32) return resource = ee::kResFpr + n, true;
    }
    return false;
}

namespace {

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> cells;
    size_t at = 0;
    for (;;) {
        const size_t tab = line.find('\t', at);
        if (tab == std::string::npos) {
            cells.push_back(line.substr(at));
            return cells;
        }
        cells.push_back(line.substr(at, tab - at));
        at = tab + 1;
    }
}

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.pop_back();
    size_t start = 0;
    while (start < text.size() && text[start] == ' ') ++start;
    return text.substr(start);
}

} // namespace

Bindings load_bindings(const fs::path& file) {
    if (!fs::exists(file)) fail("{} is missing: it is a hand-written file of the repository", display(file));
    const std::vector<u8> bytes = read_file(file);
    std::istringstream in(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    Bindings out;
    std::string line;
    int number = 0;
    bool header = true;
    while (std::getline(in, line)) {
        ++number;
        const std::string stripped = trim(line);
        if (stripped.empty() || stripped[0] == '#') continue;
        if (header) { // the column names
            header = false;
            if (!stripped.starts_with("target\t"))
                fail("{}:{}: the first line must be the column names", display(file), number);
            continue;
        }
        const std::vector<std::string> cells = split_tabs(line);
        if (cells.size() != 7) fail("{}:{}: {} columns, expected 7", display(file), number, cells.size());
        BindingRow row;
        row.line = number;
        row.target = trim(cells[0]);
        row.name = trim(cells[1]);
        row.library = trim(cells[2]);
        row.kind = trim(cells[3]);
        row.native = trim(cells[4]);
        row.writes_text = trim(cells[5]);
        row.evidence = trim(cells[6]);
        if (row.target.starts_with("syscall:")) {
            row.is_kernel_call = true;
            row.call_number = std::stoi(row.target.substr(8));
        } else {
            try {
                row.address = static_cast<u32>(std::stoul(row.target, nullptr, 16));
            } catch (const std::exception&) {
                fail("{}:{}: the target '{}' is neither an address nor syscall:N", display(file), number, row.target);
            }
        }
        if (std::ranges::find(kBindingKinds, std::string_view(row.kind)) == std::end(kBindingKinds))
            fail("{}:{}: unknown kind '{}'", display(file), number, row.kind);
        if (row.name.empty() || row.evidence.empty())
            fail("{}:{}: every row names the function and gives its evidence", display(file), number);
        if (row.kind == "native" || row.kind == "iop" || row.kind == "observe") {
            if (row.is_kernel_call) {
                if (row.native != "kernel")
                    fail("{}:{}: a kernel call's native column is 'kernel'", display(file), number);
            } else if (!system::find_native(row.native)) {
                fail("{}:{}: there is no native named '{}' (src/system/natives.h)", display(file), number, row.native);
            }
        }
        if (row.is_kernel_call) {
            // The row and the kernel agree: bound calls exist there, unbound ones do not, and the name is PS2SDK's.
            const bool implemented = system::Kernel::find_call(row.call_number) != nullptr;
            if ((row.kind == "native" || row.kind == "iop") && !implemented)
                fail("{}:{}: kernel call {} is bound but src/system/kernel_calls.cpp does not implement it",
                     display(file), number, row.call_number);
            if (row.kind == "unbound" && implemented)
                fail("{}:{}: kernel call {} is marked unbound but the kernel implements it", display(file), number,
                     row.call_number);
            const std::string_view expected = ps2::syscall_name(row.call_number);
            if (!expected.empty() && row.name != expected)
                fail("{}:{}: kernel call {} is called {} in PS2SDK, not {}", display(file), number, row.call_number,
                     expected, row.name);
        }
        if (row.writes_text == "all") {
            row.writes_all = true;
        } else {
            row.writes_all = false;
            if (row.writes_text != "none") {
                std::istringstream names(row.writes_text);
                std::string name;
                while (std::getline(names, name, ',')) {
                    unsigned resource = 0;
                    if (!register_by_name(trim(name), resource))
                        fail("{}:{}: '{}' is not a register name", display(file), number, name);
                    row.writes.set(resource);
                }
            }
        }
        if (row.kind == "unbound" || row.kind == "iop") row.writes_all = true; // they stop: nothing is promised
        if (row.kind == "observe") row.writes_all = false;                       // an observer changes no register
        out.rows.push_back(std::move(row));
    }
    for (const BindingRow& row : out.rows) {
        const bool fresh = row.is_kernel_call ? out.by_call.emplace(row.call_number, &row).second
                                              : out.by_address.emplace(row.address, &row).second;
        if (!fresh) fail("{}:{}: {} is listed twice", display(file), row.line, row.target);
    }
    return out;
}

} // namespace p3fes
