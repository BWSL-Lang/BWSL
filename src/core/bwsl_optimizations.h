// Optimizations that can be turned on and off one by one, and the groups
// that pick a set of them (`--optimizations`).
#pragma once

#include "bwsl_defs.h"

#include <string>
#include <string_view>

namespace BWSL {

// Each turns off cleanly: output stays correct without it. Work a backend
// needs for valid output (a constant branch emitted as a jump, inlining)
// isn't listed. The constant propagation sub-optimizations only act while
// CONSTANT_PROPAGATION is on.
enum class OptimizationId : u8 {
    CONSTANT_PROPAGATION,   // folds constants, decides constant branches
    LOOP_EVALUATION,        // runs loops whose inputs are all constant
    VALUE_RANGES,           // @bounds and other ranges decide comparisons, min/max/clamp
    STORE_FORWARDING,       // a struct field load reads the store that reaches it
    ALGEBRAIC_IDENTITIES,   // x*1, x+0, pow(x, 2), bitwise identities, component reads, known indices
    POW_EXPANSION,          // pow(x, n) for an integer n becomes multiplies
    SINGLE_ITERATION_LOOPS, // a loop that runs at most once becomes jumps
    DEAD_VALUES,            // removes values nothing reads
    COMMON_SUBEXPRESSIONS,  // a value computed again becomes a copy
    SELECT_TERNARIES,       // a cheap, pure ternary evaluates both arms and selects
    SPECULATE_LOGICAL_OPS,  // a cheap, pure && / || operand is evaluated without a branch
    ARRAY_FILL_STORES,      // SPIR-V, WGSL: an array filled element by element in order is one store
    GLES_CONST_TABLES,      // direct GLSL ES: a constant array gets its values where declared
    PHI_VARIABLES,          // SPIRV-Cross output: a variable carried through phis stays one variable
    ENFORCE_BRANCH_HINTS,   // @branch keeps its branch on drivers that ignore DontFlatten (AMD)
    SPLIT_STRUCTS,          // a local struct variable becomes one variable per field
    LOOP_UNROLLING,         // a for loop with a small constant trip count becomes copies of its body
    COUNT,
};

struct OptimizationSet {
    u64 enabled;  // bit per OptimizationId
};

namespace Optimizations {

struct OptimizationInfo {
    OptimizationId id;
    const char* name;
    const char* description;
    const char* longDescription;  // HTML for editor tooltips
};

inline constexpr OptimizationInfo OPTIMIZATIONS[] = {
    {OptimizationId::CONSTANT_PROPAGATION, "constant-propagation",
     "Evaluate known expressions and branches at compile time.",
     "<p>Track constants through assignments and keep only the reachable branch. If <code>int n = 2 "
     "+ 2</code> reaches <code>if (n == 4)</code>, the true arm can run unconditionally. Several "
     "other optimizations depend on this analysis.</p>"},
    {OptimizationId::LOOP_EVALUATION, "loop-evaluation",
     "Compute the result of constant loops at compile time.",
     "<p>When the loop inputs and trip count are known, the compiler can calculate the result once. "
     "Summing <code>0 + 1 + 2 + 3</code> in a loop can yield the literal <code>6</code>. Requires "
     "constant propagation.</p>"},
    {OptimizationId::VALUE_RANGES, "value-ranges",
     "Use known bounds to simplify comparisons and clamps.",
     "<p>Track ranges from expressions and declared bounds. For an integer <code>x</code> in the "
     "range 0 through 7, <code>x &lt; 8</code> is always true and <code>min(x, 7)</code> is just "
     "<code>x</code>. Requires constant propagation.</p>"},
    {OptimizationId::STORE_FORWARDING, "store-forwarding",
     "Reuse a value just written to a struct field.",
     "<p>If the same store reaches a read on every path, the read can use the stored value directly. "
     "After <code>p.x = v</code>, a read of <code>p.x</code> can reuse <code>v</code> until another "
     "write intervenes. Requires constant propagation.</p>"},
    {OptimizationId::ALGEBRAIC_IDENTITIES, "algebraic-identities",
     "Simplify arithmetic, bitwise operations and component reads.",
     "<p>Remove redundant operations and recover components of constructed values. For example, "
     "<code>float2(x, y).y</code> can become <code>y</code>, and <code>flags | 0</code> can become "
     "<code>flags</code>. Requires constant propagation.</p>"},
    {OptimizationId::POW_EXPANSION, "pow-expansion",
     "Expand small integer powers into multiplications.",
     "<p>Replace an eligible power with a short multiplication chain. For <code>pow(x, 4.0)</code>, "
     "the compiler can compute <code>t = x * x</code> once and return <code>t * t</code>. Requires "
     "constant propagation.</p>"},
    {OptimizationId::SINGLE_ITERATION_LOOPS, "single-iteration-loops",
     "Remove back edges from loops that run at most once.",
     "<p>When a second iteration is impossible, the body needs at most one conditional execution. A "
     "loop bounded by <code>i = 0</code>, <code>i &lt; 1</code> and <code>i++</code> can run its "
     "body once. Requires constant propagation.</p>"},
    {OptimizationId::DEAD_VALUES, "dead-values",
     "Remove unused calculations.",
     "<p>Discard results that have no readers and no observable side effects. An unused <code>float "
     "d = dot(a, b)</code> can disappear while output writes remain. Requires constant "
     "propagation.</p>"},
    {OptimizationId::COMMON_SUBEXPRESSIONS, "common-subexpressions",
     "Reuse the result of a repeated calculation.",
     "<p>Look for identical computations whose inputs are unchanged. In <code>(a + b) * (a + "
     "b)</code>, the two additions can share one result.</p>"},
    {OptimizationId::SELECT_TERNARIES, "select-ternaries",
     "Use a select for inexpensive conditional expressions.",
     "<p>When both arms are safe and inexpensive to evaluate, <code>ok ? x : y</code> can become "
     "<code>select(y, x, ok)</code>. Arms with side effects retain conditional execution.</p>"},
    {OptimizationId::SPECULATE_LOGICAL_OPS, "speculate-logical-ops",
     "Evaluate safe, inexpensive logical operands without a branch.",
     "<p>For a condition such as <code>x &gt; 0 &amp;&amp; y &lt; 4</code>, both comparisons can be "
     "evaluated together. An operand that needs short-circuit evaluation keeps its branch.</p>"},
    {OptimizationId::ARRAY_FILL_STORES, "array-fill-stores",
     "Combine ordered writes to a complete local array.",
     "<p>A sequence such as <code>a[0] = 2</code> followed by <code>a[1] = 3</code> can fill a "
     "two-element array with one composite store in SPIR-V. Eligible constant tables can also be "
     "initialized at declaration in WGSL.</p>"},
    {OptimizationId::GLES_CONST_TABLES, "gles-const-tables",
     "Initialize constant tables in direct GLSL ES declarations.",
     "<p>With <code>-gles-direct</code>, a local table filled once with constants can be emitted as "
     "<code>float a[2] = float[2](1.0, 2.0)</code>. This avoids separate element stores.</p>"},
    {OptimizationId::PHI_VARIABLES, "phi-variables",
     "Keep one variable across control-flow joins in SPIRV-Cross output.",
     "<p>When a loop carries an accumulator such as <code>sum += x</code>, reuse the same variable "
     "across iterations. This can remove temporary copies in Metal, HLSL, GLSL and GLSL ES.</p>"},
    {OptimizationId::ENFORCE_BRANCH_HINTS, "enforce-branch-hints",
     "Preserve explicit branch hints on drivers that flatten branches.",
     "<p>For <code>@branch if (a &amp;&amp; b)</code>, retain separate control flow for the operands "
     "and keep merged values in memory. This helps drivers preserve the requested branch.</p>"},
    {OptimizationId::SPLIT_STRUCTS, "split-structs",
     "Optimize the fields of a local struct independently.",
     "<p>Represent a suitable local struct as individual variables. If a shader only reads "
     "<code>p.x</code>, the optimizer can eliminate work used only to calculate "
     "<code>p.y</code>.</p>"},
    {OptimizationId::LOOP_UNROLLING, "loop-unrolling",
     "Expand small loops with constant trip counts.",
     "<p>A loop summing four elements can become four additions with fixed indices such as "
     "<code>a[0]</code> and <code>a[1]</code>. Eligible loops have at most 32 iterations and 1024 "
     "instructions after expansion.</p>"},
};
static_assert(sizeof(OPTIMIZATIONS) / sizeof(OPTIMIZATIONS[0]) == size_t(OptimizationId::COUNT),
              "every optimization needs a catalog entry");
static_assert([] {
    for (size_t i = 0; i < size_t(OptimizationId::COUNT); ++i) {
        const auto& item = OPTIMIZATIONS[i];
        if (size_t(item.id) != i || !item.name || !item.description || !item.longDescription)
            return false;
    }
    return true;
}(), "optimization metadata must be complete and ordered by ID");

static_assert(static_cast<u32>(OptimizationId::COUNT) <= 64, "OptimizationSet holds 64 optimizations");

constexpr u64 Bit(OptimizationId id) { return u64(1) << static_cast<u32>(id); }
constexpr u64 ALL = static_cast<u32>(OptimizationId::COUNT) == 64
    ? ~u64(0) : (u64(1) << static_cast<u32>(OptimizationId::COUNT)) - 1;

// `default` holds every optimization that isn't known to slow down any
// vendor's GPU. A vendor group starts from it, then enables the ones that
// help there and disables the ones that hurt there.
struct GroupInfo {
    const char* name;
    u64 base;
    u64 enable;
    u64 disable;
};

// PHI_VARIABLES is in no group: on its own it was 5% slower on NVIDIA's GL
// compiler, and faster only with the struct split. Turn it on by name.
// ENFORCE_BRANCH_HINTS is for AMD's compiler, which flattens an @branch if
// anyway. It made NVIDIA's Vulkan output slightly faster too.
// SPLIT_STRUCTS and LOOP_UNROLLING are new and in no group yet: turn them on
// by name.
inline constexpr u64 DEFAULT_SET = ALL & ~Bit(OptimizationId::PHI_VARIABLES) &
                                   ~Bit(OptimizationId::SPLIT_STRUCTS) &
                                   ~Bit(OptimizationId::LOOP_UNROLLING);

inline constexpr GroupInfo GROUPS[] = {
    {"off", 0, 0, 0},
    {"default", DEFAULT_SET, 0, 0},
    {"amd", DEFAULT_SET, 0, 0},
    {"nvidia", DEFAULT_SET, 0, 0},
    {"intel", DEFAULT_SET, 0, 0},
};

constexpr OptimizationSet GroupSet(const GroupInfo& group) {
    return {(group.base | group.enable) & ~group.disable};
}

inline OptimizationSet Default() { return {DEFAULT_SET}; }

inline bool IsEnabled(OptimizationSet set, OptimizationId id) { return (set.enabled & Bit(id)) != 0; }

inline const char* Name(OptimizationId id) { return OPTIMIZATIONS[static_cast<u32>(id)].name; }

inline bool FindOptimization(std::string_view name, OptimizationId* id) {
    for (const OptimizationInfo& info : OPTIMIZATIONS) {
        if (name == info.name) {
            *id = info.id;
            return true;
        }
    }
    return false;
}

inline const GroupInfo* FindGroup(std::string_view name) {
    for (const GroupInfo& group : GROUPS) {
        if (name == group.name) return &group;
    }
    return nullptr;
}

// Reads a comma-separated list: at most one group, and optimization names,
// each enabled as written or disabled with a leading `no-`. With no
// group the list starts from `default`. Names override the group wherever
// they are in the list. On failure, *error says why and *out is unchanged.
inline bool Parse(std::string_view text, OptimizationSet* out, std::string* error) {
    const GroupInfo* group = nullptr;
    u64 enable = 0;
    u64 disable = 0;
    while (true) {
        size_t comma = text.find(',');
        std::string_view token = text.substr(0, comma);
        while (!token.empty() && token.front() == ' ') token.remove_prefix(1);
        while (!token.empty() && token.back() == ' ') token.remove_suffix(1);
        if (token.empty()) {
            *error = "empty entry in the optimization list";
            return false;
        }
        bool off = false;
        std::string_view name = token;
        if (name.substr(0, 3) == "no-") {
            OptimizationId ignored;
            // A name that itself starts with "no-" would win, but none does.
            if (!FindOptimization(name, &ignored)) {
                off = true;
                name.remove_prefix(3);
            }
        }
        OptimizationId id;
        if (FindOptimization(name, &id)) {
            u64& same = off ? disable : enable;
            u64& other = off ? enable : disable;
            if (other & Bit(id)) {
                *error = "optimization '" + std::string(name) + "' is both enabled and disabled";
                return false;
            }
            same |= Bit(id);
        } else if (const GroupInfo* found = FindGroup(token)) {
            if (group && group != found) {
                *error = "more than one optimization group: '" + std::string(group->name) +
                         "' and '" + std::string(found->name) + "'";
                return false;
            }
            group = found;
        } else {
            *error = "unknown optimization or group '" + std::string(token) + "'";
            return false;
        }
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
    }
    if (!group) group = FindGroup("default");
    u64 set = GroupSet(*group).enabled;
    out->enabled = (set | enable) & ~disable;
    return true;
}

// The names, for usage text: "constant-propagation, loop-evaluation, ...".
inline std::string ListNames() {
    std::string names;
    for (const OptimizationInfo& info : OPTIMIZATIONS) {
        if (!names.empty()) names += ", ";
        names += info.name;
    }
    return names;
}

inline std::string ListGroups() {
    std::string names;
    for (const GroupInfo& group : GROUPS) {
        if (!names.empty()) names += ", ";
        names += group.name;
    }
    return names;
}

}  // namespace Optimizations
}  // namespace BWSL
