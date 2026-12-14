#include "Core/Passes.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/Support/SourceMgr.h"
using namespace patch;
using Names = ArrayRef<std::pair<StringRef, StringRef>>;

static bool check(StringRef oldIR, StringRef newIR, Names expected,
                  bool split = false) {
  LLVMContext x, y;
  SMDiagnostic diag;
  auto a = parseAssemblyString(oldIR, diag, x);
  auto b = parseAssemblyString(newIR, diag, y);
  if (!a || !b) {
    diag.print("refinement", errs());
    return false;
  }
  PairedModuleContext c(*a, *b, 1);
  FunctionMatchPass(c).analyze();
  BasicBlockMatchPass(c).analyze();
  InstructionMatchPass(c).analyze();
  DenseSet<const Instruction *> seen;
  unsigned found = 0;
  for (auto &bb : *a->getFunction("f"))
    for (auto &i : bb) {
      auto *t = c.InstructionMapping.lookup(&i);
      if (t && !seen.insert(t).second)
        return false;
      if (split && isa<StoreInst>(i) && t)
        return false;
      for (auto [l, r] : expected)
        if (i.getName() == l && t && t->getName() == r)
          ++found;
    }
  SSAMappingPass(c).analyze();
  PHIMatchPass(c).analyze();
  PatchIRGenerationPass(c).analyze();
  return found == expected.size() &&
         (c.DiffStatistics.added || c.DiffStatistics.removed);
}

int main() {
  if (!check(R"(define i32 @f(i32 %n) {
    %u = add i32 %n, 7
    %v = xor i32 %u, 19
    %w = mul i32 %v, 3
    ret i32 %w })",
             R"(define i32 @f(i32 %n) {
    br label %next
  next:
    %x = add i32 %n, 7
    %y = xor i32 %x, 19
    %z = mul i32 %y, 3
    ret i32 %z })",
             {{"u", "x"}, {"v", "y"}, {"w", "z"}}))
    return 1;
  if (!check(R"(define i32 @f() {
    %left = alloca i32
    %right = alloca i32
    store i32 5, ptr %left
    store i32 9, ptr %right
    %v = load i32, ptr %left
    ret i32 %v })",
             R"(define i32 @f() {
    %first = alloca i32
    %second = alloca i32
    store i32 5, ptr %second
    store i32 9, ptr %first
    %r = load i32, ptr %second
    ret i32 %r })",
             {{"left", "second"}, {"right", "first"}}))
    return 2;
  if (!check(R"(declare i32 @readnum(i32)
    define i1 @f(i32 %n) {
    %v = call i32 @readnum(i32 %n)
    %ok = icmp eq i32 %v, 7
    ret i1 %ok })",
             R"(declare i32 @readnum(i32)
    define i1 @f(i32 %n) {
    %warmup = call i32 @readnum(i32 %n)
    %actual = call i32 @readnum(i32 %n)
    %test = icmp eq i32 %actual, 7
    ret i1 %test })",
             {{"v", "actual"}, {"ok", "test"}}))
    return 3;
  StringRef combined = R"(define i32 @f(i1 %c) {
    %p = alloca i32
    %v = select i1 %c, i32 42, i32 0
    store i32 %v, ptr %p
    br label %end
  end:
    %r = load i32, ptr %p
    ret i32 %r })";
  StringRef separated = R"(define i32 @f(i1 %c) {
    %p = alloca i32
    br i1 %c, label %a, label %b
  a:
    store i32 42, ptr %p
    br label %end
  b:
    store i32 0, ptr %p
    br label %end
  end:
    %r = load i32, ptr %p
    ret i32 %r })";
  for (bool reverse : {false, true})
    if (!check(reverse ? separated : combined, reverse ? combined : separated,
               {{"p", "p"}, {"r", "r"}}, true))
      return 4;
}
