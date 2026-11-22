#pragma once
#include <cstddef>

namespace cse {

class IRModule;

// Upper bounds for one optimized module (one function or struct method). The
// distinct-node count is not enough: a shared DAG can reach 2^k emitted
// references with O(k) nodes, and the recursive walks/codegen pay per
// reference. `maxExprDepth` bounds the longest DAG path (the stack depth of the
// remaining recursive walks and of codegen); `maxStatements` bounds unrolled
// bodies; `maxNodes` bounds the reachable DAG.
//
// The limits are deliberately generous: ordinary fixtures and the FreeLB
// kernels are far below them. Exceeding one means the region is passed through
// unchanged, not that it is miscompiled.
struct ExpansionBudget {
  std::size_t maxEmittedRefs = 65536;
  std::size_t maxExprDepth = 4096;
  std::size_t maxStatements = 65536;
  std::size_t maxNodes = 262144;
};

// Estimate of one module's expansion. `emittedRefs` and `maxExprDepth` stop at
// the corresponding limit + 1; `statements` and `nodes` are counted directly.
struct ExpansionStats {
  std::size_t emittedRefs = 0;
  std::size_t maxExprDepth = 0;
  std::size_t statements = 0;
  std::size_t nodes = 0;
  bool exceeded = false;
};

// O(V+E), iterative. `emittedRefs` is the expanded reference count: every
// expression slot contributes one reference to its root and each parent
// reference propagates to its operands (the same multiplicity the cost model
// charges), so a shared node used twice counts twice.
ExpansionStats measureExpansion(const IRModule& module,
                                const ExpansionBudget& budget);

}  // namespace cse
