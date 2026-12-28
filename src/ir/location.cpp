#include "location.h"

#include <cctype>
#include <limits>
#include <vector>

#include "stmt_walk.h"

namespace cse {

// ===== Alias classes =====

namespace {

// The type spellings that name builtin value types. Exact token matching is
// deliberate: substring matching classified `interval` and `intensity` as
// integer because they contain "int", which let the zero identities substitute
// an integer constant for a floating (or user-defined) expression.
bool isValueTypeToken(const std::string& token) {
  static const char* kValueTypes[] = {
      // cv/declaration specifiers: they do not name an object
      "const",   "volatile", "static",    "inline",  "register",
      "mutable", "constexpr", "typename", "struct",  "class",
      "enum",    "signed",   "unsigned",  "long",    "short",
      // scalar value types
      "void",    "bool",     "char",      "int",     "float",
      "double",  "auto",     "wchar_t",   "char8_t", "char16_t",
      "char32_t", "size_t",  "ptrdiff_t", "intptr_t", "uintptr_t",
      "int8_t",  "int16_t",  "int32_t",   "int64_t", "uint8_t",
      "uint16_t", "uint32_t", "uint64_t"};
  for (const char* t : kValueTypes)
    if (token == t) return true;
  return false;
}

// Identifier tokens of a type spelling, case-sensitive. `std::size_t` yields
// `std`/`size_t`; a qualified user type yields its namespace and name, both
// unknown, which is the conservative answer. Case folding would make `T`,
// `Double` or `Float` match builtins they are not, so it is deliberately absent.
std::vector<std::string> typeTokens(const std::string& type) {
  std::vector<std::string> tokens;
  std::string cur;
  for (char ch : type) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (std::isalnum(uc) || ch == '_') {
      cur.push_back(static_cast<char>(uc));
    } else if (!cur.empty()) {
      tokens.push_back(cur);
      cur.clear();
    }
  }
  if (!cur.empty()) tokens.push_back(cur);
  return tokens;
}

}  // namespace

AliasClass classifyDeclaredType(const std::string& type) {
  if (type.find('&') != std::string::npos) return AliasClass::Reference;
  if (type.find('*') != std::string::npos) return AliasClass::Pointer;
  if (type.find('[') != std::string::npos) return AliasClass::Array;
  // A template-id may be an alias template (`R<double>` can denote `double&`),
  // so its spelling proves nothing. Stay conservative.
  if (type.find('<') != std::string::npos) return AliasClass::Unknown;
  const std::vector<std::string> tokens = typeTokens(type);
  if (tokens.empty()) return AliasClass::Unknown;
  bool sawValueType = false;
  for (const std::string& token : tokens) {
    if (token == "std" || token == "::") continue;  // qualifier, not a type
    if (!isValueTypeToken(token)) return AliasClass::Unknown;
    sawValueType = true;
  }
  return sawValueType ? AliasClass::PrivateLocal : AliasClass::Unknown;
}

std::string declaredValueType(const std::string& type) {
  if (type.find('<') != std::string::npos ||
      type.find('*') != std::string::npos ||
      type.find('[') != std::string::npos)
    return {};
  static const char* kSkip[] = {"const",  "volatile", "static", "inline",
                                "constexpr", "register", "mutable", "typename",
                                "struct", "class", "enum"};
  std::string out;
  auto appendWord = [&](const std::string& word) {
    if (!out.empty() && out.back() != ':' && out.back() != ' ')
      out.push_back(' ');
    out += word;
  };
  for (size_t i = 0; i < type.size();) {
    const unsigned char ch = static_cast<unsigned char>(type[i]);
    if (std::isalpha(ch) || ch == '_') {
      size_t j = i + 1;
      while (j < type.size()) {
        const unsigned char c = static_cast<unsigned char>(type[j]);
        if (!std::isalnum(c) && c != '_') break;
        ++j;
      }
      const std::string word = type.substr(i, j - i);
      bool skip = false;
      for (const char* s : kSkip)
        if (word == s) { skip = true; break; }
      if (!skip) appendWord(word);
      i = j;
      continue;
    }
    if (ch == '&' || std::isspace(ch)) {
      ++i;
      continue;
    }
    if (ch == ':' && i + 1 < type.size() && type[i + 1] == ':') {
      out += "::";
      i += 2;
      continue;
    }
    return {};
  }
  return out;
}

bool isAliasableClass(AliasClass c) {
  switch (c) {
    case AliasClass::Reference:
    case AliasClass::Pointer:
    case AliasClass::Array:
    case AliasClass::Global:
    case AliasClass::Unknown:
      return true;
    case AliasClass::PrivateLocal:
    case AliasClass::NoAlias:
      return false;
  }
  return true;  // a new class defaults to the conservative answer
}

