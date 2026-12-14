#include "Core/Passes.h"
#include "Matching/Features.h"
#include "Matching/ICmp.h"
#include "Matching/Refine.h"
#include <unordered_map>
namespace patch {
namespace {
struct Item {
  const Instruction *i;
  std::string strict, relaxed, uses;
  Item(const Instruction &ins,
       const DenseMap<const BasicBlock *, unsigned> &ids, bool canonical)
      : i(&ins) {
    raw_string_ostream r(relaxed), s(strict);
    r << i->getOpcodeName() << ':' << typeName(i->getType()) << ':'
      << i->getNumOperands();
    s << i->getRawSubclassOptionalData() << ':' << target(ins);
    if (auto *cmp = dyn_cast<CmpInst>(i);
        cmp && !(canonical && isa<ICmpInst>(i)))
      s << ':' << cmp->getPredicate();
    if (auto *g = dyn_cast<GetElementPtrInst>(i))
      s << typeName(g->getSourceElementType());
    if (auto *a = dyn_cast<AllocaInst>(i))
      s << typeName(a->getAllocatedType()) << a->getAlign().value();
    if (auto *call = dyn_cast<CallBase>(i)) {
      r << typeName(call->getFunctionType());
      s << call->getCallingConv();
      call->getAttributes().print(s);
    }
    auto memory = [&](auto *p) {
      s << ':' << p->getAlign().value() << ':' << p->isVolatile() << ':'
        << unsigned(p->getOrdering()) << ':' << p->getSyncScopeID();
    };
    if (auto *p = dyn_cast<LoadInst>(i))
      memory(p);
    if (auto *p = dyn_cast<StoreInst>(i))
      memory(p);
    if (auto *p = dyn_cast<AtomicRMWInst>(i)) {
      memory(p);
      s << ':' << unsigned(p->getOperation());
    }
    if (auto *p = dyn_cast<AtomicCmpXchgInst>(i))
      s << ':' << p->getAlign().value() << ':' << p->isVolatile() << ':'
        << p->isWeak() << ':' << unsigned(p->getSuccessOrdering()) << ':'
        << unsigned(p->getFailureOrdering());
    if (auto *p = dyn_cast<FenceInst>(i))
      s << ':' << unsigned(p->getOrdering());
    if (auto *p = dyn_cast<CallInst>(i))
      s << ':' << unsigned(p->getTailCallKind());
    std::vector<std::string> operands;
    for (auto &u : i->operands()) {
      Value *v = u.get();
      r << '/' << v->getType()->getTypeID();
      std::string key;
      raw_string_ostream o(key);
      o << typeName(v->getType()) << '=';
      if (auto *a = dyn_cast<Argument>(v))
        o << "arg" << a->getArgNo();
      else if (auto *d = dyn_cast<Instruction>(v))
        o << d->getOpcodeName() << ':' << target(*d);
      else if (auto *b = dyn_cast<BasicBlock>(v))
        o << ids.lookup(b);
      else if (isa<Constant>(v))
        v->printAsOperand(o, false);
      if (auto *p = dyn_cast<PHINode>(i)) {
        auto *b = p->getIncomingBlock(u);
        o << '@' << ids.lookup(b);
      }
      operands.push_back(key);
    }
    if (canonical && isa<ICmpInst>(i))
      s << ':' << comparisonKey(*cast<ICmpInst>(i), operands);
    if (isa<PHINode>(i))
      llvm::sort(operands);
    for (auto &k : operands)
      s << '|' << k;
    s << '|' << relaxed;
    std::vector<unsigned> users;
    for (auto *u : i->users())
      if (auto *d = dyn_cast<Instruction>(u))
        if (!ignored(*d))
          users.push_back(d->getOpcode());
    llvm::sort(users);
    for (auto n : users)
      uses += std::to_string(n) + ",";
  }
};
using Seq = std::vector<Item>;
using Pair = std::pair<size_t, size_t>;
// Unique candidates form a monotone chain via longest increasing subsequence.
std::vector<Pair> anchors(const Seq &a, const Seq &b, size_t x, size_t X,
                          size_t y, size_t Y, bool strict) {
  struct Count {
    size_t left = 0, right = 0, pos = 0;
  };
  std::unordered_map<std::string, Count> count;
  auto key = [&](const Item &t) -> const std::string & {
    return strict ? t.strict : t.relaxed;
  };
  for (size_t i = x; i < X; ++i)
    ++count[key(a[i])].left;
  for (size_t j = y; j < Y; ++j) {
    auto &t = count[key(b[j])];
    t.pos = j;
    ++t.right;
  }
  std::vector<Pair> pairs;
  std::vector<size_t> tails, ids, prev;
  for (size_t i = x; i < X; ++i) {
    auto t = count[key(a[i])];
    if (t.left != 1 || t.right != 1)
      continue;
    size_t k =
        std::lower_bound(tails.begin(), tails.end(), t.pos) - tails.begin();
    prev.push_back(k ? ids[k - 1] : SIZE_MAX);
    if (k == tails.size()) {
      tails.push_back(t.pos);
      ids.push_back(pairs.size());
    } else {
      tails[k] = t.pos;
      ids[k] = pairs.size();
    }
    pairs.emplace_back(i, t.pos);
  }
  std::vector<Pair> chain;
  for (size_t k = ids.empty() ? SIZE_MAX : ids.back(); k != SIZE_MAX;
       k = prev[k])
    chain.push_back(pairs[k]);
  std::reverse(chain.begin(), chain.end());
  return chain;
}
int weight(const Item &a, const Item &b) {
  if (a.strict == b.strict)
    return 14 + 2 * (a.uses == b.uses);
  if (a.relaxed == b.relaxed)
    return 8 + 2 * (a.uses == b.uses);
  if (a.i->getOpcode() == b.i->getOpcode())
    return 4;
  if (isa<BinaryOperator>(a.i) && isa<BinaryOperator>(b.i) &&
      typeName(a.i->getType()) == typeName(b.i->getType()))
    return 3;
  return 0;
}
struct Align {
  Seq a, b;
  Map<Instruction> &map;
  void run(size_t x, size_t X, size_t y, size_t Y, int stage = 0) {
    if (x == X || y == Y)
      return;
    if (stage < 2) {
      for (auto [i, j] : anchors(a, b, x, X, y, Y, !stage)) {
        run(x, i, y, j, stage + 1);
        map[a[i].i] = b[j].i;
        x = i + 1;
        y = j + 1;
      }
      run(x, X, y, Y, stage + 1);
      return;
    }
    size_t n = X - x, m = Y - y;
    if (n > 262144 / m) {
      // Bounded lookahead for long repetitive gaps without unique anchors.
      while (x < X && y < Y) {
        // Prefer a substitution when both tails line up again immediately.
        if (X - x == Y - y && a[x].relaxed == b[y].relaxed &&
            (x + 1 == X || a[x + 1].strict == b[y + 1].strict)) {
          map[a[x++].i] = b[y++].i;
          continue;
        }
        int best = 0;
        size_t dx = 0, dy = 0;
        for (size_t d = 0; d < 32 && best < 14; ++d) {
          auto tryPair = [&](size_t i, size_t j) {
            if (i < X && j < Y) {
              int w = weight(a[i], b[j]) - int(d / 4);
              if (w > best) {
                best = w;
                dx = i - x;
                dy = j - y;
              }
            }
          };
          tryPair(x + d, y);
          tryPair(x, y + d);
        }
        if (best) {
          x += dx;
          y += dy;
          map[a[x].i] = b[y].i;
        }
        ++x;
        ++y;
      }
      return;
    }
    std::vector<int> dp((n + 1) * (m + 1));
    auto at = [&](size_t i, size_t j) -> int & { return dp[i * (m + 1) + j]; };
    for (size_t i = n; i-- > 0;)
      for (size_t j = m; j-- > 0;)
        at(i, j) = std::max({at(i + 1, j), at(i, j + 1),
                             weight(a[x + i], b[y + j]) + at(i + 1, j + 1)});
    for (size_t i = 0, j = 0; i < n && j < m;) {
      int w = weight(a[x + i], b[y + j]);
      if (w && at(i, j) == w + at(i + 1, j + 1)) {
        map[a[x + i].i] = b[y + j].i;
        ++i;
        ++j;
      } else if (at(i, j) == at(i + 1, j))
        ++i;
      else
        ++j;
    }
  }
};
} // namespace
void InstructionMatchPass::analyze() {
  DenseMap<const BasicBlock *, unsigned> ids;
  unsigned next = 1;
  for (auto &f : C.BeforeModule)
    for (auto &b : f) {
      ids[&b] = next;
      if (auto *t = C.BasicBlockMapping.lookup(&b))
        ids[t] = next;
      ++next;
    }
  for (auto &f : C.AfterModule)
    for (auto &b : f)
      if (!ids.count(&b))
        ids[&b] = next++;
  for (auto &p : C.BasicBlockMapping) {
    Align z{{}, {}, C.InstructionMapping};
    for (auto &i : *p.first)
      if (!ignored(i))
        z.a.emplace_back(i, ids, C.NormalizeICmp);
    for (auto &i : *p.second)
      if (!ignored(i))
        z.b.emplace_back(i, ids, C.NormalizeICmp);
    z.run(0, z.a.size(), 0, z.b.size());
    // Crossing pairs cannot be emitted as monotone context. Preserve
    // unique moved definitions for the benefit of their downstream users.
    DenseSet<const Instruction *> used;
    std::unordered_map<std::string, std::vector<const Instruction *>> left,
        right;
    for (auto &t : z.a) {
      if (auto *other = C.InstructionMapping.lookup(t.i))
        used.insert(other);
      else if (!t.i->getType()->isVoidTy())
        left[t.strict].push_back(t.i);
    }
    if (left.empty())
      continue;
    for (auto &t : z.b)
      if (!used.count(t.i))
        right[t.strict].push_back(t.i);
    for (auto &[key, v] : left)
      if (v.size() == 1 && right[key].size() == 1)
        C.MovedDefinitions[v.front()] = right[key].front();
  }
  // Finish all dependent match phases here, including for direct API users.
  refineInstructions(C);
  C.InitialBlocks = C.BasicBlockMapping;
  C.Reordered.clear();
  C.Placements.clear();
  C.Candidates.clear();
  C.BlockLineage.clear();
  C.Edges.clear();
  C.EdgeEdits.clear();
  C.ValueMapping.clear();
  C.PhiOrder.clear();
  if (C.RefineBlocks) {
    revalidateBlocks(C);
    finalizeInstructions(C);
    if (C.SemanticBlocks)
      matchSemanticBlocks(C);
  }
  classifyMoves(C);
  if (C.EnableCFG)
    matchEdges(C);
  C.DiffStatistics.blocks = C.BasicBlockMapping.size();
  C.DiffStatistics.instructions = C.InstructionMapping.size();
}
} // namespace patch
