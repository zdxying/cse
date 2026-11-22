#pragma once
#include <cstddef>
#include <string>
#include <vector>

namespace cse {

// Neutral description of the declarations the backend prints. Carries no
// frontend or IR types, so this model is a leaf any layer may include.
struct EmitTemplateParam {
  bool isType = false;
  std::string paramName;
  std::string paramType;
  std::string defaultVal;
};

struct EmitUsingDecl {
  std::string aliasName;
  std::string underlyingType;
};

struct EmitField {
  std::string type;
  std::string name;
};

struct StructEmitInfo {
  std::string name;
  std::vector<EmitTemplateParam> templateParams;
  std::vector<EmitUsingDecl> usingDecls;
  std::vector<EmitField> fields;
  std::size_t methodCount = 0;
};

}  // namespace cse