// ===== Location =====

bool operator==(const Location& a, const Location& b) {
  return a.root == b.root && a.access == b.access && a.unknown == b.unknown;
}

bool mayAlias(const Location& a, const Location& b) {
  if (a.unknown || b.unknown) return true;
  // A location with no nameable root (a call result, say) cannot be shown
  // disjoint from anything.
  if (a.root.empty() || b.root.empty()) return true;
  // Any two accesses within one root reach the same base storage. Distinct
  // roots are disjoint here: reference-referent edges have already been folded
  // into the set (AliasInfo::closeWrites), so a write through a reference also
  // names the root it refers to.
  return a.root == b.root;
}

void LocationSet::add(const Location& loc) {
  if (loc.unknown) {
    _anything = true;
    return;
  }
  for (const auto& l : _items)
    if (l == loc) return;
  _items.push_back(loc);
}

void LocationSet::addRoot(const std::string& root, AccessKind access) {
  if (root.empty()) return;
  Location loc;
  loc.root = root;
  loc.access = access;
  add(loc);
}

bool LocationSet::containsRoot(const std::string& root) const {
  if (root.empty()) return false;
  for (const auto& l : _items)
    if (l.root == root) return true;
  return false;
}

bool LocationSet::aliasesName(const std::string& name) const {
  if (_anything) return true;
  if (name.empty()) return false;
  Location loc;
  loc.root = name;
  for (const auto& l : _items)
    if (mayAlias(l, loc)) return true;
  return false;
}

// ===== Root extraction =====

std::string locationRoot(DAGNode* n) {
  // Only descend through nodes whose operands[0] is the *storage base* of an
  // lvalue. A Ternary's operands[0] is its condition and a Call's is the
  // callee, so walking them blindly recorded a write to the condition variable
  // and missed the real store: `(c ? s : s).x = 5.0` was recorded as a write of
  // `c`, leaving `s` free for value propagation to read across the store.
  // An unnameable base returns "" (the caller turns that into a wildcard).
  while (n) {
    if (n->kind == NodeKind::Variable) return n->name;
    switch (n->kind) {
      case NodeKind::ArrayAccess:
      case NodeKind::MemberAccess:
      case NodeKind::ArrowAccess:
      case NodeKind::Cast:
        if (n->operands.empty()) return "";
        n = n->operands[0];
        break;
      default:
        return "";
    }
  }
  return "";
}

Location locationOf(DAGNode* n) {
  Location loc;
  loc.root = locationRoot(n);
  // A store through a base we cannot name may reach any object (a call result,
  // a conditional lvalue). Treat it as the wildcard rather than dropping the
  // write: dropping it is what let ValueProp hoist a load across the store.
  if (loc.root.empty()) loc.unknown = true;
  if (n) {
    switch (n->kind) {
      case NodeKind::ArrayAccess: loc.access = AccessKind::Indexed; break;
      case NodeKind::MemberAccess: loc.access = AccessKind::Member; break;
      case NodeKind::ArrowAccess: loc.access = AccessKind::Arrow; break;
      default: break;
    }
  }
  return loc;
}

// ===== Read collection =====

// The collectors are iterative with a per-call visited set: the IR is a DAG,
// and a shared operand chain (`w_k = w_{k-1}+w_{k-1}`) would otherwise be walked
// once per occurrence -- exponential time -- or overflow the stack on a deep
// chain. Reads and writes are set-valued, so visiting a node twice adds
// nothing.
void collectReadNames(DAGNode* root, std::unordered_set<std::string>& out) {
  if (!root) return;
  std::vector<DAGNode*> stack{root};
  std::unordered_set<DAGNode*> visited;
  while (!stack.empty()) {
    DAGNode* e = stack.back();
    stack.pop_back();
    if (!visited.insert(e).second) continue;
    if (e->kind == NodeKind::Variable && !e->name.empty()) out.insert(e->name);
    for (auto* op : e->operands) stack.push_back(op);
  }
}

