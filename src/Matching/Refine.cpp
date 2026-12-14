#include "Matching/Refine.h"
#include "Matching/Features.h"
#include "Matching/Memory.h"
#include "Pairing.h"
#include "llvm/ADT/StringMap.h"
#include <array>
#include <map>

namespace patch {
namespace {
using namespace detail;
// This key identifies candidates only. It deliberately omits successor
// labels, since adding a guard often changes precisely those labels.
std::string shape(const Instruction &i, const MemoryObjects &objects) {
  std::string key;
  raw_string_ostream s(key);
  s << i.getOpcodeName() << ':' << typeName(i.getType()) << ':' << target(i)
    << ':' << i.getRawSubclassOptionalData() << ":" << objects.path(i);
  if (auto *cmp = dyn_cast<CmpInst>(&i))
    s << ':' << cmp->getPredicate();
  if (auto *g = dyn_cast<GetElementPtrInst>(&i))
    s << ':' << typeName(g->getSourceElementType());
  for (auto &u : i.operands()) {
    auto *v = u.get();
    s << '|' << typeName(v->getType()) << '=';
    if (auto *d = dyn_cast<Instruction>(v))
      s << d->getOpcodeName();
    else if (auto *a = dyn_cast<Argument>(v))
      s << a->getArgNo();
    else if (isa<Constant>(v))
      v->printAsOperand(s, false);
  }
  return key;
}

struct Region {
  List inst;
  std::vector<unsigned> token;
  Region(const Function &f, StringMap<unsigned> &dictionary,
         const MemoryObjects &objects) {
    for (auto &bb : f)
      for (auto &i : bb)
        if (!ignored(i)) {
          inst.push_back(&i);
          token.push_back(
              dictionary.try_emplace(shape(i, objects), dictionary.size() + 1)
                  .first->second);
        }
  }
};

// Index fixed-width runs, not a Cartesian product of blocks. Never join
// instructions merely because their blocks are adjacent in the module.
using Key = std::array<unsigned, 8>;
struct Occurrences {
  unsigned count[2] = {};
  size_t offset[2] = {};
};
void crossBlock(const Function &left, const Function &right, Pairing &pairs,
                const MemoryObjects &objects) {
  if (left.size() == 1 && right.size() == 1)
    return;
  StringMap<unsigned> dict;
  Region a(left, dict, objects), b(right, dict, objects);
  DenseSet<Inst> locked;
  for (unsigned width : {8u, 5u, 3u, 1u}) {
    std::map<Key, Occurrences> index;
    auto collect = [&](const Region &r, unsigned side) {
      for (size_t i = 0; i + width <= r.inst.size(); ++i) {
        auto *first = r.inst[i];
        if (first->getParent() != r.inst[i + width - 1]->getParent())
          continue;
        if (width == 1 && !isa<ReturnInst>(first))
          continue;
        Key key{};
        std::copy_n(r.token.begin() + i, width, key.begin());
        auto &entry = index[key];
        ++entry.count[side];
        entry.offset[side] = i;
      }
    };
    collect(a, 0);
    collect(b, 1);
    for (auto &[key, occ] : index) {
      if (occ.count[0] != 1 || occ.count[1] != 1)
        continue;
      auto x = occ.offset[0], y = occ.offset[1];
      bool conflict = false;
      for (unsigned k = 0; k < width; ++k) {
        Inst u = a.inst[x + k], v = b.inst[y + k];
        if (isa<AllocaInst>(u) || isa<PHINode>(u) ||
            ((locked.count(u) || locked.count(v)) &&
             pairs.forward.lookup(u) != v)) {
          conflict = true;
          break;
        }
      }
      if (conflict)
        continue;
      for (unsigned k = 0; k < width; ++k) {
        Inst u = a.inst[x + k], v = b.inst[y + k];
        pairs.bind(u, v);
        locked.insert(u);
        locked.insert(v);
      }
    }
  }
}
} // namespace
void refineInstructions(PairedModuleContext &c) {
  DenseMap<const Function *, std::unique_ptr<MemoryObjects>> memory;
  for (auto &f : c.BeforeModule) {
    auto *g = c.FunctionMapping.lookup(&f);
    if (g && !f.empty() && !g->empty())
      memory[&f] = std::make_unique<MemoryObjects>(f, *g, c.InstructionMapping);
  }
  Pairing pairs(c.InstructionMapping);
  for (auto &f : c.BeforeModule) {
    auto *g = c.FunctionMapping.lookup(&f);
    if (!g || f.empty() || g->empty())
      continue;
    crossBlock(f, *g, pairs, *memory[&f]);
    detail::checkFlow(f, *g, pairs, *memory[&f]);
  }
  // Local alignment may have left crossing definitions for SSA only.
  SmallVector<Inst> stale;
  for (auto &p : c.MovedDefinitions)
    if (pairs.forward.count(p.first) || pairs.reverse.count(p.second))
      stale.push_back(p.first);
  for (auto *i : stale)
    c.MovedDefinitions.erase(i);
}
} // namespace patch
