#include "Matching/Semantic.h"
#include "Matching/Features.h"
#include "Pairing.h"
#include "llvm/IR/CFG.h"

namespace patch {
namespace {
using BB = const BasicBlock *;
using Inst = const Instruction *;
using Body = SmallVector<Inst, 8>;

bool operand(const PairedModuleContext &c, const Value *a, const Value *b) {
  if (auto *i = dyn_cast<Instruction>(a))
    return c.InstructionMapping.lookup(i) == b;
  if (auto *v = dyn_cast<Argument>(a))
    return isa<Argument>(b) && v->getArgNo() == cast<Argument>(b)->getArgNo() &&
           typeName(v->getType()) == typeName(b->getType());
  if (auto *v = dyn_cast<ConstantInt>(a)) {
    auto *w = dyn_cast<ConstantInt>(b);
    return w && v->getBitWidth() == w->getBitWidth() &&
           v->getValue() == w->getValue();
  }
  return isa<ConstantPointerNull>(a) && isa<ConstantPointerNull>(b) &&
         typeName(a->getType()) == typeName(b->getType());
}

bool agrees(const PairedModuleContext &c, Inst i, Inst t) {
  if (i->getOpcode() != t->getOpcode() ||
      i->getNumOperands() != t->getNumOperands() ||
      i->getRawSubclassOptionalData() != t->getRawSubclassOptionalData() ||
      typeName(i->getType()) != typeName(t->getType()))
    return false;
  if (auto *p = dyn_cast<CmpInst>(i);
      p && p->getPredicate() != cast<CmpInst>(t)->getPredicate())
    return false;
  if (auto *p = dyn_cast<GetElementPtrInst>(i);
      p && typeName(p->getSourceElementType()) !=
               typeName(cast<GetElementPtrInst>(t)->getSourceElementType()))
    return false;
  if (auto *p = dyn_cast<LoadInst>(i);
      p && (!p->isSimple() || !cast<LoadInst>(t)->isSimple() ||
            p->getAlign() != cast<LoadInst>(t)->getAlign()))
    return false;
  for (unsigned k = 0; k < i->getNumOperands(); ++k)
    if (!operand(c, i->getOperand(k), t->getOperand(k)))
      return false;
  return true;
}

// An evaluation slot ends in a conditional branch or supplies the final
// boolean incoming value to a short-circuit PHI. Follow actual CFG edges,
// never function layout or label numbers.
struct Chain {
  SmallVector<BB> slots;
  SmallVector<Inst> roots;
  BB join;
  bool collect(BB j) {
    join = j;
    DenseSet<BB> members;
    for (auto *p : predecessors(j)) {
      if (!isa<BranchInst>(p->getTerminator()) || !members.insert(p).second)
        return false;
    }
    BB head = nullptr;
    for (auto *p : members) {
      if (llvm::none_of(predecessors(p),
                        [&](BB q) { return members.count(q); })) {
        if (head)
          return false;
        head = p;
      }
    }
    BB p = head;
    while (p) {
      if (!members.erase(p) || (!slots.empty() && !p->getSinglePredecessor()))
        return false;
      auto *br = cast<BranchInst>(p->getTerminator());
      const Value *root = nullptr;
      BB next = nullptr;
      if (br->isConditional()) {
        root = br->getCondition();
        auto *other = br->getSuccessor(br->getSuccessor(0) == j ? 1 : 0);
        if (other == j)
          return false;
        if (members.count(other))
          next = other;
      } else {
        for (auto &phi : j->phis())
          if (phi.getType()->isIntegerTy(1)) {
            auto *v = dyn_cast<Instruction>(phi.getIncomingValueForBlock(p));
            if (v && v->getParent() == p) {
              if (root)
                return false;
              root = v;
            }
          }
      }
      auto *i = dyn_cast_or_null<Instruction>(root);
      if (!i || i->getParent() != p)
        return false;
      slots.push_back(p);
      roots.push_back(i);
      p = next;
    }
    return members.empty() && slots.size() > 1;
  }
};

// Require a closed one-to-one permutation. A majority proposes a destination,
// but only a complete, ordered def-use slice can transfer a whole identity.
bool verifyBody(const PairedModuleContext &c, Inst root, Inst target,
                Body &body) {
  BB l = root->getParent(), r = target->getParent();
  SmallPtrSet<Inst, 16> slice;
  SmallVector<Inst> work{root};
  while (!work.empty()) {
    auto *i = work.pop_back_val();
    if (!slice.insert(i).second)
      continue;
    if (!isa<CmpInst, BinaryOperator, CastInst, GetElementPtrInst, LoadInst,
             UnaryOperator, SelectInst>(i))
      return false;
    for (auto &u : i->operands())
      if (auto *d = dyn_cast<Instruction>(u); d && d->getParent() == l)
        work.push_back(d);
  }
  Body right;
  for (auto &i : *r)
    if (!ignored(i) && !i.isTerminator())
      right.push_back(&i);
  for (auto &i : *l)
    if (!ignored(i) && !i.isTerminator()) {
      if (!slice.count(&i) || body.size() >= right.size())
        return false;
      auto *t = right[body.size()];
      if (c.InstructionMapping.lookup(&i) != t || !agrees(c, &i, t))
        return false;
      for (auto *v : {&i, t})
        for (auto *u : v->users()) {
          auto *d = dyn_cast<Instruction>(u);
          if (!d || ignored(*d))
            continue;
          if (d->getParent() != v->getParent() &&
              !(isa<PHINode>(d) && (v == root || v == target)))
            return false;
        }
      body.push_back(&i);
    }
  return body.size() == right.size() && slice.size() == body.size();
}

using Evidence = DenseMap<std::pair<BB, BB>, const BlockCandidate *>;
void reconcile(const Evidence &evidence, PairedModuleContext &c, const Chain &a,
               const Chain &b, detail::Pairing &pairs) {
  if (a.slots.size() != b.slots.size())
    return;
  DenseSet<BB> destinations(b.slots.begin(), b.slots.end());
  DenseSet<BB> occupied, claimed;
  SmallVector<BB> semantic;

  bool changed = false;
  for (unsigned k = 0; k < a.slots.size(); ++k) {
    BB l = a.slots[k], r = b.slots[k];
    if (c.Reordered.count(l) ||
        !destinations.count(c.BasicBlockMapping.lookup(l)))
      return;
    auto *port = evidence.lookup({l, r});
    if (!port || !port->sameControlRole)
      return;
    auto *j = l->getTerminator(), *t = r->getTerminator();
    if (j->getNumSuccessors() != t->getNumSuccessors())
      return;
    if (auto *u = pairs.forward.lookup(j);
        u && !destinations.count(u->getParent()))
      return;
    if (auto *u = pairs.reverse.lookup(t);
        u && !llvm::is_contained(a.slots, u->getParent()))
      return;
    for (unsigned s = 0; s < j->getNumSuccessors(); ++s) {
      auto *x = j->getSuccessor(s), *y = t->getSuccessor(s);
      if (x == a.join) {
        if (y != b.join)
          return;
      } else if (k + 1 < a.slots.size()) {
        if (x != a.slots[k + 1] || y != b.slots[k + 1])
          return;
      } else if (c.BasicBlockMapping.lookup(x) != y)
        return;
    }
    auto *v = pairs.forward.lookup(a.roots[k]);
    if (!v || !destinations.count(v->getParent()) ||
        !claimed.insert(v->getParent()).second)
      return;
    BB dest = v->getParent();
    auto *proposal = evidence.lookup({l, dest});
    if (!proposal || !proposal->majority())
      return;
    Body body;
    if (!llvm::is_contained(b.roots, v) || !verifyBody(c, a.roots[k], v, body))
      return;
    if (!occupied.insert(c.BasicBlockMapping.lookup(l)).second)
      return;
    semantic.push_back(dest);
    changed |= dest != r;
  }
  if (!changed)
    return;
  // Reject repeated equivalent predicates: no unique identity can be inferred
  // from repeated tests of the same SSA operands.
  for (unsigned k = 0; k < a.slots.size(); ++k)
    for (unsigned j = 0; j < k; ++j)
      if (a.roots[k]->isIdenticalTo(a.roots[j]))
        return;
  // Commit atomically after checking ownership of every block and terminator.
  for (unsigned k = 0; k < a.slots.size(); ++k) {
    BB l = a.slots[k], r = b.slots[k], dest = semantic[k];
    pairs.bind(l->getTerminator(), r->getTerminator());
    c.BasicBlockMapping[l] = dest;
    if (dest != r)
      c.Reordered.insert(l);
  }
}
} // namespace
void matchSemanticBlocks(PairedModuleContext &c) {
  detail::Pairing pairs(c.InstructionMapping);
  Evidence evidence;
  for (auto &v : c.Candidates)
    evidence[{v.before, v.after}] = &v;
  for (auto &f : c.BeforeModule)
    for (auto &join : f) {
      if (!join.hasNPredecessorsOrMore(2))
        continue;
      auto *t = c.BasicBlockMapping.lookup(&join);
      if (!t)
        continue;
      Chain a, b;
      if (a.collect(&join) && b.collect(t))
        reconcile(evidence, c, a, b, pairs);
    }
}
const char *placementName(Placement k) {
  switch (k) {
  case Placement::Reorder:
    return "reorder";
  case Placement::Move:
    return "move";
  case Placement::Split:
    return "split";
  case Placement::Merge:
    return "merge";
  case Placement::Uncertain:
    return "uncertain";
  }
  llvm_unreachable("unknown placement");
}
void classifyMoves(PairedModuleContext &c) {
  DenseMap<BB, BB> owner;
  for (auto p : c.BasicBlockMapping)
    owner[p.second] = p.first;
  DenseMap<BB, unsigned> local;
  for (auto p : c.InstructionMapping)
    if (!p.first->isTerminator() &&
        c.BasicBlockMapping.lookup(p.first->getParent()) ==
            p.second->getParent())
      ++local[p.first->getParent()];
  for (auto p : c.InstructionMapping) {
    Inst i = p.first, t = p.second;
    BB l = i->getParent(), r = t->getParent(),
       dest = c.BasicBlockMapping.lookup(l);
    if (i->isTerminator() && i->getNumSuccessors())
      continue;
    if (r == c.controlBlock(l))
      continue;
    unsigned defs = 0, uses = 0;
    for (auto &u : i->operands())
      if (isa<Instruction>(u) &&
          llvm::is_contained(t->operand_values(),
                             c.InstructionMapping.lookup(cast<Instruction>(u))))
        ++defs;
    for (auto *u : i->users())
      if (auto *d = dyn_cast<Instruction>(u))
        if (auto *v = c.InstructionMapping.lookup(d);
            v && llvm::is_contained(v->operand_values(), t))
          ++uses;
    Placement kind = Placement::Uncertain;
    unsigned score = 25;
    if (dest == r && c.Reordered.count(l)) {
      kind = Placement::Reorder;
      score = 100;
    } else if (agrees(c, i, t) && (defs || uses)) {
      if (!owner.count(r) && dest)
        kind = Placement::Split;
      else if (!dest && owner.count(r))
        kind = Placement::Merge;
      else if (dest && owner.count(r) && local.lookup(l) &&
               local.lookup(owner.lookup(r)))
        kind = Placement::Move;
      if (kind != Placement::Uncertain)
        score = defs && uses ? 95 : 80;
    }
    c.Placements[i] = {l, r, dest, kind, score, defs, uses};
  }
}
} // namespace patch