void collectStableReadNames(DAGNode* root, std::unordered_set<std::string>& out) {
  if (!root) return;
  std::vector<DAGNode*> stack{root};
  std::unordered_set<DAGNode*> visited;
  while (!stack.empty()) {
    DAGNode* e = stack.back();
    stack.pop_back();
    if (!visited.insert(e).second) continue;
    if (e->kind == NodeKind::Variable && !e->name.empty()) out.insert(e->name);
    for (size_t i = 0; i < e->operands.size(); ++i) {
      // A bare variable callee is a function name, not storage; a compound
      // callee (c.getOmega(), p->f()) still reads its receiver, so revisit it
      // to keep that dependency.
      if (e->kind == NodeKind::Call && i == 0) {
        DAGNode* callee = e->operands[0];
        if (callee && callee->kind != NodeKind::Variable) stack.push_back(callee);
        continue;
      }
      stack.push_back(e->operands[i]);
    }
  }
}

void collectReadNames(StmtIR* stmt, std::unordered_set<std::string>& out) {
  forEachExprDeep(stmt, [&](DAGNode*& e) { collectReadNames(e, out); });
}

// Occurrence counting is *multiplicity*, not a set: a node shared twice under
// the root is read twice. Walk the DAG once in post-order, then propagate each
// parent's multiplicity to its operands in reverse post-order. Saturating at
// INT_MAX keeps a pathological shared DAG from overflowing; the exact count is
// only used to decide whether a name is read at all and to subtract inside/outer
// use counts.
void countReadNames(DAGNode* root, std::unordered_map<std::string, int>& out) {
  if (!root) return;
  std::vector<DAGNode*> post;
  std::unordered_set<DAGNode*> visited;
  std::unordered_map<DAGNode*, std::size_t> nextOperand;
  std::vector<DAGNode*> stack{root};
  visited.insert(root);
  while (!stack.empty()) {
    DAGNode* n = stack.back();
    std::size_t& i = nextOperand[n];
    if (i < n->operands.size()) {
      DAGNode* child = n->operands[i++];
      if (visited.insert(child).second) stack.push_back(child);
    } else {
      post.push_back(n);
      stack.pop_back();
    }
  }

  const int kMax = std::numeric_limits<int>::max();
  std::unordered_map<DAGNode*, int> mult;
  mult[root] = 1;
  for (auto it = post.rbegin(); it != post.rend(); ++it) {
    DAGNode* n = *it;
    auto m = mult.find(n);
    if (m == mult.end() || m->second == 0) continue;
    const int count = m->second;
    if (n->kind == NodeKind::Variable && !n->name.empty()) {
      int& c = out[n->name];
      c = (count > kMax - c) ? kMax : c + count;
    }
    for (DAGNode* op : n->operands) {
      int& v = mult[op];
      v = (count > kMax - v) ? kMax : v + count;
    }
  }
}

std::unordered_map<std::string, int> countReadNames(StmtIR* root) {
  std::unordered_map<std::string, int> counts;
  forEachExprDeep(root, [&](DAGNode*& e) { countReadNames(e, counts); });
  return counts;
}

void collectMentionedNames(StmtIR* stmt, std::unordered_set<std::string>& out) {
  if (!stmt) return;
  switch (stmt->kind) {
    case StmtIRKind::Block:
      for (auto& s : static_cast<BlockIR*>(stmt)->stmts)
        collectMentionedNames(s.get(), out);
      break;
    case StmtIRKind::ForLoop: {
      auto* f = static_cast<ForLoopIR*>(stmt);
      collectMentionedNames(f->init.get(), out);
      collectReadNames(f->cond, out);
      collectReadNames(f->update, out);
      collectReadNames(f->updateRhs, out);
      collectMentionedNames(f->body.get(), out);
      break;
    }
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<IfElseIR*>(stmt);
      collectReadNames(ie->cond, out);
      collectMentionedNames(ie->thenBranch.get(), out);
      collectMentionedNames(ie->elseBranch.get(), out);
      break;
    }
    case StmtIRKind::ExprStmt:
      collectReadNames(static_cast<ExprStmtIR*>(stmt)->expr, out);
      break;
    case StmtIRKind::Assign: {
      auto* a = static_cast<AssignIR*>(stmt);
      if (!a->target.empty()) out.insert(a->target);
      collectReadNames(a->targetExpr, out);
      collectReadNames(a->value, out);
      break;
    }
    case StmtIRKind::VarDecl: {
      auto* d = static_cast<VarDeclIR*>(stmt);
      if (!d->name.empty()) out.insert(d->name);
      collectReadNames(d->init, out);
      break;
    }
    case StmtIRKind::Return:
      collectReadNames(static_cast<ReturnIR*>(stmt)->value, out);
      break;
  }
}

// ===== Write collection =====

