#pragma once
#include <string>

#include "ir_module.h"

namespace cse {

// Deterministic, order-sensitive structural dump of a module.
//
// Nodes print as a linear let-table: each distinct node gets a sequential `%N`
// label in depth-first order, and every reference prints that label. A shared
// subexpression is named once, so the dump is O(nodes) instead of expanding the
// DAG. Labels depend only on program shape, operand order and identity fields,
// so equal dumps mean the same program in the same order.
//
// A constant's int/float kind is not printed (`2` and `2.0` dump alike), so an
// idempotence fingerprint cannot distinguish them. `includeMetadata` adds the
// non-identity presentation slots (source spelling, symbolic form, vector
// width) for reading a dump by hand.
std::string dumpModule(const IRModule& module, bool includeMetadata = false);

}  // namespace cse
