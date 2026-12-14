#pragma once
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