void collectWriteLocations(DAGNode* root, LocationSet& out) {
  if (!root) return;
  std::vector<DAGNode*> stack{root};
  std::unordered_set<DAGNode*> visited;
  while (!stack.empty()) {
    DAGNode* e = stack.back();
    stack.pop_back();
    if (!visited.insert(e).second) continue;
    if (e->kind == NodeKind::Call && !e->pure) out.addUnknown();
    if (isIncDec(e) && !e->operands.empty()) {
      const std::string root = locationRoot(e->operands[0]);
      if (root.empty()) out.addUnknown();
      else out.addRoot(root);
    } else if (e->kind == NodeKind::BinaryOp && e->op == OpCode::Assign &&
               e->operands.size() == 2) {
      const std::string root = locationRoot(e->operands[0]);
      if (root.empty()) out.addUnknown();
      else out.addRoot(root);
    }
    for (auto* op : e->operands) stack.push_back(op);
  }
}

void collectWriteLocations(StmtIR* stmt, LocationSet& out) {
  if (!stmt) return;

  // The slots this statement owns. Scanning them (rather than enumerating
  // statement kinds) is what keeps a write inside a declaration initializer --
  // `double z = ++y;` -- visible.
  forEachExpr(stmt, [&](DAGNode*& e) { collectWriteLocations(e, out); });

  switch (stmt->kind) {
    case StmtIRKind::Block: {
      auto* b = static_cast<BlockIR*>(stmt);
      for (auto& s : b->stmts) collectWriteLocations(s.get(), out);
      break;
    }
    case StmtIRKind::ForLoop: {
      auto* f = static_cast<ForLoopIR*>(stmt);
      collectWriteLocations(f->init.get(), out);
      collectWriteLocations(f->body.get(), out);
      // A `for` update the builder normalized out of the expression tree is
      // not a normal expression slot: `i++` becomes `updateOp` plus the lvalue
      // operand, and `i += k` adds `updateRhs`. Record the *location* of that
      // lvalue, not just a bare variable name -- `a[i]++` / `s.f++` used to
      // contribute no write at all, so a pass that shares a load across the
      // loop reused the pre-loop value.
      if (f->updateOp != OpCode::None && f->update)
        out.add(locationOf(f->update));
      break;
    }
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<IfElseIR*>(stmt);
      collectWriteLocations(ie->thenBranch.get(), out);
      collectWriteLocations(ie->elseBranch.get(), out);
      break;
    }
    case StmtIRKind::Assign: {
      auto* a = static_cast<AssignIR*>(stmt);
      // The lvalue of a structured store is written, not evaluated; only its
      // root is recorded (some other pointer may alias the same object).
      if (a->targetExpr) {
        out.add(locationOf(a->targetExpr));
      } else if (!a->target.empty()) {
        out.addRoot(a->target);
      }
      break;
    }
    default:  // partial: only statement kinds that can write are listed
      break;
  }
}

// ===== AliasInfo =====

AliasInfo AliasInfo::build(const StmtIR* body, const FuncSignature* sig,
                           bool crossAliasable) {
  AliasInfo info;
  info._crossAliasable = crossAliasable;
  if (sig) {
    for (const auto& p : sig->params) {
      if (p.name.empty()) continue;
      info._declaredRoots.insert(p.name);
      if (isAliasableClass(p.aliasClass)) {
        info._aliasableRoots.insert(p.name);
        info._paramRoots.insert(p.name);
      }
    }
  }
  info.scan(body);
  return info;
}

void AliasInfo::recordRefDecl(const VarDeclIR* decl) {
  if (!decl || decl->name.empty()) return;
  // Reference is certain; Unknown may be a reference reached through an
  // unseen typedef, so it gets the same edge (conservative for a value copy).
  if (decl->aliasClass != AliasClass::Reference &&
      decl->aliasClass != AliasClass::Unknown)
    return;
  std::string root = locationRoot(decl->init);
  if (root.empty() || root == decl->name)
    _unknownReferent.insert(decl->name);
  else
    _referentOf[decl->name] = root;
}

