#include "Matching/BlockRefine.h"
#include "Matching/Features.h"
#include "Pairing.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Dominators.h"
#include <deque>
#include <map>
namespace patch {
namespace {
using BB = const BasicBlock *;
using Inst = const Instruction *;
struct Features {
  bool entry, ret, header, latch, merge, bridge, exiting, exitBlock;
  unsigned size = 0;
  Features(BB b, const LoopInfo &li)
      : entry(b->isEntryBlock()), ret(isa<ReturnInst>(b->getTerminator())),
        header(li.isLoopHeader(b)),
        latch(li.getLoopFor(b) && li.getLoopFor(b)->isLoopLatch(b)),
        merge(pred_size(b) > 1), bridge(trampoline(b)), exiting(false),
        exitBlock(false) {
    if (auto *loop = li.getLoopFor(b))
      exiting = loop->isLoopExiting(b);
    for (auto *p : predecessors(b))
      if (auto *loop = li.getLoopFor(p); loop && !loop->contains(b))
        exitBlock = true;
    for (auto &i : *b)
      if (!ignored(i) && !i.isTerminator())
        ++size;
  }
};
struct GraphInfo {
  DenseMap<BB, unsigned> index;
  std::vector<BB> blocks;
  std::vector<Features> roles;
  std::vector<unsigned> returns;
  GraphInfo(const Function &f) {
    // LLVM analysis construction requires a mutable reference but does not edit
    // IR.
    DominatorTree dom(const_cast<Function &>(f));
    LoopInfo loops(dom);
    for (auto &bb : f) {
      unsigned i = blocks.size();
      index[&bb] = i;
      blocks.push_back(&bb);
      roles.emplace_back(&bb, loops);
      if (roles.back().ret)
        returns.push_back(i);
    }
  }
};
struct Weight {
  unsigned right;
  int score;
};
// Sparse maximum weight assignment. Insert one row at a time, allowing
// alternating paths to reassign earlier rows, with a free unmatched exit.
std::vector<int> assign(const std::vector<std::vector<Weight>> &graph,
                        size_t n) {
  std::vector<int> left(graph.size(), -1), owner(n, -1), cost(graph.size());
  for (int start = 0; start < int(graph.size()); ++start) {
    if (graph[start].empty())
      continue;
    DenseMap<int, int> gain, parent, via;
    gain[start] = 0;
    std::deque<int> q{start};
    int best = 0, end = start, target = -1;
    while (!q.empty()) {
      int u = q.front();
      q.pop_front();
      if (gain[u] > best) {
        best = gain[u];
        end = u;
        target = -1;
      }
      for (auto edge : graph[u]) {
        int v = owner[edge.right], g = gain[u] + edge.score;
        if (v < 0) {
          if (g > best) {
            best = g;
            end = u;
            target = edge.right;
          }
        } else if (!gain.count(v) || g - cost[v] > gain[v]) {
          gain[v] = g - cost[v];
          parent[v] = u;
          via[v] = edge.right;
          q.push_back(v);
        }
      }
    }
    for (;;) {
      left[end] = target;
      if (target >= 0) {
        owner[target] = end;
        for (auto e : graph[end])
          if (int(e.right) == target)
            cost[end] = e.score;
      }
      if (end == start)
        break;
      target = via[end];
      end = parent[end];
    }
  }
  return left;
}
bool supported(const PairedModuleContext &c, Inst i, Inst t) {
  if (i->getOpcode() != t->getOpcode() ||
      i->getNumOperands() != t->getNumOperands() || target(*i) != target(*t))
    return false;
  if (auto *cmp = dyn_cast<CmpInst>(i);
      cmp && cmp->getPredicate() != cast<CmpInst>(t)->getPredicate())
    return false;
  for (unsigned k = 0; k < i->getNumOperands(); ++k) {
    auto *u = i->getOperand(k), *v = t->getOperand(k);
    if (auto *d = dyn_cast<Instruction>(u)) {
      if (c.InstructionMapping.lookup(d) != v)
        return false;
    } else if (auto *a = dyn_cast<Argument>(u)) {
      if (!isa<Argument>(v) || a->getArgNo() != cast<Argument>(v)->getArgNo())
        return false;
    } else if (auto *k = dyn_cast<ConstantInt>(u)) {
      auto *l = dyn_cast<ConstantInt>(v);
      if (!l || k->getBitWidth() != l->getBitWidth() ||
          k->getValue() != l->getValue())
        return false;
    } else if (u->getValueID() != v->getValueID())
      return false;
  }
  return true;
}
const StoreInst *returnStore(BB b) {
  auto *j = dyn_cast<BranchInst>(b->getTerminator());
  if (!j || j->isConditional())
    return nullptr;
  auto *ret = dyn_cast<ReturnInst>(j->getSuccessor(0)->getTerminator());
  auto *load =
      ret ? dyn_cast_or_null<LoadInst>(ret->getReturnValue()) : nullptr;
  auto *s = dyn_cast_or_null<StoreInst>(j->getPrevNonDebugInstruction());
  if (!load || !s || !s->isSimple() ||
      s->getPointerOperand() != load->getPointerOperand())
    return nullptr;
  return s;
}
bool sameReturn(const PairedModuleContext &c, BB l, BB r) {
  auto *s = returnStore(l), *t = returnStore(r);
  if (!s || !t)
    return false;
  auto *slot = dyn_cast<AllocaInst>(s->getPointerOperand());
  if (!slot || c.InstructionMapping.lookup(slot) != t->getPointerOperand())
    return false;
  if (auto *v = dyn_cast<Constant>(s->getValueOperand()))
    return c.InstructionMapping.lookup(s) == t &&
           v->getValueID() == t->getValueOperand()->getValueID();
  return isa<LoadInst, CallBase>(s->getValueOperand()) &&
         isa<LoadInst, CallBase>(t->getValueOperand());
}
void refine(PairedModuleContext &c, const Function &f, const Function &g) {
  GraphInfo a(f), b(g);
  auto &prior = c.InitialBlocks;
  struct Evidence {
    unsigned votes = 0, strong = 0;
    bool latchArm = false;
  };
  std::vector<std::map<unsigned, Evidence>> options(f.size());
  std::vector<unsigned> from(f.size()), to(g.size());
  for (auto &bb : f) {
    unsigned x = a.index.lookup(&bb);
    auto &row = options[x];
    if (auto *old = prior.lookup(&bb))
      row[b.index.lookup(old)];
    for (auto &i : bb)
      if (auto *t = c.InstructionMapping.lookup(&i)) {
        unsigned y = b.index.lookup(t->getParent());
        auto &e = row[y];
        if (!i.isTerminator()) {
          if (!e.votes++) {
            ++from[x];
            ++to[y];
          }
          if (supported(c, &i, t))
            ++e.strong;
        }
      }
    if (returnStore(&bb) && g.size() <= 1024)
      for (auto &dest : g)
        if (sameReturn(c, &bb, &dest))
          row[b.index.lookup(&dest)];
    if (a.roles[x].ret && a.returns.size() == 1 && b.returns.size() == 1)
      row[b.returns.front()];
    // A pure bridge is best identified from its destination, not its position
    // among otherwise identical incoming branches.
    if (a.roles[x].bridge)
      if (auto *dest = prior.lookup(bb.getTerminator()->getSuccessor(0)))
        for (auto *p : predecessors(dest))
          if (trampoline(p))
            row[b.index.lookup(p)];
  }
  // A loop update may move above a guard, leaving just an empty arm
  // leading into the latch. Require a matched sibling, an independently
  // supported latch, and one remaining computed write on the opposite side.
  for (unsigned x = 0; x < a.blocks.size(); ++x) {
    auto *l = a.blocks[x];
    if (!a.roles[x].latch)
      continue;
    auto *back = c.InstructionMapping.lookup(l->getTerminator());
    if (!back)
      continue;
    auto *r = back->getParent();
    unsigned y = b.index.lookup(r);
    if (!b.roles[y].latch || options[x][y].strong < 2)
      continue;
    DenseSet<BB> accounted;
    SmallVector<BB> updates, empty;
    for (auto *p : predecessors(l)) {
      auto *j = dyn_cast<BranchInst>(p->getTerminator());
      if (!j || j->isConditional())
        continue;
      if (auto *t = c.InstructionMapping.lookup(j)) {
        if (isa<BranchInst>(t) && t->getNumSuccessors() == 1 &&
            t->getSuccessor(0) == r)
          accounted.insert(t->getParent());
      } else if (auto *store = dyn_cast_or_null<StoreInst>(
                     j->getPrevNonDebugInstruction());
                 store && store->isSimple() &&
                 isa<Instruction>(store->getValueOperand()) && !prior.count(p))
        updates.push_back(p);
    }
    for (auto *p : predecessors(r))
      if (trampoline(p) && !accounted.count(p))
        empty.push_back(p);
    if (!accounted.empty() && updates.size() == 1 && empty.size() == 1 &&
        accounted.size() + 1 == pred_size(r))
      options[a.index.lookup(updates.front())][b.index.lookup(empty.front())]
          .latchArm = true;
  }
  std::vector<std::vector<Weight>> graph(f.size());
  for (unsigned x = 0; x < a.blocks.size(); ++x) {
    auto *l = a.blocks[x];
    auto &u = a.roles[x];
    int first = 0, second = 0;
    for (auto [y, e] : options[x]) {
      auto *r = b.blocks[y];
      auto &v = b.roles[y];
      if (e.votes && (from[x] > 1 || to[y] > 1))
        c.BlockLineage.push_back({l, r, e.votes, from[x] > 1, to[y] > 1});
      BlockCandidate z{l, r, 0, 0, 0, 0, 0, 0, 0, ""};
      z.votes = e.votes;
      z.strong = e.strong;
      z.sourceSize = u.size;
      z.targetSize = v.size;
      z.sameControlRole = u.entry == v.entry && u.ret == v.ret &&
                          u.header == v.header && u.latch == v.latch &&
                          u.merge == v.merge && u.exiting == v.exiting &&
                          u.exitBlock == v.exitBlock;
      bool old = prior.lookup(l) == r;
      bool exit = u.ret && v.ret && a.returns.size() == 1 &&
                  b.returns.size() == 1 && (old || !u.size || !v.size);
      bool returns = sameReturn(c, l, r);
      bool loop = (u.header && v.header) || (u.latch && v.latch);
      bool whole = e.strong >= 2 && 2 * e.strong >= std::max(u.size, v.size);
      bool tail =
          c.InstructionMapping.lookup(l->getTerminator()) == r->getTerminator();
      bool exactReturn =
          u.ret && v.ret && tail &&
          supported(c, l->getTerminator(), r->getTerminator()) &&
          (whole ||
           (!u.size && !v.size &&
            isa_and_nonnull<ConstantInt>(
                cast<ReturnInst>(l->getTerminator())->getReturnValue())));
      z.initial = old ? 44 : 0;
      z.instructions = std::min(36u, 6 * e.strong);
      for (auto *p : predecessors(l))
        if (auto *q = prior.lookup(p);
            q && llvm::is_contained(successors(q), r))
          ++z.predecessors;
      for (auto *p : successors(l))
        if (llvm::is_contained(successors(r), prior.lookup(p)))
          ++z.successors;
      z.terminator = tail ? 10 : 0;
      z.role = (u.merge && v.merge ? 4 : 0) + (loop ? 15 : 0) + (exit ? 90 : 0);
      if (u.bridge && v.bridge && z.successors)
        z.role += 55;
      if (whole && tail && !old)
        z.role += 28 + (z.successors >= 2 ? 12 : 0);
      if (e.latchArm)
        z.role += 75;
      if (returns)
        z.role += 85;
      if (exactReturn)
        z.role += 95;
      if (old && e.strong && isa<CallBase>(l->getFirstNonPHIOrDbg()) &&
          c.InstructionMapping.lookup(l->getFirstNonPHIOrDbg()) ==
              r->getFirstNonPHIOrDbg())
        z.role += 18;
      if (u.entry && v.entry)
        z.role += 200;
      int score = z.initial + z.instructions + z.terminator + z.role +
                  std::min(10, 5 * z.predecessors) +
                  std::min(12, 6 * z.successors);
      z.provenance = old ? "initial" : "instruction";
      if (e.latchArm)
        z.provenance = "latch-arm";
      if (returns)
        z.provenance = "return-store";
      if (exactReturn)
        z.provenance = "return-value";
      if (exit)
        z.provenance = "unique-return";
      if (loop)
        z.provenance = "loop";
      if (u.bridge && v.bridge)
        z.provenance = "bridge";
      if (u.entry != v.entry ||
          (!old && !e.latchArm && !exactReturn && !returns && !exit && !whole &&
           !(u.bridge && v.bridge && z.successors) &&
           !(tail && e.strong && loop)))
        score = 0;
      if (u.ret != v.ret && u.bridge && !u.entry)
        score = 0;
      if (score > 0) {
        graph[x].push_back({y, score});
        if (score > first) {
          second = first;
          first = score;
        } else
          second = std::max(second, score);
      }
      z.confidence = score;
      c.Candidates.push_back(z);
    }
    if (first && first - second < 6)
      graph[x].clear();
  }
  auto solution = assign(graph, g.size());
  for (unsigned x = 0; x < solution.size(); ++x) {
    c.BasicBlockMapping.erase(a.blocks[x]);
    if (solution[x] >= 0)
      c.BasicBlockMapping[a.blocks[x]] = b.blocks[solution[x]];
  }
}
} // namespace
void revalidateBlocks(PairedModuleContext &c) {
  c.ValueMapping.clear();
  c.PhiOrder.clear();
  for (auto &f : c.BeforeModule)
    if (auto *g = c.FunctionMapping.lookup(&f); g && !f.empty() && !g->empty())
      refine(c, f, *g);
}
void finalizeInstructions(PairedModuleContext &c) {
  detail::Pairing pairs(c.InstructionMapping);
  DenseSet<BB> latchArms;
  for (auto &v : c.Candidates)
    if (v.provenance == "latch-arm" &&
        c.BasicBlockMapping.lookup(v.before) == v.after)
      latchArms.insert(v.before);
  SmallVector<Inst> discard;
  DenseSet<Inst> affected;
  auto invalid = [&](Inst i, Inst t) {
    if (supported(c, i, t))
      return false;
    if (auto *s = dyn_cast<StoreInst>(i); s && isa<StoreInst>(t))
      if (auto *v = dyn_cast<Instruction>(s->getValueOperand());
          v && c.InstructionMapping.lookup(v) ==
                   cast<StoreInst>(t)->getValueOperand())
        return false;
    return true;
  };
  for (auto &pair : c.InstructionMapping) {
    auto *i = pair.first, *t = pair.second;
    auto *b = i->getParent();
    if (c.InitialBlocks.lookup(b) != t->getParent() ||
        c.BasicBlockMapping.lookup(b) == t->getParent())
      continue;
    // Retain independently corroborated moved definitions, not stale local
    // substitutions. PHI and SSA maps are rebuilt only after this phase.
    if (auto *j = dyn_cast<BranchInst>(i); j && j->isUnconditional()) {
      if (!isa<BranchInst>(t) || t->getNumSuccessors() != 1 ||
          c.BasicBlockMapping.lookup(j->getSuccessor(0)) != t->getSuccessor(0))
        discard.push_back(i);
    } else {
      affected.insert(i);
      if (invalid(i, t))
        discard.push_back(i);
    }
  }
  while (!discard.empty()) {
    auto *i = discard.pop_back_val();
    if (!pairs.forward.count(i))
      continue;
    pairs.remove(i);
    for (auto *u : i->users())
      if (auto *v = dyn_cast<Instruction>(u); v && affected.count(v))
        if (auto *t = pairs.forward.lookup(v); t && invalid(v, t))
          discard.push_back(v);
  }
  for (auto &f : c.BeforeModule)
    for (auto &bb : f) {
      auto *t = c.BasicBlockMapping.lookup(&bb);
      auto *jump = dyn_cast<BranchInst>(bb.getTerminator());
      if (!jump || !jump->isUnconditional())
        continue;
      auto *dest = c.BasicBlockMapping.lookup(jump->getSuccessor(0));
      if (!dest)
        continue;
      auto *prev = jump->getPrevNonDebugInstruction();
      auto *paired = prev ? pairs.forward.lookup(prev) : nullptr;
      if (t && sameReturn(c, &bb, t)) {
        paired = returnStore(t);
        pairs.bind(prev, paired);
      }
      if (!t)
        continue;
      auto *other = dyn_cast<BranchInst>(t->getTerminator());
      if (!other || !other->isUnconditional() || other->getSuccessor(0) != dest)
        continue;
      if (latchArms.count(&bb) && !pairs.forward.count(jump) &&
          !pairs.reverse.count(other)) {
        pairs.bind(jump, other);
        continue;
      }
      if ((trampoline(&bb) && trampoline(t)) ||
          (paired && other->getPrevNonDebugInstruction() == paired))
        pairs.bind(jump, other);
    }
  SmallVector<Inst> stale;
  for (auto &p : c.MovedDefinitions)
    if (pairs.forward.count(p.first) || pairs.reverse.count(p.second) ||
        c.BasicBlockMapping.lookup(p.first->getParent()) !=
            p.second->getParent())
      stale.push_back(p.first);
  for (auto *i : stale)
    c.MovedDefinitions.erase(i);
}
} // namespace patch
