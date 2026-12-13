#pragma once
#include "Core/Context.h"
namespace patch {
template <class Derived> struct PairedPass : PassInfoMixin<Derived> {
  PairedModuleContext &C;
  explicit PairedPass(PairedModuleContext &c) : C(c) {}
  PreservedAnalyses run(Module &, ModuleAnalysisManager &) {
    static_cast<Derived *>(this)->analyze();
    return PreservedAnalyses::all();
  }
};
#define PAIRED_PASS(Name)                                                      \
  struct Name : PairedPass<Name> {                                             \
    using PairedPass::PairedPass;                                              \
    void analyze();                                                            \
  }
PAIRED_PASS(FunctionMatchPass);
PAIRED_PASS(BasicBlockMatchPass);
PAIRED_PASS(InstructionMatchPass);
PAIRED_PASS(SSAMappingPass);
PAIRED_PASS(PHIMatchPass);
PAIRED_PASS(PatchIRGenerationPass);
#undef PAIRED_PASS
} // namespace patch
