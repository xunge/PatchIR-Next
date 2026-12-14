#include "Core/Passes.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
using namespace patch;
using namespace std;
using Context = PairedModuleContext;
static int failed;
static void check(StringRef name, string x, string y,
                  function<bool(Context &)> expect) {
  LLVMContext a, b;
  auto parse = [](LLVMContext &ctx, const string &body) {
    SMDiagnostic err;
    auto m = parseAssemblyString(
        "define i1 @f(i32 %a,i32 %b,i32 %c,i1 %p){e: " + body + " }", err, ctx);
    if (!m) {
      err.print("semantic", errs());
      exit(2);
    }
    if (verifyModule(*m, &errs()))
      exit(2);
    return m;
  };
  auto l = parse(a, x), r = parse(b, y);
  Context c(*l, *r, 2);
  c.ShowProvenance = true;
  FunctionMatchPass(c).analyze();
  BasicBlockMatchPass(c).analyze();
  InstructionMatchPass(c).analyze();
  SSAMappingPass(c).analyze();
  PHIMatchPass(c).analyze();
  PatchIRGenerationPass(c).analyze();
  DenseSet<const BasicBlock *> seen, ports;
  DenseSet<const Instruction *> used;
  bool ok = true;
  for (auto v : c.BasicBlockMapping) {
    ok &= seen.insert(v.second).second &&
          ports.insert(c.controlBlock(v.first)).second &&
          c.ValueMapping.lookup(v.first) == v.second;
    if (c.Reordered.count(v.first))
      for (auto &i : *v.first) {
        auto *t = c.InstructionMapping.lookup(&i);
        ok &= t && t->getParent() ==
                       (i.isTerminator() ? c.controlBlock(v.first) : v.second);
      }
  }
  for (auto v : c.InstructionMapping)
    ok &= used.insert(v.second).second;
  for (auto &e : c.Edges)
    if (e.before.source && c.Reordered.count(e.before.source))
      ok &= e.sourceReordered &&
            c.controlBlock(e.before.source) == e.after.source;
  ok &= expect(c);
  outs() << (ok ? "PASS " : "FAIL ") << name << "\n";
  if (!ok) {
    ++failed;
    outs() << c.DiffResults;
  }
}
static string chain(string order, bool loop = false) {
  string s = "br label %x ";
  string labels = "xyz";
  for (unsigned k = 0; k < order.size(); ++k) {
    string slot(1, labels[k]), arg(1, order[k]);
    s += slot + ": %v" + slot + "=icmp ne i32 %" + arg + ",0 ";
    if (k + 1 < order.size())
      s += "br i1 %v" + slot + ",label %" + labels[k + 1] + ",label %j ";
    else
      s += "br label %j ";
  }
  s += "j: %result=phi i1 ";
  for (unsigned k = 0; k < order.size(); ++k) {
    string slot(1, labels[k]);
    if (k)
      s += ",";
    s += "[" + (k + 1 == order.size() ? "%v" + slot : "false") + ",%" + slot +
         "]";
  }
  if (loop)
    s += " br i1 %result,label %x,label %out out:";
  return s + " ret i1 %result";
}
static bool reordered(Context &c, unsigned count) {
  return c.Reordered.size() == count && c.DiffStatistics.moved == 0 &&
         c.DiffResults.find("@@ block reordering @@") != string::npos;
}
static bool has(Context &c, Placement k) {
  return llvm::any_of(c.Placements,
                      [&](auto &p) { return p.second.kind == k; }) &&
         c.DiffResults.find(string("! placement ") + placementName(k) + " ") !=
             string::npos;
}
int main() {
  check("two AND terms", chain("ab"), chain("ba"), [](Context &c) {
    return reordered(c, 2) && has(c, Placement::Reorder);
  });
  check("three AND terms", chain("abc"), chain("bca"),
        [](Context &c) { return reordered(c, 3); });
  string start = "%u=add i32 %a,7 %v=xor i32 %u,9 %k=mul i32 %v,3 ";
  string end = "%w=add i32 %k,1 %t=xor i32 %w,4 %r=icmp eq i32 %t,1 ret i1 %r";
  string full = start + end, split = start + "br label %n n: " + end;
  check("split", full, split, [](Context &c) {
    return has(c, Placement::Split) && c.Reordered.empty();
  });
  check("merge", split, full, [](Context &c) {
    return has(c, Placement::Merge) && c.Reordered.empty();
  });
  check("loop condition", chain("ab", true), chain("ba", true), [](Context &c) {
    return reordered(c, 2) &&
           llvm::any_of(c.Edges, [](auto &e) { return e.targetReordered; });
  });
  string keep = "%z=sub i32 %b,2 ", jump = "br label %n n: ";
  check("real move", keep + start + jump + end, keep + jump + start + end,
        [](Context &c) {
          return c.Reordered.empty() && has(c, Placement::Move) &&
                 c.DiffStatistics.moved >= 3;
        });
  check(
      "different operand same opcode", chain("ab"), chain("bc"),
      [](Context &c) { return c.Reordered.empty() && !c.DiffResults.empty(); });
  check("branch and PHI follow different predicate", chain("ab"), chain("ba"),
        [](Context &c) {
          for (auto &p : c.PhiOrder)
            if (p.first->getModule() == &c.AfterModule)
              return p.second == vector<unsigned>{1, 0} &&
                     c.EdgeEdits.size() == 1 &&
                     c.DiffResults.find("+ br i1") != string::npos &&
                     c.DiffResults.find("+ %v2 = phi i1") != string::npos;
          return false;
        });
  check("unchanged", chain("abc"), chain("abc"), [](Context &c) {
    return c.Reordered.empty() && c.DiffResults.empty();
  });
  return failed ? 1 : 0;
}
