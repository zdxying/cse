#pragma once
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "../model/emit_model.h"

namespace cse {

class IRModule;
class StmtIR;
class DAGNode;
struct AssignIR;

// Holds optimized IRModules for struct methods (one per method). The struct
// description is owned by value, so a caller's AST may go away first.
struct OptimizedStruct {
  StructEmitInfo def;
  std::vector<std::unique_ptr<IRModule>> methodModules;
};

// Backend: converts optimized IR back to C++ source text.
// Handles operator precedence for parentheses and emits struct definitions.
class CodeGen {
 public:
  std::string generate(IRModule& module,
    const std::vector<StructEmitInfo>& structDefs = {},
    const std::vector<OptimizedStruct>& optStructs = {},
    const std::vector<EmitTemplateParam>& funcTemplateParams = {});

  // Emit only the statements of `module.body` at `indentLevel` indentation.
  // Used by external emitters to wrap an optimized method body.
  std::string generateBody(IRModule& module, int indentLevel = 1);

 private:
  void emitStmt(StmtIR* stmt, int indentLevel);
  // A `for` init clause is a statement printed mid-line, without indentation or
  // a terminator: a declaration (`int i = 0`) or an expression (`i = 0`).
  void emitForInit(StmtIR* stmt);
  // Print an assignment's `target (=|op=) value` with no indent or `;`.
  void emitAssignBody(const AssignIR* assign);
  std::string emitExpr(DAGNode* node);
  std::string makeIndent(int level) const;
  void emitTemplateParams(const std::vector<EmitTemplateParam>& params);

  std::ostringstream _out;
};

}  // namespace cse
