#pragma once
#include <vector>

#include "../model/emit_model.h"
#include "ast.h"

namespace cse {

inline EmitTemplateParam toEmitTemplateParam(const TemplateParam& param) {
  EmitTemplateParam out;
  out.isType = param.isType;
  out.paramName = param.paramName;
  out.paramType = param.paramType;
  out.defaultVal = param.defaultVal;
  return out;
}

inline std::vector<EmitTemplateParam> toEmitTemplateParams(
    const std::vector<TemplateParam>& params) {
  std::vector<EmitTemplateParam> out;
  out.reserve(params.size());
  for (const auto& param : params) out.push_back(toEmitTemplateParam(param));
  return out;
}

inline StructEmitInfo toStructEmitInfo(const StructDef& sd) {
  StructEmitInfo out;
  out.name = sd.name;
  out.templateParams = toEmitTemplateParams(sd.templateParams);
  out.usingDecls.reserve(sd.usingDecls.size());
  for (const auto& usingDecl : sd.usingDecls) {
    if (usingDecl) {
      out.usingDecls.push_back({usingDecl->aliasName, usingDecl->underlyingType});
    }
  }
  out.fields.reserve(sd.fields.size());
  for (const auto& field : sd.fields) out.fields.push_back({field.type, field.name});
  out.methodCount = sd.methods.size();
  return out;
}

}  // namespace cse
