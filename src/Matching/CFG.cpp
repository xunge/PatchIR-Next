#include "Matching/CFG.h"
#include "Matching/Features.h"
#include "llvm/IR/CFG.h"
#include <map>
namespace patch {
using BB = const BasicBlock *;
bool trampoline(BB b) {
  auto *br = dyn_cast<BranchInst>(b->getTerminator());
  if (!br || br->isConditional() || b->hasAddressTaken() || b->isEHPad())
    return false;
  for (auto &i : *b)
    if (&i != br && !ignored(i))
      return false;
  return true;
}
namespace {
using Inst = const Instruction *;
const Value *condition(Inst i) {
  if (auto *b = dyn_cast<BranchInst>(i); b && b->isConditional())
    return b->getCondition();
  if (auto *s = dyn_cast<SwitchInst>(i))
    return s->getCondition();
  return nullptr;
}
bool sameCondition(const PairedModuleContext &c, const Value *l,
                   const Value *r) {
  if (!l || !r)
    return l == r;
  if (auto *u = dyn_cast<Instruction>(l))
    return c.InstructionMapping.lookup(u) == r;
  if (auto *u = dyn_cast<Argument>(l))
    return isa<Argument>(r) && cast<Argument>(r)->getArgNo() == u->getArgNo();
  if (auto *u = dyn_cast<ConstantInt>(l))
    return isa<ConstantInt>(r) &&
           u->getBitWidth() == cast<ConstantInt>(r)->getBitWidth() &&
           u->getValue() == cast<ConstantInt>(r)->getValue();
  if (!isa<Constant>(l) || !isa<Constant>(r))
    return false;
  auto text = [](const Value *v) {
    std::string s;
    raw_string_ostream os(s);
    v->printAsOperand(os, true);
    return s;
  };
  return text(l) == text(r);
}
EdgeSide side(Inst i, unsigned index) {
  EdgeSide s{i->getParent(),
             i->getSuccessor(index),
             i->getSuccessor(index),
             condition(i),
             index,
             0};
  SmallPtrSet<BB, 8> seen;
  while (trampoline(s.canonical)) {
    if (!seen.insert(s.canonical).second) {
      s.canonical = s.direct;
      s.depth = 0;
      break;
    }
    BB next = s.canonical->getTerminator()->getSuccessor(0);
    if (!next->phis().empty() || next->isEHPad())
      break;
    s.canonical = next;
    ++s.depth;
  }
  return s;
}
// Detect a change of control role even when the provisional graph alignment
// gave the targets identical names. Ordinary edits inside a block do not count.
bool changedRole(const PairedModuleContext &c, BB l, BB r) {
  if (trampoline(l) != trampoline(r)) {
    // A formerly empty join can gain work and still be the same join.
    if (!(pred_size(l) > 1 && pred_size(r) > 1 &&
          isa<BranchInst>(l->getTerminator()) &&
          isa<BranchInst>(r->getTerminator()) &&
          l->getTerminator()->getNumSuccessors() == 1 &&
          r->getTerminator()->getNumSuccessors() == 1))
      return true;
  }
  auto phiJoin = [](BB b) { return !b->phis().empty() && pred_size(b) > 1; };
  auto writeArm = [](BB b) { return isa<StoreInst>(b->getFirstNonPHIOrDbg()); };
  if (phiJoin(l) != phiJoin(r) &&
      ((phiJoin(l) && writeArm(r)) || (phiJoin(r) && writeArm(l))))
    return true;
  // A newly inserted guard can displace the old initialization into an arm.
  auto *newBr = dyn_cast<BranchInst>(r->getTerminator());
  if (newBr && newBr->isConditional() && isa<BranchInst>(l->getTerminator())) {
    auto *entry = l->getFirstNonPHIOrDbg();
    auto *mapped = c.InstructionMapping.lookup(entry);
    if (mapped && isa<StoreInst>(entry) && mapped->getParent() != r &&
        !isa<StoreInst>(r->getFirstNonPHIOrDbg()))
      return true;
  }
  return false;
}
std::string edgeKey(Inst i, unsigned k) {
  if (auto *sw = dyn_cast<SwitchInst>(i)) {
    if (!k)
      return "default";
    std::string key;
    raw_string_ostream os(key);
    (sw->case_begin() + (k - 1))->getCaseValue()->printAsOperand(os, true);
    return key;
  }
  return std::to_string(k);
}
} // namespace
std::string CFGEdge::change() const {
  if (!before.source)
    return "Added";
  if (!after.source)
    return "Deleted";
  std::string s;
  if (directChanged)
    s += "Direct ";
  if (canonicalChanged)
    s += "Canonical ";
  if (trampolineChanged)
    s += "Trampoline ";
  if (!conditionMapped)
    s += "Condition ";
  if (s.empty())
    return "Unchanged";
  s.pop_back();
  return s;
}
void matchEdges(PairedModuleContext &c) {
  c.Edges.clear();
  c.EdgeEdits.clear();
  DenseSet<Inst> used;
  auto add = [&](EdgeSide a, EdgeSide b) {
    CFGEdge e{a, b};
    if (a.source && b.source) {
      e.conditionMapped = sameCondition(c, a.condition, b.condition);
      auto different = [&](BB x, BB y) {
        return c.controlBlock(x) != y || changedRole(c, x, y);
      };
      e.sourceReordered = c.Reordered.count(a.source) &&
                          c.BasicBlockMapping.lookup(a.source) != b.source;
      e.targetReordered = c.Reordered.count(a.direct) &&
                          c.BasicBlockMapping.lookup(a.direct) != b.direct;
      e.trampolineChanged = a.depth != b.depth;
      e.directChanged = different(a.direct, b.direct);
      e.canonicalChanged = different(a.canonical, b.canonical);
      e.confidence = c.controlBlock(a.source) == b.source ? 95 : 75;
      if (e.directChanged || !e.conditionMapped)
        c.EdgeEdits.insert(a.source->getTerminator());
    } else
      e.confidence = 100;
    c.Edges.push_back(e);
  };
  for (auto &f : c.BeforeModule)
    for (auto &block : f) {
      Inst l = block.getTerminator();
      if (!isa<BranchInst, SwitchInst>(l))
        continue;
      auto *r = c.InstructionMapping.lookup(l);
      if (!r || l->getOpcode() != r->getOpcode() ||
          (isa<BranchInst>(l) &&
           l->getNumSuccessors() != r->getNumSuccessors()))
        r = nullptr;
      std::map<std::string, unsigned> keys;
      if (r) {
        used.insert(r);
        for (unsigned k = 0; k < r->getNumSuccessors(); ++k)
          keys[edgeKey(r, k)] = k;
      }
      for (unsigned k = 0; k < l->getNumSuccessors(); ++k) {
        auto it = keys.find(edgeKey(l, k));
        add(side(l, k), it == keys.end() ? EdgeSide{} : side(r, it->second));
        if (it != keys.end())
          keys.erase(it);
      }
      for (auto &kv : keys)
        add({}, side(r, kv.second));
    }
  for (auto &f : c.AfterModule)
    for (auto &block : f) {
      Inst r = block.getTerminator();
      if (!used.count(r) && isa<BranchInst, SwitchInst>(r))
        for (unsigned k = 0; k < r->getNumSuccessors(); ++k)
          add({}, side(r, k));
    }
}
} // namespace patch
