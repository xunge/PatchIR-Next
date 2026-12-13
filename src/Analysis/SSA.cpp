#include "Core/Passes.h"
#include "Matching/Features.h"
namespace patch {
void SSAMappingPass::analyze() {
  auto bind = [&](const Value *a, const Value *b) {
    if (!a->getType()->isVoidTy() &&
        typeName(a->getType()) == typeName(b->getType()))
      C.ValueMapping[a] = b;
  };
  for (auto &p : C.FunctionMapping)
    for (unsigned i = 0;
         i < std::min(p.first->arg_size(), p.second->arg_size()); ++i)
      bind(p.first->getArg(i), p.second->getArg(i));
  for (auto &p : C.BasicBlockMapping)
    bind(p.first, p.second);
  for (auto &p : C.MovedDefinitions)
    bind(p.first, p.second);
  for (auto &p : C.InstructionMapping)
    bind(p.first, p.second);
}
} // namespace patch
