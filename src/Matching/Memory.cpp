#include "Matching/Memory.h"
#include "Matching/Features.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Operator.h"
#include <map>

namespace patch {
namespace {
// Describe a stack object by how it is initialized and consumed. This
// intentionally does not require source names or debug information.
struct Profile {
  const AllocaInst *slot;
  std::string type;
  std::map<std::string, unsigned> features;
  unsigned total = 0;
  int argument = -1;

  void add(std::string name, unsigned weight = 1) {
    features[name] += weight;
    total += weight;
  }
  explicit Profile(const AllocaInst *a)
      : slot(a), type(typeName(a->getAllocatedType())) {
    for (auto *u : a->users()) {
      auto *i = dyn_cast<Instruction>(u);
      if (!i || ignored(*i))
        continue;
      if (auto *s = dyn_cast<StoreInst>(i)) {
        if (s->getPointerOperand() != a) {
          add("escape");
          continue;
        }
        auto *v = s->getValueOperand();
        if (auto *arg = dyn_cast<Argument>(v)) {
          int pos = arg->getArgNo();
          if (argument == -1)
            argument = pos;
          else if (argument != pos)
            argument = -2;
          add("arg" + std::to_string(pos), 5);
        } else if (auto *d = dyn_cast<Instruction>(v)) {
          // Ignore integer promotion between a computation and the slot.
          if (isa<CastInst>(d))
            if (auto *src = dyn_cast<Instruction>(d->getOperand(0)))
              d = src;
          add(std::string("write:") + d->getOpcodeName() + ":" + target(*d), 2);
        } else {
          std::string s;
          raw_string_ostream os(s);
          v->printAsOperand(os, false);
          add("const:" + s, 2);
        }
      } else if (isa<LoadInst>(i)) {
        add("read");
        for (auto &use : i->uses())
          if (auto *user = dyn_cast<Instruction>(use.getUser())) {
            if (ignored(*user))
              continue;
            std::string key = std::string("read:") + user->getOpcodeName() +
                              ":" + std::to_string(use.getOperandNo()) + ":" +
                              target(*user);
            if (auto *cmp = dyn_cast<CmpInst>(user))
              key += ":" + std::to_string(cmp->getPredicate());
            add(key, 2);
          }
      } else
        add(std::string(i->getOpcodeName()) + ":" + target(*i));
    }
  }
};

int similarity(const Profile &a, const Profile &b) {
  if (a.slot->getAddressSpace() != b.slot->getAddressSpace())
    return -1;
  if (a.argument >= 0 && b.argument >= 0 && a.argument != b.argument)
    return -1;
  bool same = a.type == b.type;
  if (!same && !(a.slot->getAllocatedType()->isIntegerTy() &&
                 b.slot->getAllocatedType()->isIntegerTy()))
    return -1;
  unsigned common = 0;
  for (auto &[k, n] : a.features) {
    auto it = b.features.find(k);
    if (it != b.features.end())
      common += std::min(n, it->second);
  }
  unsigned total = a.total + b.total;
  return (same ? 15 : 0) +
         (a.argument >= 0 && a.argument == b.argument ? 60 : 0) +
         (total ? int(200ULL * common / total) : 0);
}

struct Best {
  int score = -1, second = -1;
  size_t index = 0;
  void offer(int s, size_t j) {
    if (s > score) {
      second = score;
      score = s;
      index = j;
    } else
      second = std::max(second, s);
  }
  bool clear() const { return score >= 65 && score - second >= 8; }
};
std::vector<Profile> slots(const Function &f) {
  std::vector<Profile> out;
  for (auto &i : f.getEntryBlock())
    if (auto *a = dyn_cast<AllocaInst>(&i))
      if (a->isStaticAlloca())
        out.emplace_back(a);
  return out;
}
} // namespace

MemoryObjects::MemoryObjects(const Function &f, const Function &g,
                             Map<Instruction> &pairs) {
  auto a = slots(f), b = slots(g);
  Map<Instruction> chosen;
  DenseSet<const Instruction *> used;
  // Distinguish slots with the same read/write histogram by the local
  // alignment of individual accesses. One contact alone is not decisive.
  DenseMap<std::pair<const Value *, const Value *>, unsigned> votes;
  for (auto &x : a)
    for (auto *u : x.slot->users()) {
      auto *access = dyn_cast<Instruction>(u);
      if (!access)
        continue;
      auto *other = pairs.lookup(access);
      if (!other || access->getOpcode() != other->getOpcode())
        continue;
      if (isa<LoadInst>(access))
        ++votes[{x.slot, other->getOperand(0)}];
      if (auto *s = dyn_cast<StoreInst>(access))
        if (s->getPointerOperand() == x.slot)
          ++votes[{x.slot, other->getOperand(1)}];
    }
  // Two mutually best slots can reveal a third previously ambiguous slot.
  // Bound candidate enumeration and the number of reconsideration rounds.
  if (!b.empty() && a.size() <= 65536 / b.size()) {
    for (unsigned round = 0; round < 4; ++round) {
      std::vector<Best> left(a.size()), right(b.size());
      for (size_t i = 0; i < a.size(); ++i) {
        if (chosen.count(a[i].slot))
          continue;
        for (size_t j = 0; j < b.size(); ++j) {
          if (used.count(b[j].slot))
            continue;
          int s = similarity(a[i], b[j]);
          if (s >= 0) {
            auto n = votes.lookup({a[i].slot, b[j].slot});
            if (n >= 2)
              s += std::min(30u, 6 * n);
          }
          left[i].offer(s, j);
          right[j].offer(s, i);
        }
      }
      auto previous = chosen.size();
      for (size_t i = 0; i < a.size(); ++i) {
        auto best = left[i];
        if (!best.clear())
          continue;
        auto back = right[best.index];
        if (!back.clear() || back.index != i)
          continue;
        auto *t = b[best.index].slot;
        chosen[a[i].slot] = t;
        used.insert(t);
      }
      if (chosen.size() == previous)
        break;
    }
  }
  DenseMap<const Instruction *, const Profile *> profiles;
  for (auto &x : b)
    profiles[x.slot] = &x;
  for (auto &x : a) {
    auto *t = pairs.lookup(x.slot);
    if (!t)
      continue;
    auto *y = profiles.lookup(t);
    if (y && !used.count(t) && !chosen.count(x.slot) &&
        similarity(x, *y) >= 0) {
      chosen[x.slot] = t;
      used.insert(t);
    }
    pairs.erase(x.slot);
  }
  // A static slot may have been aligned to a dynamic alloca in the same block.
  for (auto &i : f.getEntryBlock())
    if (isa<AllocaInst>(i) && used.count(pairs.lookup(&i)))
      pairs.erase(&i);
  unsigned next = 1;
  for (auto &x : a) {
    ids[x.slot] = next++;
    if (auto *t = chosen.lookup(x.slot)) {
      pairs[x.slot] = t;
      ids[t] = ids.lookup(x.slot);
    }
  }
  for (auto &x : b)
    if (!ids.count(x.slot))
      ids[x.slot] = next++;
}
unsigned MemoryObjects::root(const Value *v) const {
  return v->getType()->isPointerTy() ? ids.lookup(getUnderlyingObject(v)) : 0;
}
std::string MemoryObjects::path(const Instruction &i) const {
  const Value *ptr = nullptr;
  if (auto *l = dyn_cast<LoadInst>(&i))
    ptr = l->getPointerOperand();
  if (auto *s = dyn_cast<StoreInst>(&i))
    ptr = s->getPointerOperand();
  if (auto *g = dyn_cast<GetElementPtrInst>(&i))
    ptr = g->getPointerOperand();
  if (!ptr)
    return {};
  std::string key;
  raw_string_ostream os(key);
  if (unsigned id = root(ptr))
    os << "slot" << id;
  else if (auto *v = dyn_cast<GlobalValue>(getUnderlyingObject(ptr)))
    os << "global:" << v->getName();
  else if (auto *v = dyn_cast<Argument>(getUnderlyingObject(ptr)))
    os << "arg" << v->getArgNo();
  else
    return {};
  for (unsigned k = 0; k < 6; ++k) {
    auto *g = dyn_cast<GEPOperator>(ptr->stripPointerCastsSameRepresentation());
    if (!g)
      break;
    os << '/' << typeName(g->getSourceElementType());
    for (auto &idx : g->indices()) {
      os << ':';
      if (auto *c = dyn_cast<ConstantInt>(idx))
        os << c->getValue();
      else
        os << '?';
    }
    ptr = g->getPointerOperand();
  }
  return key;
}
} // namespace patch