void AliasInfo::scan(const StmtIR* stmt) {
  if (!stmt) return;
  switch (stmt->kind) {
    case StmtIRKind::Block: {
      auto* block = static_cast<const BlockIR*>(stmt);
      for (const auto& sub : block->stmts) scan(sub.get());
      break;
    }
    case StmtIRKind::ForLoop: {
      auto* f = static_cast<const ForLoopIR*>(stmt);
      scan(f->init.get());
      scan(f->body.get());
      break;
    }
    case StmtIRKind::IfElse: {
      auto* ie = static_cast<const IfElseIR*>(stmt);
      scan(ie->thenBranch.get());
      scan(ie->elseBranch.get());
      break;
    }
    case StmtIRKind::VarDecl: {
      const auto* decl = static_cast<const VarDeclIR*>(stmt);
      // A reference declaration anywhere -- a `for`-init as well as a block --
      // introduces an alias edge. Only the Block case used to be handled, so a
      // `for (double& r = x; ...)` was never recorded and a write through `r`
      // did not invalidate `x`.
      recordRefDecl(decl);
      // Recorded regardless of `noAlias`: a local pointer/array/unknown root
      // stays aliasable, because the function itself can make the alias
      // (`double* q = p;`, `double* q = arr;`). The licence covers parameters
      // only.
      if (!decl->name.empty()) {
        _declaredRoots.insert(decl->name);
        if (isAliasableClass(decl->aliasClass))
          _aliasableRoots.insert(decl->name);
      }
      break;
    }
    default:  // partial: only kinds that can introduce an alias edge are listed
      break;
  }
}

void AliasInfo::closeWrites(LocationSet& written) const {
  if (written.anything()) return;

  std::unordered_set<std::string> seen;
  std::vector<std::string> work;
  for (const auto& l : written.items())
    if (!l.root.empty() && seen.insert(l.root).second) work.push_back(l.root);

  for (size_t i = 0; i < work.size(); ++i) {
    const std::string& r = work[i];
    auto it = _referentOf.find(r);
    if (it != _referentOf.end()) {
      const std::string& target = it->second;
      if (seen.insert(target).second) work.push_back(target);
      written.addRoot(target);
    } else if (_unknownReferent.count(r)) {
      written.addUnknown();
      return;
    }
  }
}

LocationSet AliasInfo::writtenBy(StmtIR* stmt) const {
  LocationSet written;
  collectWriteLocations(stmt, written);
  closeWrites(written);
  return written;
}

bool AliasInfo::isAliasedReferent(const std::string& name) const {
  if (name.empty()) return false;
  for (const auto& [ref, referent] : _referentOf)
    if (referent == name) return true;
  return false;
}

void AliasInfo::notePrivateRoot(const std::string& name) {
  if (name.empty()) return;
  _declaredRoots.insert(name);
  _aliasableRoots.erase(name);
}

bool AliasInfo::isAliasableRoot(const std::string& name) const {
  if (name.empty()) return false;
  if (_aliasableRoots.count(name)) return true;
  if (_declaredRoots.count(name)) return false;
  // A name this body neither declares nor receives as a parameter names storage
  // outside the region (a global). A reference or pointer root may reach it, so
  // it counts as aliasable -- the conservative answer is the safe one.
  return true;
}

bool AliasInfo::writeAffectsRead(const LocationSet& written,
                                 const std::string& name) const {
  if (name.empty()) return false;
  // Close the read over reference edges: reading `s3` observes `b` when
  // `s3 -> r2 -> b`. `written` is already referent-closed (writtenBy), so the
  // two sides now name storage the same way and `aliasesName` can match.
  bool anyAliasableWrite = false;
  bool anyNonParamAliasableWrite = false;
  for (const auto& l : written.items()) {
    if (!isAliasableRoot(l.root)) continue;
    anyAliasableWrite = true;
    if (!isParamRoot(l.root)) anyNonParamAliasableWrite = true;
  }
  std::unordered_set<std::string> seen{name};
  std::vector<std::string> work{name};
  for (size_t i = 0; i < work.size(); ++i) {
    const std::string& r = work[i];
    // A read through a reference whose referent is not a name observes
    // arbitrary storage, so any write may affect it.
    if (_unknownReferent.count(r) && !written.empty()) return true;
    if (written.aliasesName(r)) return true;
    // Cross-root interference. Two aliasable roots may denote the same object.
    // `noAlias` licenses separating only distinct *parameters*: a local
    // pointer/array the function creates (`double* q = p;`) or a global whose
    // address the caller passed can still reach a parameter. So a write to a
    // non-parameter aliasable root affects any aliasable read, and a write to
    // any aliasable root affects a non-parameter read. Without `noAlias`,
    // distinct parameters interfere too (`f(x, x)` binds two parameters to one
    // object).
    if (isAliasableRoot(r)) {
      if (!isParamRoot(r) && anyAliasableWrite) return true;
      if (isParamRoot(r) && anyNonParamAliasableWrite) return true;
      if (isParamRoot(r) && _crossAliasable && anyAliasableWrite) return true;
    }
    auto it = _referentOf.find(r);
    if (it != _referentOf.end() && seen.insert(it->second).second)
      work.push_back(it->second);
  }
  return false;
}

}  // namespace cse
