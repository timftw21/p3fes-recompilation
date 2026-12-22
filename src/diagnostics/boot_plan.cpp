#include "diagnostics/boot_plan.h"

#include <algorithm>
#include <print>
#include <queue>
#include <set>

#include "recompiler/bindings.h"
#include "recompiler/census.h"
#include "recompiler/ee_analysis.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/r5900.h"
#include "recompiler/recompile.h"
#include "system/kernel.h"

namespace p3fes {

namespace {

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

// One reference from a function to another, in the order the code reaches it.
struct Edge {
    u32 pc, target;
    char kind; // 'c' a call, 't' a tail jump, 'p' an address that is built in code (a callback being registered)
};

struct Reach {
    std::map<u32, u32> rank;   // first visit in a depth-first walk that follows the code's own order
    std::map<u32, u32> depth;  // fewest references from the entry
    std::map<u32, u32> parent; // the function whose reference first reached it
    std::vector<u32> order;
    bool reached(u32 fn) const { return rank.contains(fn); }
};

// What the SIF layer's identified functions are, by the name in platform-bindings.tsv.
enum class SifRole { None, InitRpc, InitCmd, SendCmd, BindRpc, CallRpc };
SifRole role_of(std::string_view name) {
    if (name == "sceSifInitRpc") return SifRole::InitRpc;
    if (name == "sceSifInitCmd") return SifRole::InitCmd;
    if (name == "sceSifSendCmd" || name == "isceSifSendCmd") return SifRole::SendCmd;
    if (name == "sceSifBindRpc") return SifRole::BindRpc;
    if (name == "sceSifCallRpc") return SifRole::CallRpc;
    return SifRole::None;
}

// Which step of the work a hardware unit belongs to (the user's phases A to C, the later steps by name).
std::string phase_of(const ps2::HardwareRegister& reg) {
    const std::string& u = reg.unit;
    if (u == "SIF") return "B (IOP)";
    if (u == "IPU") return "5 (movies)";
    if (u == "TIMER" || u == "INTC") return "A (clock and interrupts)";
    if (u == "DMAC") {
        const std::string& n = reg.name;
        if (n.starts_with("D8_") || n.starts_with("D9_")) return "C (scratchpad transfers)";
        if (n.starts_with("D3_") || n.starts_with("D4_")) return "5 (movies)";
        if (n.starts_with("D5_") || n.starts_with("D6_") || n.starts_with("D7_")) return "B (IOP)";
        return "C (graphics)";
    }
    return "C (graphics)";
}

} // namespace

int boot_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    const size_t top = options.contains("top") ? std::stoul(options.at("top")) : 40;
    const Bindings bindings = load_bindings(paths.knowledge / "platform-bindings.tsv");
    const EeImage image = load_executable(paths);
    std::println(stderr, "Analysing the executable");
    const ee::Analysis analysis(image);
    const std::map<u32, NamedFunction> named = identify_functions(analysis);
    const auto& functions = analysis.functions();

    // ---- the references between functions ----
    std::vector<std::pair<u32, u32>> pointer_refs; // (pc, function) where code builds a function's address
    for (const ee::ConstantRef& c : analysis.constants())
        if (c.kind == ee::RefKind::Address && functions.contains(c.value)) pointer_refs.emplace_back(c.pc, c.value);
    std::map<u32, std::vector<Edge>> graph;
    for (const auto& [start, f] : functions) {
        std::vector<Edge>& edges = graph[start];
        for (u32 pc = f.start; pc < f.end; pc += 4) {
            if (!analysis.is_code(pc)) continue;
            const ee::Insn in = ee::decode(image.word(pc));
            if (in.op == ee::Op::JAL) {
                const u32 t = ee::jump_target(in, pc);
                if (functions.contains(t)) edges.push_back({pc, t, 'c'});
            } else if (in.op == ee::Op::J) {
                const u32 t = ee::jump_target(in, pc);
                if (t < f.start || t >= f.end)
                    if (const ee::Function* g = analysis.function_containing(t)) edges.push_back({pc, g->start, 't'});
            } else if (ee::is_conditional_branch(in.op) && ee::is_link(in.op)) {
                const u32 t = ee::branch_target(in, pc);
                if (functions.contains(t)) edges.push_back({pc, t, 'c'});
            }
        }
    }
    for (const auto& [pc, target] : pointer_refs)
        if (const ee::Function* f = analysis.function_containing(pc); f && f->start != target)
            graph[f->start].push_back({pc, target, 'p'});
    for (auto& [fn, edges] : graph)
        std::ranges::sort(
            edges, [](const Edge& a, const Edge& b) { return std::pair{a.pc, a.target} < std::pair{b.pc, b.target}; });

