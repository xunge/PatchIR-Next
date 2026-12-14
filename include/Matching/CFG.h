#pragma once
#include "llvm/IR/Instructions.h"
#include <string>
namespace patch {
struct PairedModuleContext;
struct EdgeSide {
  const llvm::BasicBlock *source = nullptr, *direct = nullptr,
                         *canonical = nullptr;
  const llvm::Value *condition = nullptr;
  unsigned index = 0, depth = 0;
};
struct CFGEdge {
  EdgeSide before, after;
  bool conditionMapped = false, directChanged = false, canonicalChanged = false,
       trampolineChanged = false;
  bool sourceReordered = false, targetReordered = false;
  unsigned confidence = 0;
  std::string change() const;
};
bool trampoline(const llvm::BasicBlock *);
void matchEdges(PairedModuleContext &);
} // namespace patch
