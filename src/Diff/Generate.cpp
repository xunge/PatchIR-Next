#include "Core/Passes.h"
#include "Diff/View.h"
#include "Matching/Features.h"
namespace patch {
namespace {
struct Row {
  std::string before, after;
  bool changed() const { return before != after; }
};
struct Generator {
  PairedModuleContext &c;
  View a, b;
  Generator(PairedModuleContext &ctx)
      : c(ctx), a(c.BeforeModule), b(c.AfterModule) {
    normalize(c, a, b);
  }
  std::string emit(const Row &r) {
    std::string result;
    auto line = [&](char mark, StringRef s) {
      while (!s.empty()) {
        auto parts = s.split('\n');
        result += mark;
        result += " ";
        result += parts.first.str();
        result += "\n";
        s = parts.second;
      }
    };
    if (!r.changed())
      line(' ', r.before);
    else {
      if (!r.before.empty()) {
        line('-', r.before);
        ++c.DiffStatistics.removed;
      }
      if (!r.after.empty()) {
        line('+', r.after);
        ++c.DiffStatistics.added;
      }
    }
    return result;
  }
  std::string block(const BasicBlock *l, const BasicBlock *r) {
    std::vector<const Instruction *> right;
    if (r)
      for (auto &i : *r)
        if (!ignored(i))
          right.push_back(&i);
    std::vector<Row> rows;
    size_t j = 0;
    auto insert = [&]() { rows.push_back({"", b.render(right.at(j++))}); };
    if (l)
      for (auto &i : *l)
        if (!ignored(i)) {
          auto *t = c.InstructionMapping.lookup(&i);
          if (t)
            while (j < right.size() && right[j] != t)
              insert();
          rows.push_back({a.render(&i), t ? b.render(right.at(j++)) : ""});
        }
    while (j < right.size())
      insert();
    std::string s;
    size_t end = 0;
    for (size_t k = 0; k < rows.size(); ++k)
      if (rows[k].changed()) {
        size_t start = k > c.Context ? k - c.Context : 0;
        if (s.empty() || start > end)
          s += "\n@@ block %" + (l ? a.name(l) : b.name(r)) + " @@\n";
        end = std::max(end, start);
        while (end < std::min(rows.size(), k + 1 + c.Context))
          s += emit(rows[end++]);
      }
    return s;
  }
  std::string function(const Function *l, const Function *r) {
    Row header{l ? a.render(l) : "", r ? b.render(r) : ""};
    std::string s = header.changed() ? emit(header) : "";
    DenseSet<const BasicBlock *> seen;
    if (l)
      for (auto &bb : *l) {
        auto *t = c.BasicBlockMapping.lookup(&bb);
        if (t)
          seen.insert(t);
        s += block(&bb, t);
      }
    if (r)
      for (auto &bb : *r)
        if (!seen.count(&bb))
          s += block(nullptr, &bb);
    if (s.empty())
      return "";
    std::string label;
    raw_string_ostream os(label);
    (l ? l : r)->printAsOperand(os, false);
    return "\n@@ function " + label + " @@\n" + s;
  }
  void run() {
    std::string s;
    for (auto &[key, v] : a.records) {
      auto it = b.records.find(key);
      if (it == b.records.end() || it->second != v)
        s += emit({v, it == b.records.end() ? "" : it->second});
    }
    for (auto &[key, v] : b.records)
      if (!a.records.count(key))
        s += emit({"", v});
    if (!s.empty())
      s = "\n@@ module @@\n" + s;
    DenseSet<const Function *> seen;
    for (auto &f : c.BeforeModule) {
      auto *t = c.FunctionMapping.lookup(&f);
      if (t)
        seen.insert(t);
      if (!f.getName().starts_with("llvm.dbg."))
        s += function(&f, t);
    }
    for (auto &g : c.AfterModule)
      if (!seen.count(&g) && !g.getName().starts_with("llvm.dbg."))
        s += function(nullptr, &g);
    if (!s.empty())
      c.DiffResults = "diff --patchir\n" + s;
  }
};
} // namespace
void PatchIRGenerationPass::analyze() { Generator(C).run(); }
} // namespace patch
