#pragma once
#include "llvm/IR/Instructions.h"
namespace patch {
struct View;
unsigned comparisonKey(const llvm::ICmpInst &, std::vector<std::string> &);
bool swappedComparison(View &, View &, const llvm::Instruction *,
                       const llvm::Instruction *);
} // namespace patch
