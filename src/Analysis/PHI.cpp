#include "Core/Passes.h"
#include <numeric>
namespace patch {
void PHIMatchPass::analyze() {
  DenseMap<const BasicBlock *, size_t> rank;
  size_t id = 0;
  for (auto &f : C.BeforeModule)
    for (auto &b : f) {
      rank[&b] = id;
      if (auto *t = C.BasicBlockMapping.lookup(&b))
        rank[t] = id;
      ++id;
    }
  for (auto &f : C.AfterModule)
    for (auto &b : f)
      if (!rank.count(&b))
        rank[&b] = id++;
  for (auto *m : {&C.BeforeModule, &C.AfterModule})
    for (auto &f : *m)
      for (auto &b : f)
        for (auto &p : b.phis()) {
          auto &order = C.PhiOrder[&p];
          order.resize(p.getNumIncomingValues());
          std::iota(order.begin(), order.end(), 0);
          std::stable_sort(order.begin(), order.end(),
                           [&](unsigned i, unsigned j) {
                             return rank.lookup(p.getIncomingBlock(i)) <
                                    rank.lookup(p.getIncomingBlock(j));
                           });
        }
}
} // namespace patch
