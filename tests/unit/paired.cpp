#include "Core/Passes.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/Support/SourceMgr.h"
using namespace patch;
static std::string dumpIR(const Module &m) {
  std::string text;
  raw_string_ostream os(text);
  m.print(os, nullptr);
  return text;
}
int main() {
  LLVMContext x, y;
  SMDiagnostic diagnostic;
  auto a = parseAssemblyString(
      "define i32 @f(i32 %a){ %x = add i32 %a, 1\n ret i32 %x }", diagnostic,
      x);
  auto b = parseAssemblyString(
      "define i32 @f(i32 %b){ %y = add i32 %b, 2\n ret i32 %y }", diagnostic,
      y);
  if (!a || !b)
    return 1;
  auto before = dumpIR(*a), after = dumpIR(*b);
  PairedModuleContext c(*a, *b, 0);
  FunctionMatchPass(c).analyze();
  BasicBlockMatchPass(c).analyze();
  InstructionMatchPass(c).analyze();
  SSAMappingPass(c).analyze();
  auto *lhs = &a->begin()->front().front();
  auto *rhs = &b->begin()->front().front();
  if (c.InstructionMapping.lookup(lhs) != rhs ||
      c.ValueMapping.lookup(lhs) != rhs)
    return 2;
  PHIMatchPass(c).analyze();
  PatchIRGenerationPass(c).analyze();
  if (c.DiffStatistics.removed != 1 || c.DiffStatistics.added != 1)
    return 3;
  if (dumpIR(*a) != before || dumpIR(*b) != after)
    return 4;
  return 0;
}
