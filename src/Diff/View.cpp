#include "Diff/View.h"
#include "Matching/Features.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/DebugInfo.h"
namespace patch {
View::View(const Module &m) : module(CloneModule(m, copies)) {
  StripDebugInfo(*module);
  for (auto &f : *module) {
    for (auto &a : f.args())
      a.setName("");
    for (auto &b : f) {
      b.setName("");
      for (auto &i : b)
        i.setName("");
    }
  }
}
void normalize(const PairedModuleContext &c, View &a, View &b) {
  for (auto *m : {&c.BeforeModule, &c.AfterModule}) {
    bool old = m == &c.BeforeModule;
    View &view = old ? a : b;
    for (auto &f : *m) {
      unsigned block = 0, val = 0, unmatched = 0;
      auto assign = [&](const Value &v, StringRef prefix, unsigned &index) {
        auto *copy = view.get(&v);
        if (!copy || copy->hasName() || v.getType()->isVoidTy())
          return;
        // Labels in IR denote control-flow entries. SSA and PHI ranks use
        // the semantic correspondence, even when a predicate changed slots.
        const Value *mapped = isa<BasicBlock>(v)
                                  ? c.controlBlock(cast<BasicBlock>(&v))
                                  : c.ValueMapping.lookup(&v);
        if (auto *t = old ? mapped : nullptr) {
          std::string name = prefix.str() + std::to_string(index++);
          copy->setName(name);
          b.get(t)->setName(name);
        } else
          copy->setName((old ? "old_" : "new_") + prefix.str() +
                        std::to_string(unmatched++));
      };
      for (auto &arg : f.args()) {
        unsigned n = arg.getArgNo();
        assign(arg, "arg", n);
      }
      for (auto &bb : f) {
        assign(bb, "bb", block);
        for (auto &i : bb)
          if (!ignored(i))
            assign(i, "v", val);
      }
    }
  }
  normalizeGlobals(c, a, b);
  a.prepare(c);
  b.prepare(c);
  for (auto *v : {&a, &b})
    for (auto &key : v->suppressed)
      v->records.erase(key);
}
// Expand each node only once per record. Local traversal indices preserve
// sharing and cycles without exposing module slots or recursing on deep DAGs.
std::string View::expand(StringRef s) const {
  if (s.find_first_of("!#") == StringRef::npos)
    return s.str();
  std::string result;
  std::map<std::string, size_t> seen;
  SmallVector<StringRef> stack{s};
  while (!stack.empty()) {
    StringRef tail = stack.pop_back_val();
    bool quoted = false;
    for (size_t i = 0; i < tail.size();) {
      char ch = tail[i];
      if (ch == '"')
        quoted = !quoted;
      if (!quoted && (ch == '!' || ch == '#') && i + 1 < tail.size() &&
          isDigit(tail[i + 1])) {
        size_t j = i + 1;
        while (j < tail.size() && isDigit(tail[j]))
          ++j;
        auto key = tail.slice(i, j).str();
        auto it = definitions.find(key);
        if (it != definitions.end()) {
          auto ref = seen.emplace(key, seen.size());
          if (!ref.second) {
            result += "!ref" + std::to_string(ref.first->second);
            i = j;
            continue;
          }
          stack.push_back(tail.substr(j));
          stack.push_back(it->second);
          break;
        }
      }
      result += ch;
      ++i;
    }
  }
  return result;
}
void View::prepare(const PairedModuleContext &c) {
  for (auto &kv : c.PhiOrder) {
    auto *p = kv.first;
    auto *node = dyn_cast_or_null<PHINode>(get(p));
    if (!node)
      continue;
    unsigned j = 0;
    for (auto k : kv.second) {
      auto *v = p->getIncomingValue(k);
      node->setIncomingValue(j, MapValue(v, copies));
      node->setIncomingBlock(j++,
                             cast<BasicBlock>(get(p->getIncomingBlock(k))));
    }
  }
  slots = std::make_unique<ModuleSlotTracker>(module.get(), true);
  // Index LLVM's serialized attribute groups and metadata definitions only.
  // Instruction correspondence is already fixed by the paired analyses.
  std::string text;
  raw_string_ostream os(text);
  module->print(os, nullptr);
  SmallVector<StringRef> lines;
  StringRef(text).split(lines, '\n');
  for (auto line : lines) {
    line.consume_front("attributes ");
    if (line.size() > 1 && (line.front() == '#' || line.front() == '!') &&
        isDigit(line[1])) {
      auto kv = line.split(" = ");
      definitions[kv.first.str()] = kv.second.str();
    }
  }
  for (auto line : lines) {
    if (line.starts_with("target ") || line.starts_with("$") ||
        line.starts_with("%") ||
        (line.starts_with("source_filename") &&
         module->getSourceFileName() != module->getModuleIdentifier() &&
         !(StringRef(module->getModuleIdentifier()).ends_with(".bc") &&
           StringRef(module->getSourceFileName()).ends_with(".ll"))))
      records[line.split(" = ").first.str()] = line.str();
    if (line.starts_with("module asm "))
      records["asm"] += line.str() + "\n";
  }
  for (auto &n : module->named_metadata()) {
    if (n.getName().starts_with("llvm.dbg."))
      continue;
    std::string t;
    raw_string_ostream out(t);
    for (auto *md : n.operands()) {
      if (n.getName() == "llvm.module.flags" && md->getNumOperands() > 1)
        if (auto *str = dyn_cast<MDString>(md->getOperand(1)))
          if (str->getString() == "Debug Info Version" ||
              str->getString() == "Dwarf Version")
            continue;
      if (!t.empty())
        out << ", ";
      md->printAsOperand(out, *slots, module.get());
    }
    if (!t.empty() || !n.getNumOperands())
      records["!" + n.getName().str()] =
          "!" + n.getName().str() + " = !{" + expand(t) + "}";
  }
  for (auto &g : module->global_values())
    if (!isa<Function>(g)) {
      std::string t;
      raw_string_ostream out(t);
      g.print(out, *slots);
      records[StringRef(t).split(" = ").first.str()] = expand(t);
    }
}

std::string View::render(const Value *v) {
  std::string t;
  raw_string_ostream out(t);
  auto *copy = get(v);
  if (auto *f = dyn_cast<Function>(copy)) {
    slots->incorporateFunction(*f);
    f->print(out);
    StringRef line(t);
    while (line.starts_with(";") || line.starts_with("\n"))
      line = line.split('\n').second;
    return expand(line.split('\n').first.trim());
  }
  copy->print(out, *slots);
  return expand(StringRef(t).trim());
}
} // namespace patch