    // A bound function stands in for its body: what the body would call or touch is not on the path.
    std::set<u32> bound;
    for (const auto& [address, row] : bindings.by_address)
        if (functions.contains(address) && row->kind != "observe") bound.insert(address);

    // ---- how early the boot path reaches each function ----
    Reach reach;
    const u32 entry = image.entry();
    {
        struct Frame {
            u32 fn;
            size_t next;
        };
        std::vector<Frame> stack;
        reach.rank[entry] = 0;
        reach.depth[entry] = 0;
        reach.order.push_back(entry);
        stack.push_back({entry, 0});
        while (!stack.empty()) {
            Frame& frame = stack.back();
            const auto& edges = graph[frame.fn];
            if (bound.contains(frame.fn) || frame.next >= edges.size()) {
                stack.pop_back();
                continue;
            }
            const u32 target = edges[frame.next++].target;
            if (reach.rank.contains(target)) continue;
            reach.rank[target] = static_cast<u32>(reach.order.size());
            reach.parent[target] = frame.fn;
            reach.order.push_back(target);
            stack.push_back({target, 0});
        }
        std::queue<u32> queue;
        queue.push(entry);
        while (!queue.empty()) {
            const u32 fn = queue.front();
            queue.pop();
            if (bound.contains(fn)) continue;
            for (const Edge& e : graph[fn])
                if (!reach.depth.contains(e.target)) {
                    reach.depth[e.target] = reach.depth[fn] + 1;
                    queue.push(e.target);
                }
        }
    }
    const auto label = [&](u32 fn) -> std::string {
        if (const BindingRow* row = bindings.function(fn)) return row->name;
        if (const auto it = named.find(fn); it != named.end()) return it->second.name;
        return {};
    };
    const auto library = [&](u32 fn) -> std::string {
        if (const BindingRow* row = bindings.function(fn)) return row->library;
        if (const auto it = named.find(fn); it != named.end()) return it->second.library;
        return {};
    };
    const auto function_of = [&](u32 pc) -> u32 {
        const ee::Function* f = analysis.function_containing(pc);
        return f ? f->start : 0;
    };
    const auto where = [&](JsonWriter& j, u32 fn) {
        j.field("function", hex32(fn));
        if (const std::string n = label(fn); !n.empty()) j.field("name", n);
        if (const std::string l = library(fn); !l.empty()) j.field("library", l);
        if (reach.reached(fn)) j.field("rank", reach.rank.at(fn)).field("depth", reach.depth.at(fn));
    };

    // The merged queue: what stops the run, by how early it is reached.
    struct NextStop {
        u32 rank;
        std::string text;
    };
    std::vector<NextStop> next_stops;

    // ---- kernel calls ----
    struct CallInfo {
        std::string name;
        std::set<u32> stubs;
        u32 sites = 0;
        u32 rank = ~0u;
        u32 depth = ~0u;
        u32 first_stub = 0;
    };
    std::map<s32, CallInfo> calls;
    u32 syscall_sites_off_path = 0;
    for (const ee::SyscallSite& s : analysis.syscalls()) {
        const u32 fn = function_of(s.pc);
        if (!reach.reached(fn) || !s.known_number) {
            ++syscall_sites_off_path;
            continue;
        }
        CallInfo& info = calls[s.number];
        info.name = std::string(ps2::syscall_name(s.number));
        info.stubs.insert(fn);
        ++info.sites;
        if (reach.rank.at(fn) < info.rank) {
            info.rank = reach.rank.at(fn);
            info.depth = reach.depth.at(fn);
            info.first_stub = fn;
        }
    }
    std::vector<std::pair<s32, const CallInfo*>> call_order;
    for (const auto& [number, info] : calls) call_order.emplace_back(number, &info);
    std::ranges::sort(call_order, [](const auto& a, const auto& b) { return a.second->rank < b.second->rank; });
    std::map<std::string, u32> call_status_counts;
    out.begin_object();
    out.field("command", "boot --plan");
    std::vector<std::string> problems;

