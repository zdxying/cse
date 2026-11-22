#include "parser.h"

#include <cctype>
#include <sstream>

#include "diagnostics.h"

namespace cse {

namespace {

std::string stripStorageSpecifiers(std::string type) {
  for (const std::string w : {"static", "inline", "constexpr"}) {
    size_t p = 0;
    while ((p = type.find(w, p)) != std::string::npos) {
      const bool left =
          p == 0 || !(std::isalnum(static_cast<unsigned char>(type[p - 1])) ||
                      type[p - 1] == '_');
      const size_t end = p + w.size();
      const bool right =
          end == type.size() ||
          !(std::isalnum(static_cast<unsigned char>(type[end])) ||
            type[end] == '_');
      if (left && right) {
        type.erase(p, w.size());
      } else {
        p = end;
      }
    }
  }
  std::string out;
  bool space = false;
  for (const char ch : type) {
    if (ch == ' ') {
      space = !out.empty();
      continue;
    }
    if (space) out += ' ';
    space = false;
    out += ch;
  }
  return out;
}

bool hasWord(const std::string& text, const std::string& word) {
  for (size_t p = text.find(word); p != std::string::npos;
       p = text.find(word, p + word.size())) {
    const bool left =
        p == 0 || !(std::isalnum(static_cast<unsigned char>(text[p - 1])) ||
                    text[p - 1] == '_');
    const size_t end = p + word.size();
    const bool right =
        end == text.size() ||
        !(std::isalnum(static_cast<unsigned char>(text[end])) ||
          text[end] == '_');
    if (left && right) return true;
  }
  return false;
}

// The type spelling to use in a cast that preserves a brace-initializer's
// declared type, or empty when a cast would be ill-formed. Storage specifiers
// are not part of a cast; `auto`, references and arrays cannot be named there.
std::string braceCastType(const std::string& type) {
  const std::string t = stripStorageSpecifiers(type);
  if (t.empty() || hasWord(t, "auto") || t.find('&') != std::string::npos ||
      t.find('[') != std::string::npos)
    return "";
  return t;
}

}  // namespace

Parser::Parser(const std::vector<Token>& tokens, const CSEConfig& config)
    : _config(config), _tokens(tokens) {}

Token Parser::peek() const { return _tokens[_pos]; }

Token Parser::advance() { return _tokens[_pos++]; }

bool Parser::check(TokenType type) const { return peek().type == type; }

bool Parser::match(TokenType type) {
  if (check(type)) {
    advance();
    return true;
  }
  return false;
}

Token Parser::expect(TokenType type) {
  if (check(type)) return advance();
  std::ostringstream oss;
  oss << "expected " << tokenTypeName(type) << " but got "
      << tokenTypeName(peek().type) << " '" << peek().text << "'";
  throw CSEError(
      {"parse", "CSE-PARSE-EXPECT", peek().line, peek().col, oss.str()});
}

SourceLoc Parser::currentLoc() const {
  auto t = peek();
  return {t.line, t.col};
}

bool Parser::isTypeKeyword() const {
  return check(TokenType::Int) || check(TokenType::Double) || check(TokenType::Float) ||
         check(TokenType::Void) || check(TokenType::Unsigned);
}

bool Parser::looksLikeVarDecl() const {
  if (!check(TokenType::Identifier)) return false;
  size_t p = _pos + 1;
  // Qualified name: Identifier (:: Identifier)*
  while (p + 1 < _tokens.size() && _tokens[p].type == TokenType::DoubleColon &&
         _tokens[p + 1].type == TokenType::Identifier) {
    p += 2;
  }
  // Optional template arguments: < ... >
  if (p < _tokens.size() && _tokens[p].type == TokenType::Less) {
    int depth = 0;
    do {
      if (_tokens[p].type == TokenType::Less) depth++;
      else if (_tokens[p].type == TokenType::Greater) depth--;
      p++;
    } while (p < _tokens.size() && depth > 0 &&
             _tokens[p].type != TokenType::Eof);
  }
  // Optional pointer/reference qualifiers.
  while (p < _tokens.size() &&
         (_tokens[p].type == TokenType::Star || _tokens[p].type == TokenType::Amp)) {
    p++;
  }
  return p < _tokens.size() && _tokens[p].type == TokenType::Identifier;
}

std::string Parser::parseType() {
  std::string type;

  // Handle static/const/inline prefixes (skip them for type parsing)
  while (check(TokenType::Static) || check(TokenType::Const) || check(TokenType::Inline)) {
    type += advance().text + " ";
  }

  // Handle typename prefix: typename ProjectType::FloatType
  if (check(TokenType::Typename)) {
    advance();  // consume 'typename'
    type = parseFullType();
    return type;
  }

  if (check(TokenType::Struct)) {
    type += advance().text;
    type += " ";
    type += expect(TokenType::Identifier).text;
  } else if (check(TokenType::Unsigned)) {
    type += advance().text;
    // Handle unsigned int, unsigned float, unsigned double, unsigned char, etc.
    if (isTypeKeyword()) {
      type += " " + advance().text;
    }
  } else if (isTypeKeyword()) {
    type += advance().text;
  } else if (check(TokenType::Class)) {
    type += advance().text;
    type += " ";
    type += expect(TokenType::Identifier).text;
  } else {
    type += advance().text;  // custom type name
  }

  // Handle :: qualified names: std::string, ns::member, etc.
  while (check(TokenType::DoubleColon)) {
    advance();  // consume ::
    type += "::";
    // After :: we expect an identifier or a template-qualified name
    if (check(TokenType::Identifier)) {
      type += advance().text;
    } else if (check(TokenType::Template)) {
      // e.g., ::template_name<...> — rare but handle it
      break;
    } else {
      break;
    }
  }

  // Handle template arguments: vector<T>, map<string, int>, etc.
  if (check(TokenType::Less)) {
    size_t saved = _pos;
    advance();  // consume <
    type += "<";
    int depth = 1;
    while (!check(TokenType::Eof) && depth > 0) {
      if (check(TokenType::Less)) depth++;
      if (check(TokenType::Greater)) depth--;
      if (depth > 0) {
        type += advance().text;
        if (!check(TokenType::Eof) && depth > 0) type += " ";
      }
    }
    if (depth == 0) {
      advance();  // consume >
      type += ">";
    } else {
      // Not a valid template argument list, backtrack
      _pos = saved;
      type = type.substr(0, type.find('<'));
    }
  }

  // Handle pointer/reference qualifiers: double*, int&, T&&, etc.
  while (match(TokenType::Star)) {
    type += "*";
  }
  while (match(TokenType::Amp)) {
    type += "&";
  }
  return type;
}

// Parse a full type including typename prefix and :: qualified names
std::string Parser::parseFullType() {
  std::string type;

  // Optional typename prefix
  if (check(TokenType::Typename)) {
    advance();
    type = "typename ";
  }

  // Base type (identifier or keyword)
  if (isTypeKeyword()) {
    type += advance().text;
  } else if (check(TokenType::Struct)) {
    type += advance().text;
    type += " ";
    type += expect(TokenType::Identifier).text;
  } else if (check(TokenType::Class)) {
    type += advance().text;
    type += " ";
    type += expect(TokenType::Identifier).text;
  } else if (check(TokenType::Identifier)) {
    type += advance().text;
  }

  // :: qualified names
  while (check(TokenType::DoubleColon)) {
    advance();
    type += "::";
    if (check(TokenType::Identifier)) {
      type += advance().text;
    } else {
      break;
    }
  }

  // Template arguments
  if (check(TokenType::Less)) {
    size_t saved = _pos;
    advance();
    type += "<";
    int depth = 1;
    while (!check(TokenType::Eof) && depth > 0) {
      if (check(TokenType::Less)) depth++;
      if (check(TokenType::Greater)) depth--;
      if (depth > 0) {
        type += advance().text;
        if (!check(TokenType::Eof) && depth > 0) type += " ";
      }
    }
    if (depth == 0) {
      advance();
      type += ">";
    } else {
      _pos = saved;
      type = type.substr(0, type.find('<'));
    }
  }

  // Pointer
  while (match(TokenType::Star)) {
    type += "*";
  }

  return type;
}

// ===== Expression parsing =====

std::unique_ptr<Expr> Parser::parseExpr() {
  enterExpr();
  // Nested calls (parentheses, arguments, ternary arms) are covered by the
  // outermost check, which sees the whole tree; checking every level would be
  // quadratic on a deeply nested expression.
  const bool topLevel = (_exprDepth == 1);
  auto e = parseAssignment();
  leaveExpr();
  if (topLevel && e) checkExprDepth(e);
  return e;
}

void Parser::destroyExprTree(std::unique_ptr<Expr>& root) {
  std::vector<std::unique_ptr<Expr>> work;
  if (root) work.push_back(std::move(root));
  while (!work.empty()) {
    std::unique_ptr<Expr> e = std::move(work.back());
    work.pop_back();
    if (e->lhs) work.push_back(std::move(e->lhs));
    if (e->rhs) work.push_back(std::move(e->rhs));
    if (e->operand) work.push_back(std::move(e->operand));
    if (e->base) work.push_back(std::move(e->base));
    if (e->cond) work.push_back(std::move(e->cond));
    if (e->trueExpr) work.push_back(std::move(e->trueExpr));
    if (e->falseExpr) work.push_back(std::move(e->falseExpr));
    for (auto& idx : e->indices) work.push_back(std::move(idx));
    for (auto& arg : e->callArgs) work.push_back(std::move(arg));
    // `e` dies here with no children; its destructor is now O(1).
  }
}

void Parser::checkExprDepth(std::unique_ptr<Expr>& root) {
  struct Item {
    const Expr* expr;
    int depth;
  };
  std::vector<Item> stack{{root.get(), 1}};
  while (!stack.empty()) {
    Item item = stack.back();
    stack.pop_back();
    if (item.depth > kMaxExprDepth) {
      const SourceLoc loc = item.expr->loc;
      // Release the already-built (too deep) tree iteratively first; the
      // recursive destructor would overflow on the same input.
      destroyExprTree(root);
      throw CSEError({"parse", "CSE-PARSE-DEPTH", loc.line, loc.col,
                      "expression nesting exceeds " +
                          std::to_string(kMaxExprDepth) +
                          " levels (the region is too deeply nested to parse)"});
    }
    const int childDepth = item.depth + 1;
    const Expr* direct[] = {item.expr->lhs.get(),   item.expr->rhs.get(),
                            item.expr->operand.get(), item.expr->base.get(),
                            item.expr->cond.get(),  item.expr->trueExpr.get(),
                            item.expr->falseExpr.get()};
    for (const Expr* child : direct)
      if (child) stack.push_back({child, childDepth});
    for (const auto& idx : item.expr->indices)
      if (idx) stack.push_back({idx.get(), childDepth});
    for (const auto& arg : item.expr->callArgs)
      if (arg) stack.push_back({arg.get(), childDepth});
  }
}

void Parser::enterStmt() {
  if (++_stmtDepth > kMaxStmtDepth) {
    const Token& t = peek();
    throw CSEError({"parse", "CSE-PARSE-DEPTH", t.line, t.col,
                    "statement nesting exceeds " +
                        std::to_string(kMaxStmtDepth) +
                        " levels (the region is too deeply nested to parse)"});
  }
}

void Parser::enterExpr() {
  if (++_exprDepth > kMaxExprDepth) {
    const Token& t = peek();
    throw CSEError({"parse", "CSE-PARSE-DEPTH", t.line, t.col,
                    "expression nesting exceeds " +
                        std::to_string(kMaxExprDepth) +
                        " levels (the region is too deeply nested to parse)"});
  }
}

std::unique_ptr<Expr> Parser::parseAssignment() {
  auto lhs = parseTernary();
  if (check(TokenType::Assign) || check(TokenType::PlusAssign) ||
      check(TokenType::MinusAssign) || check(TokenType::StarAssign) ||
      check(TokenType::SlashAssign) || check(TokenType::PercentAssign) ||
      check(TokenType::AmpAssign) || check(TokenType::PipeAssign) ||
      check(TokenType::CaretAssign)) {
    auto op = advance();
    // Each right-recursive assignment adds one nesting level; the entry point
    // (parseExpr) already counted this level once.
    enterExpr();
    auto rhs = parseAssignment();
    leaveExpr();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = (op.type == TokenType::Assign) ? '=' : op.text[0];
    expr->isAssignment = true;
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    return expr;
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseTernary() {
  auto cond = parseOr();
  if (match(TokenType::Question)) {
    auto trueExpr = parseExpr();
    expect(TokenType::Colon);
    // The false arm recurses directly; a 60k-long `a ? b : c ? d : ...` chain
    // would otherwise bypass the expression-depth counter.
    enterExpr();
    auto falseExpr = parseTernary();
    leaveExpr();
    auto expr = std::make_unique<Expr>(ExprKind::Ternary, cond->loc);
    expr->cond = std::move(cond);
    expr->trueExpr = std::move(trueExpr);
    expr->falseExpr = std::move(falseExpr);
    return expr;
  }
  return cond;
}

std::unique_ptr<Expr> Parser::parseOr() {
  auto lhs = parseAnd();
  while (match(TokenType::Or)) {
    auto rhs = parseAnd();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    // Logical OR gets its own op code: it must not be confused with a bitwise
    // `|` when the tree is printed back out.
    expr->op = 'O';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseAnd() {
  auto lhs = parseBitOr();
  while (match(TokenType::And)) {
    auto rhs = parseBitOr();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    // Logical AND gets its own op code (see parseOr).
    expr->op = 'A';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

// Bitwise levels, in C++ precedence order (loosest first): `|` then `^` then
// `&`. They sit between logical AND and equality, so `a & b == c` is
// `a & (b == c)` and `a | b & c` is `a | (b & c)`, exactly as C++ reads them.
std::unique_ptr<Expr> Parser::parseBitOr() {
  auto lhs = parseBitXor();
  while (match(TokenType::Pipe)) {
    auto rhs = parseBitXor();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = '|';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseBitXor() {
  auto lhs = parseBitAnd();
  while (match(TokenType::Caret)) {
    auto rhs = parseBitAnd();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = '^';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseBitAnd() {
  auto lhs = parseEquality();
  while (match(TokenType::Amp)) {
    auto rhs = parseEquality();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = '&';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseEquality() {
  auto lhs = parseComparison();
  while (check(TokenType::Equal) || check(TokenType::NotEqual)) {
    auto op = advance();
    auto rhs = parseComparison();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = (op.type == TokenType::Equal) ? 'e' : 'n';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseShift() {
  auto lhs = parseAddSub();
  // `<<` / `>>` are recognized as two *adjacent* `<` / `>` tokens rather than
  // lexicalized as one token. That is deliberate: `latset::c<D3Q19<double>>(k)`
  // closes two template argument lists with `>>`, and a single `>>` token would
  // make the template lookahead (which counts `<`/`>` depth) miscount and fall
  // back to a comparison -- regressing the flagship fixtures. Detecting the
  // adjacency here keeps the template path token-for-token identical to before.
  for (;;) {
    if (!check(TokenType::Less) && !check(TokenType::Greater)) break;
    // The two signs must be consecutive tokens: in `a < b` the operand sits
    // between them, so that is a comparison, not a shift. The parser sees no
    // comment tokens, so a comment cannot split a shift's two signs.
    size_t next = _pos + 1;
    if (next >= _tokens.size() || _tokens[next].type != peek().type) break;
    const bool left = peek().type == TokenType::Less;
    advance();
    advance();
    auto rhs = parseAddSub();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = left ? 'L' : 'R';
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseComparison() {
  auto lhs = parseShift();
  while (check(TokenType::Less) || check(TokenType::Greater) ||
         check(TokenType::LessEqual) || check(TokenType::GreaterEqual)) {
    auto op = advance();
    auto rhs = parseShift();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    switch (op.type) {
      case TokenType::Less: expr->op = '<'; break;
      case TokenType::Greater: expr->op = '>'; break;
      case TokenType::LessEqual: expr->op = 'l'; break;
      case TokenType::GreaterEqual: expr->op = 'g'; break;
      default: expr->op = op.text[0]; break;
    }
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseAddSub() {
  auto lhs = parseMulDiv();
  while (check(TokenType::Plus) || check(TokenType::Minus)) {
    auto op = advance();
    auto rhs = parseMulDiv();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = op.text[0];
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseMulDiv() {
  auto lhs = parseUnary();
  while (check(TokenType::Star) || check(TokenType::Slash) || check(TokenType::Percent)) {
    auto op = advance();
    auto rhs = parseUnary();
    auto expr = std::make_unique<Expr>(ExprKind::BinaryOp, lhs->loc);
    expr->op = op.text[0];
    expr->lhs = std::move(lhs);
    expr->rhs = std::move(rhs);
    lhs = std::move(expr);
  }
  return lhs;
}

std::unique_ptr<Expr> Parser::parseUnary() { return parseUnaryImpl(); }

std::unique_ptr<Expr> Parser::parseUnaryImpl() {
  // `++x` / `--x`: one token, because the lexer merged the two characters.
  // `name` records the spelling and `op` the character whose semantics it is
  // confused with, which is what lets the IR keep the two apart.
  if (check(TokenType::PlusPlus) || check(TokenType::MinusMinus)) {
    auto op = advance();
    enterExpr();
    auto operand = parseUnary();
    leaveExpr();
    auto expr = std::make_unique<Expr>(ExprKind::UnaryOp, currentLoc());
    expr->op = (op.type == TokenType::PlusPlus) ? '+' : '-';
    expr->name = op.text;  // "++" / "--"
    expr->operand = std::move(operand);
    return expr;
  }
  // `-x`, `!x`, `+x`, `~x`.
  if (check(TokenType::Minus) || check(TokenType::Not) ||
      check(TokenType::Plus) || check(TokenType::Tilde)) {
    auto op = advance();
    enterExpr();
    auto operand = parseUnary();
    leaveExpr();
    auto expr = std::make_unique<Expr>(ExprKind::UnaryOp, currentLoc());
    expr->op = op.text[0];
    expr->operand = std::move(operand);
    return expr;
  }
  // `*p` (dereference). The IR already models pointer loads as an
  // ArrayAccess on the pointer (`p[i]`), so `*p` is lowered to `p[0]` here:
  // same node kind, same write-set/alias machinery, same code emission. This is
  // why a pointer-style kernel body (`*p = *q + 1.0;`) used to make the whole
  // region unparseable.
  //
  // Unary `&x` is deliberately *not* accepted: it produces a pointer value, and
  // the IR has no pointer-typed value to hang it on (see the note on
  // isReadOnlyRoot in ir_builder.h). Such a region keeps reporting
  // skipped-unreadable rather than being mis-modeled.
  if (check(TokenType::Star)) {
    advance();
    auto operand = parseUnary();
    auto access = std::make_unique<Expr>(ExprKind::ArrayAccess, currentLoc());
    access->base = std::move(operand);
    auto zero = std::make_unique<Expr>(ExprKind::Number, currentLoc());
    zero->numVal = 0;
    zero->numText = "0";
    access->indices.push_back(std::move(zero));
    return access;
  }
  // Cast: (type)expr
  if (check(TokenType::LParen)) {
    size_t saved = _pos;
    advance();  // (
    if (check(TokenType::Int) || check(TokenType::Double) || check(TokenType::Float)) {
      auto typeTok = advance();
      if (match(TokenType::RParen)) {
        auto operand = parseUnary();
        auto expr = std::make_unique<Expr>(ExprKind::Cast, currentLoc());
        expr->castType = typeTok.text;
        expr->operand = std::move(operand);
        return expr;
      }
    }
    _pos = saved;  // backtrack
  }
  return parsePostfix();
}

std::unique_ptr<Expr> Parser::parsePostfix() {
  auto expr = parsePrimary();
  while (true) {
    // Postfix `x++` / `x--`. This is where the most common C++ loop update
    // (`for (...; i++)`) arrives, and there was no rule for it at all: the
    // parser reported "unexpected token '+'" and the driver aborted.
    if (check(TokenType::PlusPlus) || check(TokenType::MinusMinus)) {
      auto op = advance();
      auto post = std::make_unique<Expr>(ExprKind::PostfixOp, expr->loc);
      post->op = (op.type == TokenType::PlusPlus) ? '+' : '-';
      post->name = op.text;  // "++" / "--"
      post->operand = std::move(expr);
      expr = std::move(post);
      continue;
    }
    if (match(TokenType::LBrack)) {
      auto idx = parseExpr();
      expect(TokenType::RBrack);
      auto arr = std::make_unique<Expr>(ExprKind::ArrayAccess, expr->loc);
      arr->base = std::move(expr);
      arr->indices.push_back(std::move(idx));
      expr = std::move(arr);
    } else if (match(TokenType::Dot)) {
      // `x.template f<...>()`: consume the `template` disambiguator and keep
      // the template arguments as part of the member name so the call can be
      // emitted verbatim.
      bool viaTemplate = false;
      if (match(TokenType::Template)) viaTemplate = true;
      auto member = expect(TokenType::Identifier);
      std::string memberName = viaTemplate ? ("template " + member.text) : member.text;
      if (viaTemplate && check(TokenType::Less)) {
        advance();  // <
        memberName += "<";
        int depth = 1;
        while (!check(TokenType::Eof) && depth > 0) {
          if (check(TokenType::Less)) depth++;
          if (check(TokenType::Greater)) depth--;
          if (depth > 0) {
            memberName += advance().text;
            memberName += " ";  // keep `typename ProjectType` etc. separated
          } else {
            advance();  // >
          }
        }
        while (!memberName.empty() && memberName.back() == ' ') {
          memberName.pop_back();
        }
        memberName += ">";
      }
      auto acc = std::make_unique<Expr>(ExprKind::MemberAccess, expr->loc);
      acc->base = std::move(expr);
      acc->memberName = memberName;
      expr = std::move(acc);
    } else if (match(TokenType::Arrow)) {
      auto member = expect(TokenType::Identifier);
      auto acc = std::make_unique<Expr>(ExprKind::ArrowAccess, expr->loc);
      acc->base = std::move(expr);
      acc->memberName = member.text;
      expr = std::move(acc);
    } else if (match(TokenType::LParen)) {
      auto call = std::make_unique<Expr>(ExprKind::Call, expr->loc);
      call->base = std::move(expr);
      if (!check(TokenType::RParen)) {
        do {
          call->callArgs.push_back(parseExpr());
        } while (match(TokenType::Comma));
      }
      expect(TokenType::RParen);
      expr = std::move(call);
    } else {
      break;
    }
  }
  return expr;
}

// A token that cannot occur inside a template-argument list. Encountering one
// before the list closes proves the `<` was the less-than operator.
static bool cannotStartTemplateArg(TokenType t) {
  switch (t) {
    case TokenType::Semicolon:
    case TokenType::LBrace:
    case TokenType::RBrace:
    case TokenType::RParen:
    case TokenType::LBrack:
    case TokenType::RBrack:
    case TokenType::Assign:
    case TokenType::PlusAssign:
    case TokenType::MinusAssign:
    case TokenType::StarAssign:
    case TokenType::SlashAssign:
    case TokenType::PercentAssign:
    case TokenType::AmpAssign:
    case TokenType::PipeAssign:
    case TokenType::CaretAssign:
    case TokenType::For:
    case TokenType::If:
    case TokenType::Else:
    case TokenType::Return:
      return true;
    default:
      return false;
  }
}

// A token that can follow a template-id in an expression: `f<T>(x)`,
// `A<T>::m`, `obj.f<T>()`, `p->f<T>()`, `a<T>[i]`. A bare identifier or number
// after the `>` means the `>` was a comparison operator.
static bool canFollowTemplateId(TokenType t) {
  return t == TokenType::LParen || t == TokenType::DoubleColon ||
         t == TokenType::Dot || t == TokenType::Arrow ||
         t == TokenType::LBrack;
}

std::unique_ptr<Expr> Parser::parsePrimary() {
  if (check(TokenType::Number)) {
    auto tok = advance();
    auto expr = std::make_unique<Expr>(ExprKind::Number, currentLoc());
    expr->numVal = tok.numVal;
    expr->numText = tok.text;
    return expr;
  }
  if (check(TokenType::Identifier)) {
    auto tok = advance();
    // Handle brace initialization: T{1} -> optionally simplify for CSE.
    // `T{}` is value-initialization (zero); represent it as the constant 0.
    if (check(TokenType::LBrace) && _config.simplifyBraceInit) {
      advance();  // consume {
      if (check(TokenType::RBrace)) {
        advance();
        auto zero = std::make_unique<Expr>(ExprKind::Number, currentLoc());
        zero->numVal = 0;
        zero->numText = "0";
        return zero;
      }
      auto inner = parseExpr();
      expect(TokenType::RBrace);
      return inner;
    }
    if (check(TokenType::LBrace)) {
      // `simplifyBraceInit` is off: preserve the declared type as a cast
      // instead of dropping it (`T{expr}` -> `(T)expr`).
      const std::string castType = braceCastType(tok.text);
      if (castType.empty()) {
        throw CSEError({"parse", "CSE-PARSE-EXPECT", tok.line, tok.col,
                        "brace initialization of type '" + tok.text +
                            "' is not modelled"});
      }
      advance();  // consume {
      std::unique_ptr<Expr> inner;
      if (check(TokenType::RBrace)) {
        inner = std::make_unique<Expr>(ExprKind::Number, currentLoc());
        inner->numVal = 0;
        inner->numText = "0";
      } else {
        inner = parseExpr();
      }
      expect(TokenType::RBrace);
      auto cast = std::make_unique<Expr>(ExprKind::Cast, currentLoc());
      cast->castType = castType;
      cast->operand = std::move(inner);
      return cast;
    }
    auto expr = std::make_unique<Expr>(ExprKind::Variable, currentLoc());
    expr->name = tok.text;
    // Handle :: qualified names: ns::member, std::sin, etc.
    while (check(TokenType::DoubleColon)) {
      advance();  // consume ::
      expr->name += "::";
      if (check(TokenType::Identifier)) {
        expr->name += advance().text;
      } else if (check(TokenType::Template)) {
        // Handle ::template - skip for now
        break;
      } else {
        break;
      }
    }
    // Handle template arguments in expressions: ns::f<T>(k).
    //
    // The `<` is ambiguous with the less-than operator: `i < 3` and `f<T>(x)`
    // both begin `ident <`. Treating every `<` as a template-id and scanning to
    // the first `>` swallowed unrelated comparisons -- in
    //   for (int i = 0; i < 3; ++i) { if (a > 1.0) ... }
    // the scan consumed `i < 3; ++i) { if (a >` as one "template", leaving the
    // `1.0` where a `;` was expected, so the whole region was dropped. A real
    // template-id has a well-formed argument list and is followed by `(`, `::`,
    // `.`, `->` or `[`; anything else is a comparison.
    if (check(TokenType::Less)) {
      size_t saved = _pos;
      advance();  // consume <
      std::string args = "<";
      int depth = 1;
      bool wellFormed = true;
      while (!check(TokenType::Eof) && depth > 0) {
        if (cannotStartTemplateArg(peek().type)) {
          wellFormed = false;
          break;
        }
        if (check(TokenType::Less)) depth++;
        if (check(TokenType::Greater)) depth--;
        if (depth > 0) {
          args += advance().text;
          if (!check(TokenType::Eof) && depth > 0) args += " ";
        }
      }
      bool isTemplateId = wellFormed && depth == 0;
      if (isTemplateId) {
        advance();  // consume >
        args += ">";
        isTemplateId = canFollowTemplateId(peek().type);
      }
      if (isTemplateId) {
        expr->name += args;
      } else {
        _pos = saved;
      }
    }
    return expr;
  }
  if (match(TokenType::LParen)) {
    auto expr = parseExpr();
    expect(TokenType::RParen);
    return expr;
  }
  std::ostringstream oss;
  oss << "unexpected token '" << peek().text << "'";
  throw CSEError(
      {"parse", "CSE-PARSE-UNEXPECTED-TOKEN", peek().line, peek().col, oss.str()});
}

// ===== Statement parsing =====

std::unique_ptr<Stmt> Parser::parseStmt() {
  enterStmt();
  auto stmt = parseStmtImpl();
  leaveStmt();
  return stmt;
}

std::unique_ptr<Stmt> Parser::parseStmtImpl() {
  if (check(TokenType::LBrace)) return parseBlock();
  if (check(TokenType::For)) return parseFor();
  if (check(TokenType::If)) return parseIf();
  if (check(TokenType::Return)) return parseReturn();
  if (check(TokenType::Int) || check(TokenType::Double) || check(TokenType::Float) ||
      check(TokenType::Struct) || check(TokenType::Const) || check(TokenType::Static) ||
      check(TokenType::Inline) || check(TokenType::Void) || check(TokenType::Unsigned)) {
    return parseVarDecl();
  }
  // Handle identifier as type: T x, MyStruct s, Vector<T,d> v, etc.
  if (looksLikeVarDecl()) {
    return parseVarDecl();
  }
  return parseExprStmt();
}

std::unique_ptr<Stmt> Parser::parseBlock() {
  auto loc = currentLoc();
  expect(TokenType::LBrace);
  auto block = std::make_unique<Stmt>(StmtKind::Block, loc);
  while (!check(TokenType::RBrace) && !check(TokenType::Eof)) {
    block->stmts.push_back(parseStmt());
  }
  expect(TokenType::RBrace);
  return block;
}

std::unique_ptr<Stmt> Parser::parseFor() {
  auto loc = currentLoc();
  expect(TokenType::For);
  expect(TokenType::LParen);

  auto forStmt = std::make_unique<Stmt>(StmtKind::ForLoop, loc);

  // for init
  //
  // `looksLikeVarDecl()` is what the statement-level parser already uses to
  // recognize a declaration whose type is not a builtin keyword (`size_t i`,
  // `T* p`, `Vector<T,3> v`). Leaving it out here meant `for (size_t i = 0; ...)`
  // -- the ordinary way to index an array in a numeric kernel -- was parsed as
  // an expression statement, which then failed, so the whole region was passed
  // through unoptimized. Same predicate, same result as at statement level.
  //
  // `for (;;)` (an empty init) is legal C++ and appears in kernels whose counter
  // is declared outside the loop; a missing init is represented by a null
  // forInit, which every consumer already handles (the empty-init branch is
  // the only way it is null). An empty init used to be reported as a parse
  // error, which made the whole region unparseable.
  if (check(TokenType::Semicolon)) {
    // Consume the `;` that terminates the (empty) init clause; the condition
    // starts after it.
    advance();
    // leave forInit null
  } else if (check(TokenType::Int) || check(TokenType::Double) ||
             check(TokenType::Float) || check(TokenType::Struct) ||
             check(TokenType::Unsigned) || check(TokenType::Const) ||
             check(TokenType::Static) || check(TokenType::Inline) ||
             check(TokenType::Void) || looksLikeVarDecl()) {
    forStmt->forInit = parseVarDecl();
  } else {
    forStmt->forInit = parseExprStmt();
  }

  // for condition
  if (!check(TokenType::Semicolon)) {
    forStmt->forCond = parseExpr();
  }
  expect(TokenType::Semicolon);

  // for update
  if (!check(TokenType::RParen)) {
    forStmt->forUpdate = parseExpr();
  }
  expect(TokenType::RParen);

  forStmt->forBody = parseStmt();
  return forStmt;
}

std::unique_ptr<Stmt> Parser::parseIf() {
  auto loc = currentLoc();
  expect(TokenType::If);

  auto ifStmt = std::make_unique<Stmt>(StmtKind::IfElse, loc);
  // `if constexpr (cond)` — a compile-time branch; preserved verbatim.
  if (check(TokenType::Identifier) && peek().text == "constexpr") {
    advance();
    ifStmt->isConstexpr = true;
  } else if (check(TokenType::Const)) {
    advance();
  }
  expect(TokenType::LParen);
  ifStmt->ifCond = parseExpr();
  expect(TokenType::RParen);
  ifStmt->ifThen = parseStmt();

  if (match(TokenType::Else)) {
    ifStmt->ifElse = parseStmt();
  }
  return ifStmt;
}

std::unique_ptr<Stmt> Parser::parseVarDecl() {
  auto typeStr = parseType();
  auto nameTok = expect(TokenType::Identifier);
  auto decl = std::make_unique<Stmt>(StmtKind::VarDecl, currentLoc());
  decl->varType = typeStr;
  decl->varName = nameTok.text;

  // An array declarator: `double arr[8]`, possibly multi-dimensional. The
  // bounds are kept verbatim in the type text (the codegen re-emits
  // `type + name + bounds`, which is how C spells it: `double arr[8]`). The IR
  // itself models the array as storage named `arr`; loads and stores go through
  // the ordinary ArrayAccess nodes, whose write-set/alias handling is the same
  // one every other memory access uses. A bound expression must be a literal
  // (C requires an integral constant expression, and the IR has no constant
  // evaluator beyond the folds).
  std::string arrayBounds;
  while (check(TokenType::LBrack)) {
    advance();
    if (!check(TokenType::Number)) {
      std::ostringstream oss;
      oss << "array bounds must be an integer literal, got '"
          << peek().text << "'";
      throw CSEError({"parse", "CSE-PARSE-EXPECT", peek().line, peek().col,
                      oss.str()});
    }
    arrayBounds += "[" + advance().text + "]";
    expect(TokenType::RBrack);
  }
  if (!arrayBounds.empty()) {
    decl->varType = typeStr + " " + arrayBounds;
    decl->arrayBounds = arrayBounds;
  }

  if (match(TokenType::Assign)) {
    decl->init = parseExpr();
  } else if (check(TokenType::LBrace)) {
    // `T x{...}` value-initialization. With simplifyBraceInit off, keep the
    // declared type as a cast instead of dropping it; `auto` already denotes
    // the initializer's type, so it can be simplified in either mode.
    const bool simplify = _config.simplifyBraceInit;
    const bool isAuto = hasWord(stripStorageSpecifiers(typeStr), "auto");
    const std::string castType = braceCastType(typeStr);
    if (!simplify && !isAuto && (castType.empty() || !arrayBounds.empty())) {
      throw CSEError({"parse", "CSE-PARSE-EXPECT", peek().line, peek().col,
                      "brace initialization of type '" + typeStr +
                          "' is not modelled"});
    }
    advance();  // {
    std::unique_ptr<Expr> inner;
    if (!check(TokenType::RBrace)) {
      inner = parseExpr();
    } else {
      inner = std::make_unique<Expr>(ExprKind::Number, currentLoc());
      inner->numVal = 0;
      inner->numText = "0";
    }
    expect(TokenType::RBrace);
    if (simplify || isAuto) {
      decl->init = std::move(inner);
    } else {
      auto cast = std::make_unique<Expr>(ExprKind::Cast, currentLoc());
      cast->castType = castType;
      cast->operand = std::move(inner);
      decl->init = std::move(cast);
    }
  }
  expect(TokenType::Semicolon);
  return decl;
}

std::unique_ptr<Stmt> Parser::parseReturn() {
  auto loc = currentLoc();
  expect(TokenType::Return);
  auto ret = std::make_unique<Stmt>(StmtKind::Return, loc);
  if (!check(TokenType::Semicolon)) {
    ret->retExpr = parseExpr();
  }
  expect(TokenType::Semicolon);
  return ret;
}

std::unique_ptr<Stmt> Parser::parseExprStmt() {
  auto expr = parseExpr();
  expect(TokenType::Semicolon);

  // Check if this is an assignment: Variable = expr, or Variable += expr, etc.
  // Only genuine assignment expressions (not `==`, `+`, ...) with a simple
  // variable target become Assignment statements.
  if (expr->kind == ExprKind::BinaryOp && expr->isAssignment && expr->lhs &&
      expr->lhs->kind == ExprKind::Variable) {
    auto stmt = std::make_unique<Stmt>(StmtKind::Assignment, expr->loc);
    stmt->varName = expr->lhs->name;
    if (expr->op == '=') {
      stmt->rhs = std::move(expr->rhs);
    } else {
      // Expand `x op= y` to `x = x op y`.
      auto lhsCopy = std::make_unique<Expr>(ExprKind::Variable, expr->lhs->loc);
      lhsCopy->name = expr->lhs->name;
      auto combined = std::make_unique<Expr>(ExprKind::BinaryOp, expr->loc);
      combined->op = expr->op;
      combined->lhs = std::move(lhsCopy);
      combined->rhs = std::move(expr->rhs);
      stmt->rhs = std::move(combined);
    }
    return stmt;
  }

  auto stmt = std::make_unique<Stmt>(StmtKind::ExprStmt, expr->loc);
  stmt->expr = std::move(expr);
  return stmt;
}

// ===== Function parsing =====

std::vector<FunctionDef::Param> Parser::parseParamList() {
  std::vector<FunctionDef::Param> params;
  expect(TokenType::LParen);
  // `f(void)` -- the C spelling of an empty parameter list. `void` is a type
  // keyword, so the loop below took it for a parameter's type and then demanded a
  // name where it found `)`: `expected Identifier but got RParen`. The region was
  // reported unreadable and passed through, so a function written the C way was
  // silently never optimized.
  if (check(TokenType::Void) && _pos + 1 < _tokens.size() &&
      _tokens[_pos + 1].type == TokenType::RParen) {
    advance();
  }
  if (!check(TokenType::RParen)) {
    do {
      FunctionDef::Param p;
      p.type = parseType();
      p.name = expect(TokenType::Identifier).text;
      params.push_back(std::move(p));
    } while (match(TokenType::Comma));
  }
  expect(TokenType::RParen);
  return params;
}

std::vector<TemplateParam> Parser::parseTemplateParams() {
  std::vector<TemplateParam> params;
  expect(TokenType::Less);
  do {
    TemplateParam tp;
    if (check(TokenType::Typename) || check(TokenType::Class) ||
        (check(TokenType::Identifier) && (peek().text == "typename" || peek().text == "class"))) {
      // typename/class T
      tp.isType = true;
      tp.paramType = advance().text;
      tp.paramName = expect(TokenType::Identifier).text;
    } else if (isTypeKeyword() || check(TokenType::Identifier)) {
      // non-type: int N, size_t N, etc.
      tp.isType = false;
      tp.paramType = parseType();
      tp.paramName = expect(TokenType::Identifier).text;
      if (match(TokenType::Assign)) {
        // default value: read until comma or >
        while (!check(TokenType::Greater) && !check(TokenType::Comma) && !check(TokenType::Eof)) {
          tp.defaultVal += advance().text;
        }
      }
    } else {
      tp.isType = true;
      tp.paramType = "typename";
      tp.paramName = expect(TokenType::Identifier).text;
    }
    params.push_back(std::move(tp));
  } while (match(TokenType::Comma));
  expect(TokenType::Greater);
  return params;
}

std::unique_ptr<FunctionDef> Parser::parseFunction() {
  auto func = std::make_unique<FunctionDef>();
  func->loc = currentLoc();

  // Handle template prefix
  if (check(TokenType::Template)) {
    advance();  // consume 'template'
    func->templateParams = parseTemplateParams();
  }

  func->returnType = parseType();
  func->name = expect(TokenType::Identifier).text;
  func->params = parseParamList();
  func->body = parseBlock();

  return func;
}

std::unique_ptr<StructDef> Parser::parseStructDef() {
  auto loc = currentLoc();

  // Handle template prefix
  std::vector<TemplateParam> templateParams;
  if (check(TokenType::Template)) {
    advance();  // consume 'template'
    templateParams = parseTemplateParams();
  }

  expect(TokenType::Struct);
  auto def = std::make_unique<StructDef>();
  def->name = expect(TokenType::Identifier).text;
  def->loc = loc;
  def->templateParams = std::move(templateParams);
  expect(TokenType::LBrace);
  while (!check(TokenType::RBrace) && !check(TokenType::Eof)) {
    // Handle using declarations inside struct
    if (check(TokenType::Using)) {
      def->usingDecls.push_back(parseUsingDecl());
      continue;
    }

    auto returnType = parseType();
    auto nameTok = expect(TokenType::Identifier);

    if (check(TokenType::LParen)) {
      auto method = std::make_unique<FunctionDef>();
      method->returnType = returnType;
      method->name = nameTok.text;
      method->loc = {nameTok.line, nameTok.col};
      method->params = parseParamList();
      method->body = parseBlock();
      def->methods.push_back(std::move(method));
    } else {
      // Field declaration
      StructField field;
      field.type = returnType;
      field.name = nameTok.text;
      expect(TokenType::Semicolon);
      def->fields.push_back(std::move(field));
    }
  }
  expect(TokenType::RBrace);
  match(TokenType::Semicolon);
  return def;
}

// ===== Using, Namespace =====

std::unique_ptr<UsingDecl> Parser::parseUsingDecl() {
  auto loc = currentLoc();
  expect(TokenType::Using);
  auto decl = std::make_unique<UsingDecl>();
  decl->loc = loc;
  decl->aliasName = expect(TokenType::Identifier).text;
  expect(TokenType::Assign);
  decl->underlyingType = parseFullType();
  expect(TokenType::Semicolon);
  return decl;
}

std::unique_ptr<NamespaceDef> Parser::parseNamespaceDef() {
  auto loc = currentLoc();
  expect(TokenType::Namespace);
  auto def = std::make_unique<NamespaceDef>();
  def->loc = loc;
  def->name = expect(TokenType::Identifier).text;
  expect(TokenType::LBrace);

  // Parse contents of namespace
  while (!check(TokenType::RBrace) && !check(TokenType::Eof)) {
    if (check(TokenType::Using)) {
      def->usingDecls.push_back(parseUsingDecl());
    } else if (check(TokenType::Template)) {
      // Look ahead for template struct or template function
      size_t ahead = _pos + 1;
      if (ahead < _tokens.size() && _tokens[ahead].type == TokenType::Less) {
        int depth = 1;
        ahead++;
        while (ahead < _tokens.size() && depth > 0) {
          if (_tokens[ahead].type == TokenType::Less) depth++;
          if (_tokens[ahead].type == TokenType::Greater) depth--;
          ahead++;
        }
      }
      if (ahead < _tokens.size() && _tokens[ahead].type == TokenType::Struct) {
        def->structDefs.push_back(parseStructDef());
      } else {
        def->functions.push_back(parseFunction());
      }
    } else if (check(TokenType::Struct)) {
      def->structDefs.push_back(parseStructDef());
    } else if (check(TokenType::Identifier) || isTypeKeyword() ||
               check(TokenType::Void) || check(TokenType::Typename)) {
      // Function declaration
      def->functions.push_back(parseFunction());
    } else {
      // A construct inside the namespace we do not model. Consume it, but
      // remember it: the region will be passed through unchanged rather than
      // emitted with this member missing.
      skipUnmodeledTopLevelToken();
    }
  }
  expect(TokenType::RBrace);
  match(TokenType::Semicolon);
  return def;
}

// ===== Full parse =====

// Consume a top-level token the parser does not understand, and remember it so
// the caller can refuse to emit a partial region. Previously this was a bare
// `advance()`: the token vanished and the region was still reported as
// optimized, so a construct the frontend does not model was silently dropped
// from the output.
void Parser::skipUnmodeledTopLevelToken() {
  if (check(TokenType::Semicolon)) {
    // `;` is an empty declaration -- benign, not a construct we failed to read.
    advance();
    return;
  }
  if (++_skippedTopLevel == 1) {
    _firstSkippedLine = peek().line;
    _firstSkippedText = peek().text;
  }
  advance();
}

Parser::ParseResult Parser::parseAll() {
  ParseResult result;
  _skippedTopLevel = 0;
  _firstSkippedLine = 0;
  _firstSkippedText.clear();

  while (!check(TokenType::Eof)) {
    // A preprocessing directive is outside the language the IR models, so it is
    // not built into the AST. It is *counted*, never silently dropped: a caller
    // that regenerates code from this AST must refuse the region (see
    // ParseResult::directiveCount) instead of emitting it with the guard gone.
    // The driver already refuses such a region before parsing (it checks the
    // lexer tokens in optimizeRegion); this keeps the knowledge inside the
    // parser for callers that drive it directly.
    if (check(TokenType::PreprocessorDirective)) {
      ++result.directiveCount;
      advance();
      continue;
    }

    // Using declaration
    if (check(TokenType::Using)) {
      result.usingDecls.push_back(parseUsingDecl());
      continue;
    }

    // Namespace
    if (check(TokenType::Namespace)) {
      result.namespaces.push_back(parseNamespaceDef());
      continue;
    }

    // Template prefix for struct or function
    if (check(TokenType::Template)) {
      // Look ahead to see if it's template struct or template function
      // Skip past template<...> to find what follows
      size_t ahead = _pos + 1;
      // Skip template parameter list: < ... >
      if (ahead < _tokens.size() && _tokens[ahead].type == TokenType::Less) {
        int depth = 1;
        ahead++;
        while (ahead < _tokens.size() && depth > 0) {
          if (_tokens[ahead].type == TokenType::Less) depth++;
          if (_tokens[ahead].type == TokenType::Greater) depth--;
          ahead++;
        }
      }
      // Now ahead points to the token after template<...>
      if (ahead < _tokens.size() && _tokens[ahead].type == TokenType::Struct) {
        result.structDefs.push_back(parseStructDef());
        continue;
      }
      // Template function: template<typename T> T foo(...)
      result.functions.push_back(parseFunction());
      continue;
    }

    // Struct definition
    if (check(TokenType::Struct)) {
      result.structDefs.push_back(parseStructDef());
      continue;
    }

    // Parse a function if we see: type[*] name(
    //
    // The declaration modifiers are part of the type in C++ and `parseType()`
    // already consumes them, so `static inline double f(...)` is a function the
    // frontend models. Leaving them out of this lookahead made the region
    // "contain an unmodeled top-level construct" and pass the whole thing
    // through unoptimized -- the exact spelling production headers use.
    bool isFuncStart = false;
    if (isTypeKeyword() || check(TokenType::Void) || check(TokenType::Typename) ||
        check(TokenType::Static) || check(TokenType::Const) ||
        check(TokenType::Inline)) {
      isFuncStart = true;
    } else if (check(TokenType::Identifier) && _pos + 1 < _tokens.size() &&
               _tokens[_pos + 1].type == TokenType::Identifier) {
      isFuncStart = true;
    } else if (check(TokenType::Identifier) && _pos + 1 < _tokens.size() &&
               _tokens[_pos + 1].type == TokenType::DoubleColon) {
      // Could be a qualified function like: void N::foo()
      isFuncStart = true;
    }

    if (isFuncStart) {
      // Look ahead to find identifier then LParen
      size_t ahead = _pos;
      // Skip type tokens (including pointers, ::, identifiers, and the
      // declaration modifiers -- `static inline double` must walk past all of
      // them or the `(` check below never matches).
      while (ahead < _tokens.size() && (_tokens[ahead].type == TokenType::Star ||
                                         _tokens[ahead].type == TokenType::Identifier ||
                                         _tokens[ahead].type == TokenType::DoubleColon ||
                                         _tokens[ahead].type == TokenType::Less ||
                                         _tokens[ahead].type == TokenType::Greater ||
                                         _tokens[ahead].type == TokenType::Typename ||
                                         _tokens[ahead].type == TokenType::Struct ||
                                         (_tokens[ahead].type == TokenType::Static) ||
                                         (_tokens[ahead].type == TokenType::Const) ||
                                         (_tokens[ahead].type == TokenType::Inline) ||
                                         (_tokens[ahead].type == TokenType::Int) ||
                                         (_tokens[ahead].type == TokenType::Double) ||
                                         (_tokens[ahead].type == TokenType::Float) ||
                                         (_tokens[ahead].type == TokenType::Void))) {
        ahead++;
      }
      // Check if we have: type [*...] name (
      if (ahead >= 2 && ahead < _tokens.size() &&
          _tokens[ahead - 1].type == TokenType::Identifier &&
          _tokens[ahead].type == TokenType::LParen) {
        result.functions.push_back(parseFunction());
        continue;
      }
    }

    // Any other top-level token we don't understand (e.g., a global variable
    // declaration, or a stray identifier from code the frontend does not
    // model). Consume and record it -- see skipUnmodeledTopLevelToken().
    skipUnmodeledTopLevelToken();
  }

  result.skippedTopLevelTokens = _skippedTopLevel;
  result.firstSkippedLine = _firstSkippedLine;
  result.firstSkippedText = _firstSkippedText;
  return result;
}

}  // namespace cse
