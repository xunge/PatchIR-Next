#pragma once
#include "llvm/IR/BasicBlock.h"
#include <string>
namespace patch {
struct PairedModuleContext;
struct BlockCandidate {
  const llvm::BasicBlock *before, *after;
  int initial = 0, instructions = 0, predecessors = 0, successors = 0,
      terminator = 0, role = 0, confidence = 0;
  std::string provenance;
  unsigned votes = 0, strong = 0, sourceSize = 0, targetSize = 0;
  bool sameControlRole = false;
  bool majority() const {
    return 2 * strong > std::max(sourceSize, targetSize);
  }
};
struct Lineage {
  const llvm::BasicBlock *before, *after;
  unsigned support;
  bool split, merge;
};
void revalidateBlocks(PairedModuleContext &);
void finalizeInstructions(PairedModuleContext &);
} // namespace patch
