#include "recompiler/bindings.h"

#include <charconv>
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
        unsigned n;
        const auto [end, error] = std::from_chars(name.data() + 1, name.data() + name.size(), n);
        if (error == std::errc{} && end == name.data() + name.size() && n < 32)
            return resource = ee::kResFpr + n, true;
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
            if (stripped != "target\tname\tlibrary\tkind\tnative\twrites\tevidence")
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
        std::string_view target = row.target;
        const auto parse = [&](auto& value, int base) {
            const auto [end, error] = std::from_chars(target.data(), target.data() + target.size(), value, base);
            if (error != std::errc{} || end != target.data() + target.size())
                fail("{}:{}: invalid target '{}'", display(file), number, row.target);
        };
        if (target.starts_with("syscall:")) {
            row.is_kernel_call = true;
            target.remove_prefix(8);
            parse(row.call_number, 10);
        } else {
            if (target.starts_with("0x") || target.starts_with("0X")) target.remove_prefix(2);
            parse(row.address, 16);
            if (row.address & 3) fail("{}:{}: unaligned function address {}", display(file), number, row.target);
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
        if (row.writes_text.empty() || row.writes_text.ends_with(','))
            fail("{}:{}: missing register declaration", display(file), number);
        if (row.kind == "observe" && (row.is_kernel_call || row.writes_text != "none"))
            fail("{}:{}: an observer must be a guest function with writes=none", display(file), number);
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
    if (header) fail("{} has no binding table header", display(file));
    for (const BindingRow& row : out.rows) {
        const bool fresh = row.is_kernel_call ? out.by_call.emplace(row.call_number, &row).second
                                              : out.by_address.emplace(row.address, &row).second;
        if (!fresh) fail("{}:{}: {} is listed twice", display(file), row.line, row.target);
    }
    return out;
}

} // namespace p3fes
