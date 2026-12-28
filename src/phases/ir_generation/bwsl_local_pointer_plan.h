#pragma once

#include "bwsl_ir_gen.h"
#include <algorithm>
#include <span>

namespace BWSL::IR {

// A local pointer can change targets without requiring native pointer
// variables in a shader. Track a tag naming a concrete access path, plus
// any indices captured at the point where the address was taken. Slots
// run leaf to root, so a new subscript always goes into slot zero.
struct LocalPointerPlan {
    static constexpr u32 NoParent = 0xFFFFFFFFu;

    struct Path {
        u32 producer;
        u32 parent;
        u32 indices;
        bool capture;
    };

    // Both backends allocate from the stage arena. WGSL additionally checks
    // the available space and reports allocation failure to the caller.
    template<typename T>
    struct List {
        T* data = nullptr;
        u32 count = 0;
        u32 capacity = 0;

        template<typename Allocate>
        bool Push(T value, Allocate allocate) {
            if (count == capacity) {
                const u32 next = capacity ? 2 * capacity : 1;
                T* items = static_cast<T*>(allocate(next, sizeof(T)));
                if (!items) return false;
                if (count) std::copy_n(data, count, items);
                data = items;
                capacity = next;
            }
            data[count++] = value;
            return true;
        }

        std::span<const T> Items() const { return {data, count}; }
    };

    List<Path> paths;
    List<u32>* targets = nullptr;
    u32 registers = 0;

    const Path& operator[](u32 id) const { return paths.data[id]; }

    std::span<const u32> Targets(u32 reg) const {
        return reg < registers ? targets[reg].Items() : std::span<const u32>{};
    }

    u32 IndexCount(u32 reg) const {
        const auto choices = Targets(reg);
        u32 count = 0;
        for (u32 id : choices) {
            const Path& path = paths.data[id];
            if (choices.size() > 1 || path.capture) count = std::max(count, path.indices);
        }
        return count;
    }

    static bool IsIndex(u16 op) { return op == OP_LOCAL_INDEX_PTR || op == OP_STORAGE_INDEX; }

    template<typename Allocate, typename Reachable, typename Pointer>
    bool Build(const IRProgram* ir, Allocate allocate, Reachable reachable, Pointer isPointer) {
        *this = {};
        const u32 limit = std::min(ir->registerCount, RegisterLimit);
        const auto addPath = [&](u32 i, u32 parent) {
            u32 count = parent == NoParent ? 0 : paths.data[parent].indices;
            const u16 op = ir->opcodes[i];
            if (IsIndex(op)) ++count;
            return targets[ir->destinations[i]].Push(paths.count, allocate) &&
                   paths.Push({i, parent, count, op == OP_STORAGE_INDEX}, allocate);
        };

        // Make one path for each root address. Copies carry the same tag.
        // A projection through a pointer extends each possible parent.
        List<u32> edges;
        for (u32 i = 0; i < ir->instructionCount; ++i) {
            const u16 op = ir->opcodes[i];
            const bool copy = op == OP_STORE_REG || op == OP_LOAD_REG;
            if (op != OP_LOCAL_VAR_PTR && op != OP_LOCAL_FIELD_PTR && !IsIndex(op) && !copy) continue;
            const u16 dest = ir->destinations[i], base = ir->GetOperand(i, 0);
            if (dest >= limit || base >= limit || !reachable(i)) continue;
            if (copy && !isPointer(base)) continue;
            if (op == OP_STORAGE_INDEX) {
                const bool local = ir->registerStorageInfo
                    ? (ir->registerStorageInfo[base] & IRProgram::STORAGE_IS_LOCAL_ARRAY) != 0
                    : ir->localArrayCount && std::find(ir->localArrayRegisters,
                          ir->localArrayRegisters + ir->localArrayCount, base) != ir->localArrayRegisters + ir->localArrayCount;
                if (!local) continue;
            }
            if (!targets) {
                targets = static_cast<List<u32>*>(allocate(limit, sizeof(List<u32>)));
                if (!targets) return false;
                std::fill_n(targets, limit, List<u32>{});
                registers = limit;
            }
            if (copy || ((op == OP_LOCAL_FIELD_PTR || op == OP_LOCAL_INDEX_PTR) && isPointer(base))) {
                if (base != dest && !edges.Push(i, allocate)) return false;
            } else if (!addPath(i, NoParent)) {
                return false;
            }
        }

        // A copy across a loop back edge can add new targets to an earlier
        // access. Process only pointer edges until no new path is found.
        for (bool changed = true; changed;) {
            changed = false;
            for (u32 i : edges.Items()) {
                auto& dest = targets[ir->destinations[i]];
                const bool copy = ir->opcodes[i] == OP_STORE_REG || ir->opcodes[i] == OP_LOAD_REG;
                for (u32 source : Targets(ir->GetOperand(i, 0))) {
                    const auto choices = dest.Items();
                    if (copy) {
                        if (std::find(choices.begin(), choices.end(), source) != choices.end()) continue;
                        if (!dest.Push(source, allocate)) return false;
                        if (paths.data[source].indices) paths.data[source].capture = true;
                    } else {
                        if (std::any_of(choices.begin(), choices.end(), [&](u32 t) {
                            return paths.data[t].producer == i && paths.data[t].parent == source;
                        })) continue;
                        if (!addPath(i, source)) return false;
                    }
                    changed = true;
                }
            }
        }

        // Capture every subscript contributing to a copied address. Direct
        // accesses without a snapshot keep their ordinary access chains.
        for (u32 i = paths.count; i != 0; --i) {
            const Path& path = paths.data[i - 1];
            if (path.capture && path.parent != NoParent && paths.data[path.parent].indices)
                paths.data[path.parent].capture = true;
        }
        for (u32 i = 0; i < paths.count; ++i) {
            Path& path = paths.data[i];
            if (path.parent != NoParent && paths.data[path.parent].capture) path.capture = true;
        }
        return true;
    }
};

} // namespace BWSL::IR
