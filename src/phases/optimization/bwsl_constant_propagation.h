#pragma once

#include "core/bwsl_optimizations.h"
#include "phases/control_flow/bwsl_cfg.h"
#include "phases/ir_generation/bwsl_ir_gen.h"

namespace BWSL {
namespace Optimization {

struct ConstantError {
    u32 sourceNode = 0xFFFFFFFF;
    const char* message = nullptr;
};

// Sparse conditional constant propagation (Wegman & Zadeck) over the IR
// after SSA. It folds instructions whose operands are constant, scalars,
// vectors and matrices alike, intrinsics included, and tracks the constant
// components of a vector or matrix that isn't one as a whole, so reading
// such a component folds too. It resolves phis from the edges that can
// actually run, and makes branch conditions constant where they are. A loop whose inputs are all constant and that has no side
// effects is run at compile time, so code after it sees its results. Uses
// of a constant scalar register are replaced by the constant, a constant
// vector is built from constants, and the value instructions and phis
// nothing reads any more are removed.
//
// Block layout is left alone: a branch or switch with a constant condition
// stays one, and the backends emit only the edge it takes. A loop that runs
// at most once, though, becomes plain jumps: its blocks lose their loop and
// selection annotations, and the CFG's edges are updated to match.
// `cfg` is null for straight-line stages, which skip CFG and SSA. Those,
// and single-block stages, get one forward walk instead, since a register
// there can be assigned more than once.
//
// `optimizations` turns parts off (see core/bwsl_optimizations.h). Without
// CONSTANT_PROPAGATION we still resolve required constant texture operands
// and run expression numbering. A diagnostic names the original call.
ConstantError PropagateConstants(IR::IRBuilder* builder, CFG* cfg,
                                 OptimizationSet optimizations = Optimizations::Default());

}  // namespace Optimization
}  // namespace BWSL