    out.key("kernel_calls").begin_array();
    for (const auto& [number, info] : call_order) {
        const BindingRow* row = bindings.kernel_call(number);
        const bool in_code = system::Kernel::find_call(number) != nullptr;
        std::string status = "unbound";
        if (row)
            status = row->kind == "native" ? "bound" : row->kind == "iop" ? "iop_frontier" : row->kind;
        else if (in_code)
            status = "bound";
        if (row && row->kind == "native" && !in_code)
            problems.push_back(std::format("syscall:{} is a native row but the kernel has no implementation", number));
        if (!row && in_code)
            problems.push_back(
                std::format("syscall:{} is implemented but has no row in platform-bindings.tsv", number));
        ++call_status_counts[status];
        out.begin_object().field("number", number).field("name", info->name).field("rank", info->rank);
        out.field("depth", info->depth).field("status", status).field("sites", info->sites);
        out.key("stubs").begin_array();
        for (const u32 stub : info->stubs) out.value(hex32(stub));
        out.end_array();
        out.field("first_reached_in", hex32(reach.parent.contains(info->first_stub) ? reach.parent.at(info->first_stub)
                                                                                    : info->first_stub));
        if (row) out.field("evidence", row->evidence);
        out.end_object();
        if (status != "bound")
            next_stops.push_back({info->rank, std::format("{} kernel call {} ({}) via {}", status, number, info->name,
                                                          hex32(info->first_stub))});
    }
    out.end_array();

    // ---- the IOP: the SIF RPC layer's callers ----
    struct IopSite {
        u32 pc, function;
        SifRole role;
        std::optional<u32> client, a1;
    };
    std::vector<IopSite> iop_sites;
    std::map<SifRole, std::set<u32>> role_functions;
    for (const auto& [address, row] : bindings.by_address) {
        const SifRole role = role_of(row->name);
        if (role != SifRole::None) role_functions[role].insert(address);
    }
    std::map<u32, u32> reached_by_role_target;
    for (const auto& [fn, edges] : graph) {
        if (!reach.reached(fn) || bound.contains(fn)) continue;
        for (const Edge& e : edges) {
            if (e.kind == 'p') continue;
            for (const auto& [role, targets] : role_functions) {
                if (!targets.contains(e.target)) continue;
                const auto args = constant_call_arguments(analysis, e.pc);
                iop_sites.push_back({e.pc, fn, role, args[0], args[1]});
                ++reached_by_role_target[e.target];
            }
        }
    }
    std::ranges::sort(iop_sites, [&](const IopSite& a, const IopSite& b) {
        return std::pair{reach.rank.at(a.function), a.pc} < std::pair{reach.rank.at(b.function), b.pc};
    });
    std::map<u32, u32> client_server; // a client structure's address -> the server id it was bound to
    for (const IopSite& s : iop_sites)
        if (s.role == SifRole::BindRpc && s.client && s.a1) client_server[*s.client] = *s.a1;
    struct Server {
        std::set<u32> functions;
        u32 binds = 0, calls = 0, first_rank = ~0u;
        std::vector<std::string> sites;
    };
    std::map<u32, Server> servers;
    std::vector<std::string> unresolved;
    for (const IopSite& s : iop_sites) {
        if (s.role != SifRole::BindRpc && s.role != SifRole::CallRpc) continue;
        std::optional<u32> server;
        if (s.role == SifRole::BindRpc)
            server = s.a1;
        else if (s.client && client_server.contains(*s.client))
            server = client_server.at(*s.client);
        const u32 rank = reach.rank.at(s.function);
        const std::string where_text = std::format(
            "{}{} at {}", s.role == SifRole::BindRpc ? "bind" : "call",
            s.role == SifRole::CallRpc && s.a1 ? std::format(" function {}", *s.a1) : std::string(), hex32(s.pc));
        if (!server) {
            unresolved.push_back(std::format("{} in {} ({}): the {} is not a constant there", where_text,
                                             hex32(s.function), label(s.function),
                                             s.role == SifRole::BindRpc ? "server id" : "client"));
            continue;
        }
        Server& sv = servers[*server];
        sv.first_rank = std::min(sv.first_rank, rank);
        if (s.role == SifRole::BindRpc)
            ++sv.binds;
        else {
            ++sv.calls;
            if (s.a1)
                sv.functions.insert(*s.a1);
            else
                unresolved.push_back(std::format("{} in {} ({}): the function number is not a constant", where_text,
                                                 hex32(s.function), label(s.function)));
        }
        sv.sites.push_back(std::format("{} in {} ({})", where_text, hex32(s.function), label(s.function)));
    }
    out.key("iop_frontier").begin_object();
    out.key("sif_layer").begin_array();
    for (const auto& [address, row] : bindings.by_address) {
        if (role_of(row->name) == SifRole::None) continue;
        out.begin_object()
            .field("address", hex32(address))
            .field("name", row->name)
            .field("status", row->kind == "iop" ? "iop_frontier" : row->kind);
        out.field("callers_on_the_path",
                  reached_by_role_target.contains(address) ? reached_by_role_target.at(address) : 0u);
        if (reach.reached(address)) out.field("rank", reach.rank.at(address));
        out.end_object();
        if (reach.reached(address) && row->kind != "native")
            next_stops.push_back(
                {reach.rank.at(address), std::format("iop_frontier {} {}", row->name, hex32(address))});
    }
    out.end_array();
    std::vector<std::pair<u32, u32>> server_order;
    for (const auto& [id, sv] : servers) server_order.emplace_back(sv.first_rank, id);
    std::ranges::sort(server_order);
    out.key("rpc_servers").begin_array();
    for (const auto& [rank, id] : server_order) {
        const Server& sv = servers.at(id);
        out.begin_object()
            .field("server_id", hex32(id))
            .field("rank", rank)
            .field("bind_sites", sv.binds)
            .field("call_sites", sv.calls);
        out.key("function_numbers").begin_array();
        for (const u32 f : sv.functions) out.value(f);
        out.end_array();
        out.key("sites").begin_array();
        for (const std::string& t : sv.sites) out.value(t);
        out.end_array();
        out.end_object();
    }
    out.end_array();
    out.key("unresolved_sites").begin_array();
    for (const std::string& t : unresolved) out.value(t);
    out.end_array();
    // The SIF kernel calls (DMA and registers): the layer below.
    out.key("sif_kernel_calls").begin_array();
    for (const auto& [number, info] : call_order)
        if (info->name.contains("Sif"))
            out.begin_object().field("number", number).field("name", info->name).field("rank", info->rank).end_object();
    out.end_array();
    out.end_object();

