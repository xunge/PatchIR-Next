#include "Matching/ICmp.h"
#include "Diff/View.h"
namespace patch {
unsigned comparisonKey(const ICmpInst &i, std::vector<std::string> &keys) {
  auto p = i.getPredicate(), q = ICmpInst::getSwappedPredicate(p);
  if (q < p || (q == p && keys[1] < keys[0])) {
    std::swap(keys[0], keys[1]);
    return q;
  }
  return p;
}
// Swap only on the normalized view, then restore the exact review order.
// Comparing the complete record also checks flags, operand types and metadata.
bool swappedComparison(View &a, View &b, const Instruction *x,
                       const Instruction *y) {
  auto *l = dyn_cast<ICmpInst>(x);
  auto *r = dyn_cast<ICmpInst>(y);
  if (!l || !r ||
      l->getPredicate() != ICmpInst::getSwappedPredicate(r->getPredicate()))
    return false;
  auto *copy = cast<ICmpInst>(b.get(y));
  copy->swapOperands();
  bool equal = a.render(x) == b.render(y);
  copy->swapOperands();
  return equal;
}
} // namespace patch
