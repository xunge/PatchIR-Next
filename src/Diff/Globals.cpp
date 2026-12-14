#include "Diff/View.h"
#include "llvm/IR/Constants.h"
namespace patch {
namespace {
bool localLiteral(const GlobalVariable &g) {
  return g.hasName() && g.hasPrivateLinkage() && g.isConstant() &&
         g.hasGlobalUnnamedAddr() && g.hasInitializer() &&
         !g.isExternallyInitialized() && !g.isThreadLocal();
}

bool sameSource(StringRef a, StringRef b) {
  auto basename = [](StringRef path) {
    auto pos = path.find_last_of("/\\");
    return pos == StringRef::npos ? path : path.drop_front(pos + 1);
  };
  return a != b && !basename(a).empty() && basename(a) == basename(b);
}

bool fileLiteral(const GlobalVariable &g, StringRef path) {
  if (!localLiteral(g))
    return false;
  auto *data = dyn_cast<ConstantDataArray>(g.getInitializer());
  return data && data->isCString() && data->getAsCString() == path;
}

// Compare the rest of the declaration too. Replacing the bytes in the
// actual array would invalidate typed GEPs when the path length changes.
std::string declaration(const GlobalVariable &g) {
  std::string text, init;
  raw_string_ostream os(text), value(init);
  g.print(os);
  g.getInitializer()->printAsOperand(value, true);
  auto pos = text.find("constant " + init);
  if (pos != std::string::npos)
    text.replace(pos, 9 + init.size(), "constant <source>");
  return text;
}

// A printed initializer is a structural key only for self-contained data.
// Symbolic constants and pointer graphs require a separate correspondence.
std::string literalKey(const GlobalVariable &g, bool paths) {
  if (!localLiteral(g) || g.hasComdat())
    return {};
  if (paths && fileLiteral(g, g.getParent()->getSourceFileName()))
    return "source";
  SmallVector<const Constant *> todo{g.getInitializer()};
  DenseSet<const Constant *> seen;
  while (!todo.empty()) {
    auto *v = todo.pop_back_val();
    if (!seen.insert(v).second)
      continue;
    if (isa<ConstantDataSequential, ConstantInt, ConstantFP,
            ConstantAggregateZero>(v))
      continue;
    if (!isa<ConstantAggregate>(v))
      return {};
    for (auto &op : v->operands())
      todo.push_back(cast<Constant>(op.get()));
  }
  std::string key;
  raw_string_ostream os(key);
  os << g.getAddressSpace() << ':';
  g.getInitializer()->printAsOperand(os, true);
  return key;
}

void alignLiterals(Module &a, Module &b, bool paths) {
  struct Group {
    SmallVector<GlobalVariable *, 1> left, right;
  };
  std::map<std::string, Group> groups;
  for (auto *m : {&a, &b})
    for (auto &g : m->globals()) {
      auto key = literalKey(g, paths);
      if (!key.empty()) {
        auto &group = groups[key];
        (m == &a ? group.left : group.right).push_back(&g);
      }
    }

  // Reserve all destinations before assigning names, including permutation
  // cycles. Never displace a public symbol or an address-sensitive object.
  std::vector<std::pair<GlobalVariable *, std::string>> plan;
  for (auto &[key, group] : groups) {
    if (group.left.size() != 1 || group.right.size() != 1)
      continue;
    StringRef name = group.left.front()->getName();
    auto *g = group.right.front();
    if (g->getName() == name)
      continue;
    if (auto *other = b.getNamedValue(name)) {
      auto *slot = dyn_cast<GlobalVariable>(other);
      if (!slot || !localLiteral(*slot) || slot->hasComdat())
        continue;
    }
    plan.emplace_back(g, name.str());
  }
  unsigned next = 0;
  for (auto &[g, name] : plan)
    if (auto *occupied = b.getNamedGlobal(name)) {
      std::string temp;
      do {
        temp = "__patchir_new_const_" + std::to_string(next++);
      } while (a.getNamedValue(temp) || b.getNamedValue(temp));
      occupied->setName(temp);
    }
  for (auto &[g, name] : plan)
    g->setName(name);
}
} // namespace

void normalizeGlobals(const PairedModuleContext &c, View &a, View &b) {
  StringRef x = a.module->getSourceFileName(),
            y = b.module->getSourceFileName();
  bool paths = !c.KeepPaths && sameSource(x, y);
  if (!c.LiteralGlobals)
    alignLiterals(*a.module, *b.module, paths);
  if (!paths)
    return;
  // Only clone-side records are normalized. Keep ordinary user strings,
  // symbol attributes and source file renames visible.
  for (auto &g : a.module->globals()) {
    if (!fileLiteral(g, x))
      continue;
    auto *t = b.module->getNamedGlobal(g.getName());
    if (t && fileLiteral(*t, y) && declaration(g) == declaration(*t)) {
      // Record keys use the printed (possibly quoted) LLVM name.
      std::string key;
      raw_string_ostream os(key);
      g.printAsOperand(os, false);
      a.suppressed.insert(key);
      b.suppressed.insert(key);
    }
  }
  a.suppressed.insert("source_filename");
  b.suppressed.insert("source_filename");
}
} // namespace patch
