#pragma once
#include "llvm/IR/Instructions.h"
namespace patch {
struct PairedModuleContext;
enum class Placement { Reorder, Move, Split, Merge, Uncertain };
struct MoveEvidence {
  const llvm::BasicBlock *source, *destination, *identity;
  Placement kind;
  unsigned confidence, definitions, users;
};
const char *placementName(Placement);
void matchSemanticBlocks(PairedModuleContext &);
void classifyMoves(PairedModuleContext &);
} // namespace patch
