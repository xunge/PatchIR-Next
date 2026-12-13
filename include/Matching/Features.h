#pragma once
#include "Core/Context.h"
#include "llvm/IR/IntrinsicInst.h"
namespace patch {
inline std::string typeName(const Type *t) {
  std::string s;
  raw_string_ostream os(s);
  t->print(os, false, true);
  return s;
}
inline std::string target(const Instruction &i) {
  if (auto *c = dyn_cast<CallBase>(&i)) {
    auto *v = c->getCalledOperand()->stripPointerCasts();
    return isa<GlobalValue>(v) ? v->getName().str() : "<indirect>";
  }
  return "";
}
inline bool ignored(const Instruction &i) { return isa<DbgInfoIntrinsic>(i); }
} // namespace patch