    // ---- the hardware frontier ----
    struct HardwareFunction {
        u32 sites = 0;
        std::map<std::string, u32> units;
        std::set<std::string> registers, phases;
        u32 first_pc = ~0u;
        u32 loads = 0, stores = 0, addresses = 0;
    };
    std::map<u32, HardwareFunction> hardware; // by function
    std::vector<ee::ConstantRef> hardware_refs = analysis.constants();
    hardware_refs.insert(hardware_refs.end(), analysis.flow_hardware_refs().begin(), analysis.flow_hardware_refs().end());
    for (const ee::ConstantRef& c : hardware_refs) {
        const auto reg = ps2::hardware_register(c.value);
        if (!reg) continue;
        // A small constant that happens to fall in a timer's range is data, not an address.
        if (c.kind == ee::RefKind::Address && reg->name.empty()) continue;
        // A word load or store of an EE timer register is not a stop: the generator turns it into a read of the guest
        // clock or a recorded write (system/timers.cpp, kernel_semantics.md K-TIMER). What the timer would have to do
        // that nothing models (a compare interrupt, gating) stops at run time, naming the register.
        if (c.kind != ee::RefKind::Address && reg->unit == "TIMER" && !reg->name.empty() && c.size == 4) continue;
        // The same for the registers the native services answer (the DMAC's status and control registers, the
        // scratchpad channels 8 and 9, the GS's privileged registers: ps2::hardware_hooked, system/graphics.cpp). What
        // they cannot answer (a transfer on another channel, a mode they do not model) stops at run time, naming it.
        if (c.kind != ee::RefKind::Address && ps2::hardware_hooked(*reg, c.size)) continue;
        // An address taken for a hooked register (the stores through it are the hooked ones, found by the flow pass).
        if (c.kind == ee::RefKind::Address && (ps2::hardware_hooked(*reg, 8) || ps2::hardware_hooked(*reg, 4))) continue;
        const u32 fn = function_of(c.pc);
        if (!fn) continue;
        HardwareFunction& h = hardware[fn];
        ++h.sites;
        ++h.units[reg->unit];
        if (!reg->name.empty()) h.registers.insert(reg->name);
        h.phases.insert(phase_of(*reg));
        h.first_pc = std::min(h.first_pc, c.pc);
        (c.kind == ee::RefKind::Load ? h.loads : c.kind == ee::RefKind::Store ? h.stores : h.addresses) += 1;
    }
    u32 on_path = 0, off_path = 0, in_bound = 0, sites_on_path = 0, sites_in_bound = 0, sites_off_path = 0;
    std::map<std::string, u32> units_on_path;
    std::vector<u32> frontier;
    for (const auto& [fn, h] : hardware) {
        if (bound.contains(fn)) {
            ++in_bound;
            sites_in_bound += h.sites;
        } else if (reach.reached(fn)) {
            ++on_path;
            sites_on_path += h.sites;
            frontier.push_back(fn);
            for (const auto& [unit, n] : h.units) units_on_path[unit] += n;
        } else {
            ++off_path;
            sites_off_path += h.sites;
        }
    }
    std::ranges::sort(frontier, [&](u32 a, u32 b) { return reach.rank.at(a) < reach.rank.at(b); });
    out.key("hardware_frontier").begin_object();
    out.field("functions_on_the_path", on_path).field("sites_on_the_path", sites_on_path);
    out.field("functions_inside_bound_functions", in_bound).field("sites_inside_bound_functions", sites_in_bound);
    out.field("functions_off_the_path", off_path).field("sites_off_the_path", sites_off_path);
    out.key("sites_on_the_path_by_unit").begin_object();
    for (const auto& [unit, n] : units_on_path) out.field(unit, n);
    out.end_object();
    out.key("functions").begin_array();
    for (const u32 fn : frontier) {
        const HardwareFunction& h = hardware.at(fn);
        out.begin_object();
        where(out, fn);
        out.field("sites", h.sites)
            .field("loads", h.loads)
            .field("stores", h.stores)
            .field("addresses_taken", h.addresses);
        out.key("units").begin_object();
        for (const auto& [unit, n] : h.units) out.field(unit, n);
        out.end_object();
        out.key("registers").begin_array();
        size_t shown = 0;
        for (const std::string& r : h.registers)
            if (shown++ < 12) out.value(r);
        out.end_array();
        out.key("phase").begin_array();
        for (const std::string& p : h.phases) out.value(p);
        out.end_array();
        out.field("first_site", hex32(h.first_pc));
        out.end_object();
        next_stops.push_back({reach.rank.at(fn), std::format("hardware_frontier {} ({}) {} sites, {}", hex32(fn),
                                                             label(fn), h.sites, h.units.begin()->first)});
    }
    out.end_array();
    out.end_object();

