#pragma once
#include "Matching/BlockRefine.h"
#include "Matching/CFG.h"
#include "Matching/Semantic.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/PassManager.h"
namespace patch {
using namespace llvm;
template <class T> using Map = DenseMap<const T *, const T *>;
struct Statistics {
  size_t moved = 0;
  size_t functions = 0, blocks = 0, instructions = 0, added = 0, removed = 0;
};
struct PairedModuleContext {
  const Module &BeforeModule, &AfterModule;
  bool EnableCFG = true, RefineBlocks = true, NormalizeICmp = true;
  bool SemanticBlocks = true, ShowProvenance = false, ExpandReorders = false;
  // A predicate body may change its evaluation position. Its branch is a
  // control-flow port, paired by evaluation position, not by predicate.
  DenseSet<const BasicBlock *> Reordered;
  DenseMap<const Instruction *, MoveEvidence> Placements;
  const BasicBlock *controlBlock(const BasicBlock *b) const {
    if (b && Reordered.count(b))
      return InstructionMapping.lookup(b->getTerminator())->getParent();
    return BasicBlockMapping.lookup(b);
  }
  Map<BasicBlock> InitialBlocks;
  std::vector<BlockCandidate> Candidates;
  std::vector<Lineage> BlockLineage;
  std::vector<CFGEdge> Edges;
  DenseSet<const Instruction *> EdgeEdits;
  Map<Function> FunctionMapping;
  Map<BasicBlock> BasicBlockMapping;
  Map<Instruction> InstructionMapping, MovedDefinitions;
  Map<Value> ValueMapping;
  DenseMap<const PHINode *, std::vector<unsigned>> PhiOrder;
  std::string DiffResults;
  Statistics DiffStatistics;
  unsigned Context;
  bool KeepPaths = false, LiteralGlobals = false, ExpandMoves = false;
  PairedModuleContext(const Module &a, const Module &b, unsigned n)
      : BeforeModule(a), AfterModule(b), Context(n) {}
};
} // namespace patch
