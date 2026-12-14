#include "Matching/Features.h"
#include "Pairing.h"
#include "llvm/IR/CFG.h"
#include <deque>
#include <map>
namespace patch::detail {
namespace {
// Debug users have no role in the matching evidence.
Inst soleUser(Inst i) {
  Inst result = nullptr;
  for (auto *u : i->users()) {
    auto *d = dyn_cast<Instruction>(u);
    if (!d || ignored(*d))
      continue;
    if (result)
      return nullptr;
    result = d;
  }
  return result;
}

// Describe the small producer tree behind a decision. Stop at cycles,
// large fan-in, or unknown memory; a truncated tree alone is not an anchor.
bool expression(const Value *v, const MemoryObjects &memory, raw_ostream &os,
                unsigned &remaining) {
  if (!remaining)
    return false;
  --remaining;
  if (auto *g = dyn_cast<GetElementPtrInst>(v); g && g->hasAllZeroIndices())
    return expression(g->getPointerOperand(), memory, os, remaining);
  os << '(' << typeName(v->getType()) << ':';
  if (auto *a = dyn_cast<Argument>(v))
    os << "arg" << a->getArgNo();
  else if (isa<Constant>(v))
    v->printAsOperand(os, false);
  else if (auto *i = dyn_cast<Instruction>(v)) {
    os << i->getOpcodeName();
    if (auto *cmp = dyn_cast<CmpInst>(i))
      os << cmp->getPredicate();
    if (isa<AllocaInst>(i)) {
      unsigned id = memory.root(i);
      if (!id)
        return false;
      os << id;
    } else if (auto *call = dyn_cast<CallBase>(i)) {
      if (!call->getCalledFunction())
        return false;
      os << '@' << target(*i);
    } else {
      if (isa<PHINode>(i) || i->getNumOperands() > 4)
        return false;
      for (auto &u : i->operands())
        if (!expression(u.get(), memory, os, remaining))
          return false;
    }
  } else
    return false;
  os << ')';
  return true;
}
std::string anchor(Inst i, const MemoryObjects &memory) {
  std::string key;
  raw_string_ostream os(key);
  if (auto *c = dyn_cast<CallInst>(i)) {
    auto *u = soleUser(i);
    if (!u || !c->getCalledFunction() || c->getType()->isVoidTy())
      return {};
    os << "call/" << target(*i) << '/' << u->getOpcodeName() << '/'
       << typeName(i->getType());
  } else if (isa<CmpInst>(i)) {
    unsigned remaining = 20;
    if (!expression(i, memory, os, remaining))
      return {};
  } else if (auto *s = dyn_cast<StoreInst>(i)) {
    auto *value = s->getValueOperand();
    auto id = memory.root(s->getPointerOperand());
    if (!id || !isa<Constant>(value))
      return {};
    os << "store/" << memory.path(*s) << '/';
    value->printAsOperand(os, true);
  }
  return key;
}

using Edge = std::pair<Inst, Inst>;
// Repeated predicates can have identical data inputs. Their true and
// false arms often contain distinct already paired effects.
int support(Inst a, Inst b, const Pairing &p) {
  auto *l = dyn_cast_or_null<BranchInst>(soleUser(a));
  auto *r = dyn_cast_or_null<BranchInst>(soleUser(b));
  if (!l || !r || !l->isConditional() || !r->isConditional())
    return 0;
  int score = 0;
  for (unsigned k = 0; k < 2; ++k) {
    unsigned budget = 12;
    for (auto &i : *l->getSuccessor(k)) {
      if (!budget--)
        break;
      if (auto *t = p.forward.lookup(&i);
          t && t->getParent() == r->getSuccessor(k) && !i.isTerminator())
        ++score;
    }
  }
  return score;
}
struct Choice {
  Inst best = nullptr;
  int score = 0;
  void offer(Inst candidate, int s) {
    if (s > score) {
      score = s;
      best = candidate;
    } else if (s == score)
      best = nullptr;
  }
};

// A single selected write can become two mutually exclusive writes.
// Neither arm alone represents the original effect or its outgoing edge.
bool splitWrite(const StoreInst &s, const StoreInst &arm,
                const MemoryObjects &memory) {
  auto *sel = dyn_cast<SelectInst>(s.getValueOperand());
  auto *slot = s.getPointerOperand();
  if (!sel || !s.isSimple() || !arm.isSimple() || !isa<AllocaInst>(slot) ||
      !isa<AllocaInst>(arm.getPointerOperand()) || !memory.root(slot) ||
      memory.root(slot) != memory.root(arm.getPointerOperand()))
    return false;
  auto *x = dyn_cast<ConstantInt>(sel->getTrueValue());
  auto *y = dyn_cast<ConstantInt>(sel->getFalseValue());
  auto *v = dyn_cast<ConstantInt>(arm.getValueOperand());
  auto *exit = dyn_cast_or_null<BranchInst>(s.getNextNonDebugInstruction());
  auto *jump = dyn_cast_or_null<BranchInst>(arm.getNextNonDebugInstruction());
  if (!x || !y || !v || x == y || x->getBitWidth() != v->getBitWidth() ||
      !exit || !exit->isUnconditional() || !jump || !jump->isUnconditional())
    return false;
  for (auto *pred : predecessors(arm.getParent())) {
    auto *br = dyn_cast<BranchInst>(pred->getTerminator());
    if (!br || !br->isConditional())
      continue;
    auto *other =
        br->getSuccessor(br->getSuccessor(0) == arm.getParent() ? 1 : 0);
    auto *end = dyn_cast<BranchInst>(other->getTerminator());
    if (!end || !end->isUnconditional() ||
        end->getSuccessor(0) != jump->getSuccessor(0))
      continue;
    auto *t = dyn_cast_or_null<StoreInst>(end->getPrevNonDebugInstruction());
    if (!t || !t->isSimple() ||
        t->getPointerOperand() != arm.getPointerOperand())
      continue;
    auto *w = dyn_cast<ConstantInt>(t->getValueOperand());
    if (!w || w->getBitWidth() != x->getBitWidth())
      continue;
    if ((x->getValue() == v->getValue() && y->getValue() == w->getValue()) ||
        (y->getValue() == v->getValue() && x->getValue() == w->getValue()))
      return true;
  }
  return false;
}
struct Flow {
  Pairing &pairs;
  const MemoryObjects &memory;
  DenseSet<Inst> fixed;
  std::deque<Edge> queue;
  void accept(Inst a, Inst b) {
    if (fixed.count(a) || fixed.count(b))
      return;
    pairs.bind(a, b);
    fixed.insert(a);
    fixed.insert(b);
    queue.emplace_back(a, b);
  }
  void seed(const Function &f, const Function &g) {
    struct Group {
      List a, b;
    };
    std::map<std::string, Group> groups;
    for (auto *side : {&f, &g})
      for (auto &bb : *side)
        for (auto &i : bb) {
          if (ignored(i))
            continue;
          auto key = anchor(&i, memory);
          if (key.empty())
            continue;
          auto &set = groups[key];
          (side == &f ? set.a : set.b).push_back(&i);
        }
    for (auto &[key, set] : groups) {
      if (set.a.empty() || set.b.empty() || set.a.size() > 16 ||
          set.b.size() > 16)
        continue;
      // Preserve pairs already backed by the same expression.
      for (auto *a : set.a)
        if (auto *b = pairs.forward.lookup(a); llvm::is_contained(set.b, b))
          accept(a, b);
      for (unsigned round = 0; round < 2; ++round) {
        llvm::erase_if(set.a, [&](Inst a) { return fixed.count(a); });
        llvm::erase_if(set.b, [&](Inst b) { return fixed.count(b); });
        if (set.a.size() == 1 && set.b.size() == 1) {
          accept(set.a.front(), set.b.front());
          break;
        }
        DenseMap<Inst, Choice> choices;
        for (auto *a : set.a)
          for (auto *b : set.b) {
            int s = support(a, b, pairs);
            choices[a].offer(b, s);
            choices[b].offer(a, s);
          }
        for (auto *a : set.a)
          if (auto *b = choices[a].best; b && choices[b].best == a)
            accept(a, b);
      }
    }
  }
  // A consumer pair can disambiguate the producers at the same operand
  // position. Do not transfer identity through PHI order or shared uses.
  void backwards(Inst a, Inst b) {
    if (isa<PHINode>(a) || a->isTerminator())
      return;
    for (unsigned n = 0; n < std::min(a->getNumOperands(), b->getNumOperands());
         ++n) {
      const Value *x = a->getOperand(n), *y = b->getOperand(n);
      if (isa<LoadInst>(a)) {
        if (auto *g = dyn_cast<GetElementPtrInst>(x);
            g && g->hasAllZeroIndices() && !isa<GetElementPtrInst>(y))
          x = g->getPointerOperand();
        if (auto *g = dyn_cast<GetElementPtrInst>(y);
            g && g->hasAllZeroIndices() && !isa<GetElementPtrInst>(x))
          y = g->getPointerOperand();
      }
      auto *u = dyn_cast<Instruction>(x);
      auto *v = dyn_cast<Instruction>(y);
      if (!u || !v || u->getOpcode() != v->getOpcode() ||
          isa<AllocaInst, PHINode, CallBase>(u))
        continue;
      if (fixed.count(u) || fixed.count(v) || !soleUser(u) || !soleUser(v))
        continue;
      if (typeName(u->getType()) != typeName(v->getType()))
        continue;
      if (memory.path(*u) != memory.path(*v))
        continue;
      accept(u, v);
    }
  }
  // In the other direction require the same operand position, not merely
  // the same user opcode. The one-user restriction bounds propagation.
  void forwards(Inst a, Inst b) {
    if (a->getType()->isVoidTy())
      return;
    auto *u = soleUser(a), *v = soleUser(b);
    if (!u || !v || fixed.count(u) || fixed.count(v) ||
        u->getOpcode() != v->getOpcode())
      return;
    if (!isa<CmpInst, BranchInst, CastInst>(u))
      return;
    if (isa<CmpInst>(u) &&
        cast<CmpInst>(u)->getPredicate() != cast<CmpInst>(v)->getPredicate())
      return;
    for (unsigned n = 0; n < std::min(u->getNumOperands(), v->getNumOperands());
         ++n)
      if (u->getOperand(n) == a && v->getOperand(n) == b) {
        accept(u, v);
        return;
      }
  }
  void run(const Function &f, const Function &g) {
    seed(f, g);
    while (!queue.empty()) {
      auto [a, b] = queue.front();
      queue.pop_front();
      backwards(a, b);
      forwards(a, b);
    }
    for (auto &bb : f)
      for (auto &i : bb) {
        auto *t = pairs.forward.lookup(&i);
        if (!t)
          continue;
        if (auto *s = dyn_cast<StoreInst>(&i);
            s && isa<StoreInst>(t) &&
            (splitWrite(*s, *cast<StoreInst>(t), memory) ||
             splitWrite(*cast<StoreInst>(t), *s, memory))) {
          pairs.remove(&i);
          auto *jump = i.getNextNonDebugInstruction();
          if (pairs.forward.lookup(jump) == t->getNextNonDebugInstruction())
            pairs.remove(jump);
        } else if (isa<BranchInst>(i) &&
                   i.getNumSuccessors() != t->getNumSuccessors())
          pairs.remove(&i);
        else if (auto *c = dyn_cast<CallBase>(&i);
                 c && target(i) != target(*t) &&
                 typeName(c->getFunctionType()) !=
                     typeName(cast<CallBase>(t)->getFunctionType()))
          pairs.remove(&i);
        else if (isa<LoadInst>(i) &&
                 i.getType()->isPointerTy() != t->getType()->isPointerTy())
          pairs.remove(&i);
      }
  }
};
} // namespace
void checkFlow(const Function &f, const Function &g, Pairing &p,
               const MemoryObjects &m) {
  Flow{p, m, {}, {}}.run(f, g);
}
} // namespace patch::detail
