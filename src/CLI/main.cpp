#include "Core/Context.h"
#include "Core/Passes.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/SourceMgr.h"
using namespace llvm;
using namespace patch;
static std::unique_ptr<Module> readInput(StringRef path, LLVMContext &ctx) {
  SMDiagnostic d;
  auto m = parseIRFile(path, d, ctx);
  if (!m) {
    d.print("patchir", errs());
    return nullptr;
  }
  if (verifyModule(*m, &errs()))
    return nullptr;
  for (auto &f : *m)
    if (!f.isDeclaration() && !f.hasFnAttribute(Attribute::OptimizeNone)) {
      errs() << "warning: " << path << " lacks optnone on @" << f.getName()
             << ", assuming caller-declared O0\n";
      break;
    }
  return m;
}
int main(int argc, char **argv) {
  InitLLVM init(argc, argv);
  cl::SubCommand diff("diff", "Compare two O0 LLVM modules");
  cl::opt<std::string> before("before", cl::Required, cl::sub(diff),
                              cl::desc("Original .ll or .bc file")),
      after("after", cl::Required, cl::sub(diff),
            cl::desc("Updated .ll or .bc file")),
      output("output", cl::init("-"), cl::sub(diff),
             cl::desc("Patch file or - for stdout")),
      level("opt-level", cl::init("O0"), cl::sub(diff),
            cl::desc("Caller declaration, only O0 is accepted"));
  cl::opt<unsigned> context(
      "context", cl::init(3), cl::sub(diff),
      cl::desc("Unchanged instructions around edits (default 3)"));
  cl::opt<bool> detailReorder(
      "expand-reorders", cl::sub(diff),
      cl::desc("Show reordered predicates as individual placements"));
  cl::opt<bool> noSemantic("no-semantic-blocks", cl::sub(diff),
                           cl::desc("Disable semantic predicate reordering"));
  cl::opt<bool> provenance(
      "move-provenance", cl::sub(diff),
      cl::desc("Show move confidence and def-use evidence"));
  cl::opt<bool> noEdges("no-cfg", cl::sub(diff),
                        cl::desc("Disable CFG edge comparison"));
  cl::opt<bool> noBlocks("no-block-refine", cl::sub(diff),
                         cl::desc("Disable block revalidation"));
  cl::opt<bool> noCmp("no-icmp-normalize", cl::sub(diff),
                      cl::desc("Compare integer operands in printed order"));
  cl::opt<bool> expandMoves("expand-moves", cl::sub(diff),
                            cl::desc("Show moves as removals and insertions"));
  cl::opt<bool> literalGlobals(
      "literal-globals", cl::sub(diff),
      cl::desc("Keep original private constant names"));
  cl::opt<bool> keepPaths("keep-paths", cl::sub(diff),
                          cl::desc("Retain source directory changes"));
  cl::opt<bool> stats("statistics", cl::sub(diff),
                      cl::desc("Print matching and patch statistics"));
  cl::ParseCommandLineOptions(argc, argv, "PatchIR-Next\n");
  if (!diff || level != "O0") {
    errs() << "expected diff with --opt-level O0 only\n";
    return 1;
  }
  LLVMContext x, y;
  auto a = readInput(before, x), b = readInput(after, y);
  if (!a || !b)
    return 1;
  for (auto *path : {&before, &after})
    if (output != "-" && sys::fs::equivalent(output, *path)) {
      errs() << "output aliases input\n";
      return 1;
    }
  PairedModuleContext c(*a, *b, context);
  c.ExpandReorders = detailReorder;
  c.SemanticBlocks = !noSemantic;
  c.ShowProvenance = provenance;
  c.EnableCFG = !noEdges;
  c.RefineBlocks = !noBlocks;
  c.NormalizeICmp = !noCmp;
  c.KeepPaths = keepPaths;
  c.LiteralGlobals = literalGlobals;
  c.ExpandMoves = expandMoves;
  ModuleAnalysisManager am;
  PassBuilder pb;
  pb.registerModuleAnalyses(am);
  ModulePassManager pm;
  pm.addPass(FunctionMatchPass(c));
  pm.addPass(BasicBlockMatchPass(c));
  pm.addPass(InstructionMatchPass(c));
  pm.addPass(SSAMappingPass(c));
  pm.addPass(PHIMatchPass(c));
  pm.addPass(PatchIRGenerationPass(c));
  pm.run(*b, am);
  std::error_code ec;
  raw_fd_ostream out(output, ec);
  if (ec) {
    errs() << ec.message() << "\n";
    return 1;
  }
  out << c.DiffResults;
  out.flush();
  if (out.has_error()) {
    errs() << out.error().message() << "\n";
    out.clear_error();
    return 1;
  }
  if (stats) {
    auto &s = c.DiffStatistics;
    errs() << "matched functions=" << s.functions << " blocks=" << s.blocks
           << " instructions=" << s.instructions
           << " values=" << c.ValueMapping.size()
           << " phis=" << c.PhiOrder.size() << " added=" << s.added
           << " removed=" << s.removed << " moved=" << s.moved << "\n";
  }
}
