#pragma once
// Static analysis of the EE executable (DESIGN.txt section 2): code found by reachability from the entry
// point, call targets, code addresses held in code and data, and jump tables. The executable has no
// symbols, relocations or unwind tables, and code and data share one section, so nothing is found by a
// linear sweep. The results seed the census (step 1) and the recompiler (step 2).

#include <map>
#include <set>

#include "recompiler/elf.h"
#include "recompiler/r5900.h"

namespace p3fes::ee {

enum class Seed : u8 {
    Entry,        // the ELF entry point
    Call,         // a JAL or BxxAL target
    TailJump,     // a J target outside the function that holds the J
    CodePointer,  // an address built in code (lui with addiu/ori) that is a function start
    DataPointer,  // a word in data that is a function start
};
std::string_view seed_name(Seed s);

struct Function {
    u32 start = 0;
    u32 end = 0;           // exclusive: the next function's start, or the end of its last reached word
    u32 instructions = 0;  // reached code words in [start, end)
    Seed seed = Seed::Call;
    bool from_entry = false;  // reached from the entry point through direct calls, jumps and code pointers
    std::vector<u32> callees;  // direct call targets
    std::vector<u32> continuations; // non-linking edges to blocks split off by a code patch
};

enum class RefKind : u8 { Address, Load, Store };

// An address the code computes: lui with addiu/ori, gp-relative addiu, or the effective address of a load
// or store whose base register holds such a constant.
struct ConstantRef {
    u32 pc = 0;
    u32 value = 0;
    RefKind kind = RefKind::Address;
    u8 size = 0;  // loads and stores: bytes
};

struct JumpTable {
    u32 jr_pc = 0;
    u32 table = 0;
    bool bounded = false;  // the entry count comes from the switch's bound check
    u32 slots = 0; // including unused null slots in a mod-expanded table
    std::vector<u32> targets;
};

struct UnresolvedJump {
    u32 pc = 0;
    std::string reason;
};

struct PointerJump {
    u32 pc = 0;
    u32 variable = 0;     // the pointer variable's address, or 0
    std::string member;   // otherwise the load, e.g. "68(v0)"
};

struct SyscallSite {
    u32 pc = 0;
    s32 number = 0;
    bool known_number = false;
};

struct Undecodable {
    u32 pc = 0;
    u32 word = 0;
};

class Analysis {
public:
    explicit Analysis(const EeImage& image, bool index_image_pointers = false, std::span<const u32> callbacks = {},
                      const std::set<u32>& original_entries = {});

    const EeImage& image() const { return image_; }
    bool is_code(u32 va) const;
    bool is_block_entry(u32 va) const;
    const std::map<u32, Function>& functions() const { return functions_; }
    const Function* function_containing(u32 va) const;
    u32 code_start() const { return code_start_; }
    u32 code_end() const { return code_end_; }  // exclusive: past the highest reached word
    u64 code_words() const { return code_words_; }

    const std::vector<ConstantRef>& constants() const { return constants_; }
    // Loads and stores of hardware registers whose base the flow of a function proves constant and that `constants()`
    // does not list (the access after a branch). The census does not use them; the generator and the boot plan do.
    const std::vector<ConstantRef>& flow_hardware_refs() const { return flow_refs_; }
    const std::vector<JumpTable>& jump_tables() const { return jump_tables_; }
    const std::vector<UnresolvedJump>& unresolved_jumps() const { return unresolved_; }
    const std::vector<u32>& indirect_calls() const { return indirect_calls_; }  // JALR sites
    // Tail calls through a pointer: a variable (lui, lw, jr) or a structure member (lw x, off(p); jr x).
    const std::vector<PointerJump>& pointer_jumps() const { return pointer_jumps_; }
    const std::vector<SyscallSite>& syscalls() const { return syscalls_; }
    const std::vector<Undecodable>& undecodable() const { return undecodable_; }
    const std::vector<std::pair<u32, u32>>& bad_targets() const { return bad_targets_; }  // (pc, target)
    // Data words holding function starts: (word address, function).
    const std::vector<std::pair<u32, u32>>& data_pointers() const { return data_pointers_; }
    // Optional reverse index for data inspection. Unlike data_pointers(), the target need
    // not be a function. A matching word is a candidate, not proof that it is a pointer.
    const std::vector<std::pair<u32, u32>>& image_pointers() const { return image_pointers_; }

private:
    void explore(u32 fn_start, u32 entry);
    // `after_branch` also accepts a function that follows an unconditional branch and its delay slot.
    // `slot_before` also accepts a zero word before `va` as the delay slot of the previous function's return (the rule
    // for addresses built in code, without the unconditional-branch ending): a word in a table of code pointers.
    bool plausible_function_start(u32 va, bool after_branch = false, bool slot_before = false) const;
    void resolve_jump(u32 jr_pc, const Insn& jr, u32 fn_start, std::vector<u32>& successors);
    void add_seed(u32 va, Seed seed);
    std::pair<u32, u32> reached_range() const;
    void add_built_address(u32 va);
    void scan_pointers();
    bool scan_flow_addresses();
    void build_functions(bool index_image_pointers, const std::set<u32>& original_entries);
    void find_flow_refs();

    const EeImage& image_;
    std::vector<u8> code_;  // per word: visited as a delay slot, ordinary instruction, or block entry
    std::map<u32, Seed> seeds_;
    std::vector<u32> pending_;
    std::map<u32, Function> functions_;
    std::vector<std::pair<u32, u32>> call_edges_;   // (pc, target)
    std::vector<std::pair<u32, u32>> jump_edges_;   // (pc, target) of J
    std::vector<ConstantRef> constants_;
    std::vector<ConstantRef> flow_refs_;
    std::set<u32>
        table_seeds_; // seeds taken from tables of function pointers (they drop out if another function reaches them)
    std::vector<JumpTable> jump_tables_;
    std::vector<UnresolvedJump> unresolved_;
    std::vector<u32> indirect_calls_;
    std::vector<PointerJump> pointer_jumps_;
    std::vector<SyscallSite> syscalls_;
    std::vector<Undecodable> undecodable_;
    std::vector<std::pair<u32, u32>> bad_targets_;
    std::vector<std::pair<u32, u32>> data_pointers_;
    std::vector<std::pair<u32, u32>> image_pointers_; // (word address, target with RAM mirror removed)
    u32 code_start_ = 0, code_end_ = 0;
    u64 code_words_ = 0;
};

}  // namespace p3fes::ee
