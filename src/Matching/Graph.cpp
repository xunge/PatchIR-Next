#include "Core/Passes.h"
#include "Matching/Features.h"
#include "llvm/IR/CFG.h"
#include <map>
#include <set>
namespace patch {
namespace {
using Bag = std::map<std::string, unsigned>;
struct Shape {
  unsigned in, out, phis = 0, term;
  Bag ops, calls, constants;
  Shape(const BasicBlock &b)
      : in(pred_size(&b)), out(succ_size(&b)),
        term(b.getTerminator()->getOpcode()) {
    for (auto &i : b)
      if (!ignored(i)) {
        ++ops[i.getOpcodeName()];
        for (auto &u : i.operands())
          if (auto *v = dyn_cast<Constant>(u)) {
            std::string key;
            raw_string_ostream os(key);
            v->printAsOperand(os, true);
            ++constants[key];
          }
        if (isa<PHINode>(i))
          ++phis;
        if (isa<CallBase>(i))
          ++calls[target(i)];
      }
    // Incoming constants distinguish otherwise identical arms of a diamond.
    for (auto *succ : successors(&b))
      for (auto &phi : succ->phis()) {
        auto *v = phi.getIncomingValueForBlock(&b);
        if (isa<Constant>(v)) {
          std::string key;
          raw_string_ostream os(key);
          v->printAsOperand(os, true);
          ++constants["phi:" + key];
        }
      }
  }
  auto key() const {
    return std::tie(in, out, phis, term, ops, calls, constants);
  }
  bool operator<(const Shape &o) const { return key() < o.key(); }
};
using Graph = std::multiset<Shape>;
Graph graph(const Function &f) {
  Graph g;
  for (auto &b : f)
    g.emplace(b);
  return g;
}
bool evidence(const Function &f) {
  unsigned n = 0;
  for (auto &b : f)
    for (auto &i : b)
      if (!ignored(i))
        ++n;
  return n >= 4;
}
int similarity(const Bag &a, const Bag &b) {
  size_t total = 0, both = 0;
  for (auto &[k, v] : a) {
    total += v;
    auto it = b.find(k);
    if (it != b.end())
      both += std::min(v, it->second);
  }
  for (auto &kv : b)
    total += kv.second;
  return total ? 40 * both / total : 20;
}
int score(const Shape &a, const Shape &b) {
  return 10 * (a.in == b.in) + 12 * (a.out == b.out) + 8 * (a.phis == b.phis) +
         25 * (a.term == b.term) + similarity(a.ops, b.ops) +
         similarity(a.calls, b.calls) + similarity(a.constants, b.constants);
}
} // namespace
void FunctionMatchPass::analyze() {
  using Key = std::tuple<std::string, unsigned, unsigned, Graph>;
  std::map<Key, std::vector<const Function *>> left, right;
  auto index = [](auto &table, const Function &f) {
    if (evidence(f))
      table[{typeName(f.getFunctionType()), f.getLinkage(), f.getCallingConv(),
             graph(f)}]
          .push_back(&f);
  };
  // Unnamed functions have no symbol-table entry. Use their ordinal
  // among anonymous definitions only, never a local SSA slot.
  std::vector<const Function *> unnamed;
  for (auto &g : C.AfterModule)
    if (!g.hasName())
      unnamed.push_back(&g);
  size_t anon = 0;
  for (auto &f : C.BeforeModule) {
    if (!f.hasName()) {
      if (anon < unnamed.size())
        C.FunctionMapping[&f] = unnamed[anon++];
      continue;
    }
    if (auto *g = C.AfterModule.getFunction(f.getName()))
      C.FunctionMapping[&f] = g;
    else
      index(left, f);
  }
  for (auto &g : C.AfterModule)
    if (g.hasName() && !C.BeforeModule.getFunction(g.getName()))
      index(right, g);
  for (auto &[k, v] : left)
    if (v.size() == 1 && right[k].size() == 1)
      C.FunctionMapping[v.front()] = right[k].front();
  C.DiffStatistics.functions = C.FunctionMapping.size();
}
void BasicBlockMatchPass::analyze() {
  auto &m = C.BasicBlockMapping;
  for (auto &f : C.BeforeModule) {
    auto *g = C.FunctionMapping.lookup(&f);
    if (!g || f.empty() || g->empty())
      continue;
    DenseSet<const BasicBlock *> used;
    auto pair = [&](auto *a, auto *b) {
      m[a] = b;
      used.insert(b);
    };
    pair(&f.getEntryBlock(), &g->getEntryBlock());
    using Index = std::map<Shape, std::vector<const BasicBlock *>>;
    Index l, r;
    for (auto &b : f)
      if (!m.count(&b))
        l[Shape(b)].push_back(&b);
    for (auto &b : *g)
      if (!used.count(&b))
        r[Shape(b)].push_back(&b);
    for (auto &[k, v] : l)
      if (v.size() == 1 && r[k].size() == 1)
        pair(v[0], r[k][0]);
    // Propagate through mapped edges before considering disconnected
    // candidates.
    bool changed;
    do {
      changed = false;
      for (auto &b : f)
        if (!m.count(&b)) {
          DenseMap<const BasicBlock *, int> votes;
          for (auto *p : predecessors(&b))
            if (auto *q = m.lookup(p)) {
              unsigned j = 0;
              for (auto *t : successors(q)) {
                if (!used.count(t))
                  votes[t] +=
                      20 + 10 * (j < succ_size(p) &&
                                 p->getTerminator()->getSuccessor(j) == &b);
                ++j;
              }
            }
          for (auto *s : successors(&b))
            if (auto *t = m.lookup(s))
              for (auto *p : predecessors(t))
                if (!used.count(p))
                  votes[p] += 20;
          if (votes.empty())
            continue;
          Shape a(b);
          int best = 0;
          const BasicBlock *pick = nullptr;
          bool tie = false;
          for (auto &v : votes) {
            int n = v.second + score(a, Shape(*v.first));
            if (n > best) {
              best = n;
              pick = v.first;
              tie = false;
            } else if (n == best)
              tie = true;
          }
          if (!tie && best >= 80) {
            pair(&b, pick);
            changed = true;
          }
        }
    } while (changed);
    for (auto &b : f)
      if (!m.count(&b)) {
        Shape a(b);
        int best = 69;
        const BasicBlock *pick = nullptr;
        for (auto &t : *g)
          if (!used.count(&t)) {
            int n = score(a, Shape(t));
            if (n > best) {
              best = n;
              pick = &t;
            } else if (n == best && n < 115)
              pick = nullptr; // Exact structural ties retain stable traversal
                              // order.
          }
        if (pick)
          pair(&b, pick);
      }
  }
  C.DiffStatistics.blocks = m.size();
}
} // namespace patch
