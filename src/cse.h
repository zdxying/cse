#pragma once
// Umbrella header for the installed core SDK.
//
// Only headers classified as PUBLIC in tests/verify/check_public_api.py may be
// included here. Internal headers (concrete passes, the IR printer and the
// compatibility shims) stay out: they are installed for transitional use, but
// their contents are not part of the stable source-level surface.

#include "analysis/cost_model.h"
#include "analysis/effects.h"
#include "analysis/expansion.h"
#include "analysis/purity.h"
#include "backend/codegen.h"
#include "config/cse_config.h"
#include "driver/file.h"
#include "driver/optimize.h"
#include "frontend/ast.h"
#include "frontend/ast_emit.h"
#include "frontend/diagnostics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/region_extractor.h"
#include "frontend/token.h"
#include "ir/alias_class.h"
#include "ir/dag_node.h"
#include "ir/ir_module.h"
#include "ir/ir_utils.h"
#include "ir/location.h"
#include "ir/opcode.h"
#include "ir/statement.h"
#include "ir/stmt_walk.h"
#include "lower/ir_builder.h"
#include "model/emit_model.h"
#include "passes/pass.h"
#include "passes/pass_manager.h"
#include "passes/pipeline.h"
