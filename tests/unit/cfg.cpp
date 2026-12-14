#include "Core/Passes.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
using namespace patch;
using namespace std;
using Context = PairedModuleContext;
static bool dump;
static int failures;
static const BasicBlock *block(const Module &m, StringRef name) {
  for (auto &b : *m.getFunction("f"))
    if (b.getName() == name)
      return &b;
  return nullptr;
}
static const CFGEdge *edge(const Context &c, StringRef name = "e",
                           unsigned k = 0) {
  for (auto &e : c.Edges)
    if (e.before.source && e.before.source->getName() == name &&
        e.before.index == k)
      return &e;
  return nullptr;
}
static string render(const Module &m) {
  string s;
  raw_string_ostream os(s);
  m.print(os, nullptr);
  return s;
}
static void test(string expected, string a, string b,
                 function<bool(Context &)> check,
                 function<void(Context &)> seed = {}) {
  LLVMContext x, y;
  SMDiagnostic d;
  auto parse = [&](string body, LLVMContext &ctx) {
    auto m = parseAssemblyString(
        "define i32 @f(i1 %p,i1 %q,i32 %a,i32 %b,ptr %s){ e: " + body + " }", d,
        ctx);
    if (!m) {
      d.print("cfg-test", errs());
      exit(2);
    }
    if (verifyModule(*m, &errs()))
      exit(2);
    return m;
  };
  auto l = parse(a, x), r = parse(b, y);
  auto before = render(*l), after = render(*r);
  Context c(*l, *r, 2);
  FunctionMatchPass(c).analyze();
  BasicBlockMatchPass(c).analyze();
  c.ValueMapping[l->getFunction("f")] = r->getFunction("f");
  InstructionMatchPass(c).analyze();
  bool ok = c.ValueMapping.empty();
  if (seed) {
    c.InstructionMapping.clear();
    c.BasicBlockMapping.clear();
    c.Candidates.clear();
    c.BlockLineage.clear();
    c.MovedDefinitions.clear();
    c.Edges.clear();
    c.EdgeEdits.clear();
    seed(c);
    c.InitialBlocks = c.BasicBlockMapping;
    revalidateBlocks(c);
    finalizeInstructions(c);
    matchEdges(c);
  }
  SSAMappingPass(c).analyze();
  PHIMatchPass(c).analyze();
  PatchIRGenerationPass(c).analyze();
  DenseSet<const BasicBlock *> used;
  for (auto p : c.BasicBlockMapping)
    ok &= used.insert(p.second).second;
  DenseSet<const Instruction *> seen;
  for (auto p : c.InstructionMapping)
    ok &= seen.insert(p.second).second;
  ok &= check(c) && before == render(*l) && after == render(*r);
  failures += !ok;
  outs() << (ok ? "PASS " : "FAIL ") << expected << "\n";
  if (dump || !ok) {
    for (auto &v : c.Edges)
      outs() << (v.before.source ? v.before.source->getName() : "-") << "["
             << v.before.index << "] " << v.change() << "\n";
    outs() << c.DiffResults << "\n";
  }
}
int main(int argc, char **) {
  dump = argc > 1;
  string plain = "br label %x x: ret i32 1",
         bridge = "br label %t t: br label %x x: ret i32 1";
  auto direct = [](Context &c) {
    auto *v = edge(c);
    return v && v->after.source && v->directChanged;
  };
  auto folded = [&](Context &c) {
    return direct(c) && edge(c)->trampolineChanged &&
           !edge(c)->canonicalChanged &&
           c.DiffResults.find("! edge Direct Trampoline") != string::npos;
  };
  test("01 unchanged target, changed return", plain, "br label %x x: ret i32 2",
       [](Context &c) {
         return edge(c) && edge(c)->change() == "Unchanged" &&
                !c.DiffResults.empty();
       });
  string ends = " x: ret i32 1 y: ret i32 2";
  test("02 redirect x to y", "br label %x" + ends, "br label %y" + ends,
       direct);
  test("03 direct only, same canonical", plain, bridge, folded);
  test("04 added bridge", plain, bridge, [&](Context &c) {
    return folded(c) && llvm::count_if(c.Edges, [](auto &e) {
                          return e.change() == "Added";
                        }) == 1;
  });
  test("05 deleted bridge", bridge, plain, [&](Context &c) {
    return folded(c) && llvm::count_if(c.Edges, [](auto &e) {
                          return e.change() == "Deleted";
                        }) == 1;
  });
  string loop =
      "br label %h h: br i1 %p,label %l,label %x l: %i=add i32 %a,1 br label ";
  test("06 latch redirects", loop + "%h x: ret i32 1", loop + "%x x: ret i32 1",
       [](Context &c) {
         auto *v = edge(c, "l");
         return v && v->directChanged;
       });
  string cond = "br i1 %p,label %x,label %y";
  auto both = [](Context &c) {
    return edge(c) && edge(c, "e", 1) && edge(c)->directChanged &&
           edge(c, "e", 1)->directChanged;
  };
  test("07 both arms redirected", cond + ends,
       "br i1 %p,label %y,label %x" + ends, both);
  test("08 condition only", cond + ends, "br i1 %q,label %x,label %y" + ends,
       [](Context &c) {
         return edge(c) && edge(c)->change() == "Condition" &&
                edge(c, "e", 1)->change() == "Condition";
       });
  test("09 phi join becomes write arm",
       cond + " y: br label %x x: %v=phi i32 [1,%e],[2,%y] ret i32 %v",
       cond + " y: br label %x x: store i32 1,ptr %s ret i32 1", direct);
  test("10 preserve similar returns", cond + ends,
       cond + " y: ret i32 2 x: ret i32 1",
       [](Context &c) { return c.DiffResults.empty() && c.EdgeEdits.empty(); });
  string exits =
      "br label %h h: br i1 %p,label %l,label %x l: br i1 %q,label %h,label %y";
  test("11 stable loop exits", exits + ends,
       exits + " y: ret i32 2 x: ret i32 1", [](Context &c) {
         return c.Edges.size() == 5 && c.EdgeEdits.empty() &&
                c.DiffResults.empty();
       });
  string prefix = "%u=add i32 %a,1 %v=xor i32 %u,2 ",
         tail = "%w=mul i32 %v,3 %z=sub i32 %w,4 ret i32 %z";
  string split = prefix + "br label %t t: " + tail;
  test("12 split lineage", prefix + tail, split, [](Context &c) {
    return llvm::count_if(c.BlockLineage, [](auto &v) { return v.split; }) == 2;
  });
  test("13 merge lineage", split, prefix + tail, [](Context &c) {
    return llvm::count_if(c.BlockLineage, [](auto &v) { return v.merge; }) == 2;
  });
  string arms = cond + " x: " + prefix + tail + " y: ret i32 9";
  auto conflict = [](Context &c) {
    for (auto n : {"e", "x", "y"})
      c.BasicBlockMapping[block(c.BeforeModule, n)] =
          block(c.AfterModule, StringRef(n) == "x"   ? "y"
                               : StringRef(n) == "y" ? "x"
                                                     : "e");
    auto *l = block(c.BeforeModule, "x"), *r = block(c.AfterModule, "x");
    for (auto [i, j] : llvm::zip(*l, *r))
      c.InstructionMapping[&i] = &j;
  };
  test(
      "14 strong evidence displaces wrong owner", arms, arms,
      [](Context &c) {
        return c.BasicBlockMapping.lookup(block(c.BeforeModule, "x")) ==
               block(c.AfterModule, "x");
      },
      conflict);
  string four = " %u=add i32 %a,1 %v=xor i32 %a,2 %w=mul i32 %a,3 %z=sub i32 "
                "%a,4 ret i32 %z";
  test(
      "15 tied candidates unmatched", "br label %x x:" + four,
      cond + " x: %u=add i32 %a,1 %v=xor i32 %a,2 ret i32 %v y: %w=mul i32 "
             "%a,3 %z=sub i32 %a,4 ret i32 %z",
      [](Context &c) {
        return !c.BasicBlockMapping.count(block(c.BeforeModule, "x"));
      },
      [](Context &c) {
        auto *l = block(c.BeforeModule, "x");
        auto it = l->begin();
        for (auto n : {"x", "y"}) {
          auto j = block(c.AfterModule, n)->begin();
          for (int k = 0; k < 2; ++k)
            c.InstructionMapping[&*it++] = &*j++;
        }
      });
  string stale = cond + " x: %unused=add i32 %b,77 " + prefix + tail +
                 " y: %bad=add i32 %a,99 ret i32 %bad";
  test(
      "16 stale definition and SSA removed", stale, stale,
      [](Context &c) {
        auto *i = &block(c.BeforeModule, "y")->front();
        return !c.ValueMapping.count(i) && !c.InstructionMapping.count(i);
      },
      [&](Context &c) {
        conflict(c);
        c.InstructionMapping[&block(c.BeforeModule, "y")->front()] =
            &block(c.AfterModule, "x")->front();
        c.InstructionMapping.erase(&block(c.BeforeModule, "x")->front());
      });
  string phi = cond + " x: br label %j y: br label %j j: %v=phi i32 ";
  test("17 phi order follows mapped predecessors",
       phi + "[1,%x],[2,%y] ret i32 %v", phi + "[2,%y],[1,%x] ret i32 %v",
       [](Context &c) {
         auto *p = cast<PHINode>(&block(c.AfterModule, "j")->front());
         return c.PhiOrder.lookup(p) == vector<unsigned>{1, 0} &&
                c.DiffResults.empty();
       });
  auto cmp = [](string op, bool flip) {
    return "%v=icmp " + op + " i32 " + (flip ? "%b,%a" : "%a,%b") +
           " %n=zext i1 %v to i32 ret i32 %n";
  };
  for (string p :
       {"eq", "ne", "ult", "ugt", "ule", "uge", "slt", "sgt", "sle", "sge"}) {
    string q = p;
    if (p.size() == 3)
      q[1] = p[1] == 'l' ? 'g' : 'l';
    test((p.size() == 2 ? "18 " : "19 ") + p + " swapped " + q + " empty",
         cmp(p, false), cmp(q, true),
         [](Context &c) { return c.DiffResults.empty(); });
    if (p != q)
      test("20 " + p + " reversed operands visible", cmp(p, false),
           cmp(p, true), [](Context &c) {
             return c.DiffResults.find("icmp") != string::npos;
           });
  }
  string sw = "switch i32 %a,label %x [";
  test("21 switch by value", sw + "i32 1,label %y i32 2,label %x]" + ends,
       sw + "i32 2,label %x i32 1,label %y]" + ends, [](Context &c) {
         return c.Edges.size() == 3 && edge(c, "e", 1)->after.index == 2 &&
                c.EdgeEdits.empty();
       });
  for (string t :
       {"br label %t t: br label %t",
        "br label %t t: store i32 1,ptr %s br label %x x: ret i32 1",
        "br label %t t: br label %x x: %v=phi i32 [1,%t] ret i32 %v"})
    test("22 cycle/effect/phi barrier", t, t, [](Context &c) {
      return edge(c) && !edge(c)->before.depth && c.DiffResults.empty();
    });
  test("23 switch case added and removed", sw + "i32 1,label %y]" + ends,
       sw + "i32 2,label %y]" + ends, [](Context &c) {
         return c.Edges.size() == 3 && edge(c)->change() == "Unchanged" &&
                edge(c, "e", 1)->change() == "Deleted" &&
                c.Edges.back().change() == "Added" && !c.DiffResults.empty();
       });
  string head = "br label %h h: br i1 %p,label %x,label %y x: store i32 1,ptr "
                "%s br label %l y: ";
  string latch = "br label %l l: %u=add i32 %a,1 %v=mul i32 %u,3 br i1 "
                 "%q,label %h,label %z z: ret i32 0";
  test(
      "24 unique update arm reaches mapped latch",
      head + "%w=add i32 %a,%b store i32 %w,ptr %s " + latch, head + latch,
      [](Context &c) {
        auto *e = edge(c, "y");
        return e && e->change() == "Unchanged" &&
               c.BasicBlockMapping.lookup(e->before.source) == e->after.source;
      },
      [](Context &c) {
        for (auto n : {"e", "h", "x", "l", "z"}) {
          auto *l = block(c.BeforeModule, n), *r = block(c.AfterModule, n);
          c.BasicBlockMapping[l] = r;
          for (auto [i, j] : llvm::zip(*l, *r))
            c.InstructionMapping[&i] = &j;
        }
      });
  return failures ? 1 : 0;
}