    // ---- the bindings, apart from the translated code ----
    std::map<std::string, u32> by_kind;
    u32 functions_bound = 0;
    u64 instructions_replaced = 0;
    out.key("bindings").begin_object();
    out.key("rows").begin_array();
    for (const BindingRow& row : bindings.rows) {
        ++by_kind[row.kind];
        out.begin_object()
            .field("target", row.target)
            .field("name", row.name)
            .field("library", row.library)
            .field("kind", row.kind);
        if (!row.is_kernel_call) {
            const bool known = functions.contains(row.address);
            ++functions_bound;
            if (known) instructions_replaced += functions.at(row.address).instructions;
            out.field("is_function_start", known);
            if (known && reach.reached(row.address))
                out.field("rank", reach.rank.at(row.address));
            else
                out.field("on_the_boot_path", false);
            if (row.kind == "unbound" && reach.reached(row.address))
                next_stops.push_back(
                    {reach.rank.at(row.address), std::format("unbound_function {} {}", hex32(row.address), row.name)});
        }
        out.end_object();
    }
    out.end_array();
    out.key("rows_by_kind").begin_object();
    for (const auto& [kind, n] : by_kind) out.field(kind, n);
    out.end_object();
    out.field("guest_functions_in_the_file", functions_bound)
        .field("guest_instructions_not_translated", instructions_replaced);
    out.end_object();

    // ---- the summary and the merged queue ----
    u64 reached_instructions = 0;
    for (const u32 fn : reach.order)
        if (!bound.contains(fn)) reached_instructions += functions.at(fn).instructions;
    out.key("summary").begin_object();
    out.field("functions_on_the_boot_path", reach.order.size()).field("functions_in_the_executable", functions.size());
    out.field("instructions_on_the_boot_path_translated", reached_instructions);
    out.field("syscall_sites_off_the_path", syscall_sites_off_path);
    out.key("kernel_calls_by_status").begin_object();
    for (const auto& [status, n] : call_status_counts) out.field(status, n);
    out.end_object();
    out.field("rpc_servers_found", servers.size()).field("rpc_sites_unresolved", unresolved.size());
    out.field("hardware_frontier_functions", on_path).field("hardware_frontier_sites", sites_on_path);
    out.end_object();

    std::ranges::stable_sort(next_stops, [](const NextStop& a, const NextStop& b) { return a.rank < b.rank; });
    out.key("next_stops").begin_array();
    for (size_t i = 0; i < next_stops.size() && i < top; ++i)
        out.begin_object().field("rank", next_stops[i].rank).field("stop", next_stops[i].text).end_object();
    out.end_array();
    out.key("problems").begin_array();
    for (const std::string& p : problems) out.value(p);
    out.end_array();
    out.field("ok", problems.empty());
    out.end_object();
    return problems.empty() ? 0 : 1;
}

} // namespace p3fes
