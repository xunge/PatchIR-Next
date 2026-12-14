#include "Core/Passes.h"
#include "Diff/View.h"
#include "Matching/Features.h"
#include "Matching/ICmp.h"
namespace patch {
namespace {
struct Row {
  std::string before, after;
  bool changed() const { return before != after; }
};
struct Generator {
  PairedModuleContext &c;
  View a, b;
  DenseSet<const Instruction *> moved;
  DenseMap<const Function *, SmallVector<const CFGEdge *, 4>> edits;
  Generator(PairedModuleContext &ctx)
      : c(ctx), a(c.BeforeModule), b(c.AfterModule) {
    normalize(c, a, b);
    for (auto &e : c.Edges)
      if (e.before.source && e.after.source && e.change() != "Unchanged")
        edits[e.before.source->getParent()].push_back(&e);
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
  std::string provenance(const Instruction *i) {
    auto it = c.Placements.find(i);
    if (!c.ShowProvenance || it == c.Placements.end())
      return {};
    auto &m = it->second;
    return "! placement " + std::string(placementName(m.kind)) + " %" +
           a.name(m.source) + " -> %" + b.name(m.destination) +
           " identity=" + (m.identity ? "%" + b.name(m.identity) : "unknown") +
           " confidence=" + std::to_string(m.confidence) +
           " defs=" + std::to_string(m.definitions) +
           " users=" + std::to_string(m.users) + " | " + a.render(i) + "\n";
  }

  // Only compact a complete identical predicate body. Keep the terminator
  // in its evaluation slot and retain any non-identical IR as explicit edits.
  std::string reorders(const Function *f) {
    std::string text;
    for (auto &bb : *f) {
      if (!c.Reordered.count(&bb))
        continue;
      SmallVector<const Instruction *> body;
      unsigned defs = 0, uses = 0;
      bool exact = true;
      for (auto &i : bb)
        if (!ignored(i) && !i.isTerminator()) {
          auto *t = c.InstructionMapping.lookup(&i);
          if (!t || a.render(&i) != b.render(t)) {
            exact = false;
            break;
          }
          body.push_back(&i);
          auto &m = c.Placements.find(&i)->second;
          defs += m.definitions;
          uses += m.users;
        }
      if (!exact || body.empty())
        continue;
      if (text.empty())
        text = "\n@@ block reordering @@\n";
      text += "~ %" + a.name(&bb) + " -> %" +
              b.name(c.BasicBlockMapping.lookup(&bb)) + " | " +
              std::to_string(body.size()) +
              " instructions, confidence=100, defs=" + std::to_string(defs) +
              ", users=" + std::to_string(uses) + " | " +
              a.render(body.back()) + "\n";
      for (auto *i : body) {
        moved.insert(i);
        moved.insert(c.InstructionMapping.lookup(i));
        text += provenance(i);
      }
    }
    return text;
  }
  // Positions count non-debug instructions starting at one in each block.
  // A move describes placement, not equivalence of execution conditions.
  // Keep outgoing CFG edges explicit even if their labels compare equal.
  std::string moves(const Function *l, const Function *r) {
    moved.clear();
    if (!l || !r || c.ExpandMoves)
      return {};
    DenseMap<const Instruction *, unsigned> positions;
    for (auto &bb : *r) {
      unsigned k = 0;
      for (auto &i : bb)
        if (!ignored(i))
          positions[&i] = ++k;
    }
    std::string text = c.ExpandReorders ? "" : reorders(l);
    bool started = false;
    raw_string_ostream os(text);
    for (auto &bb : *l) {
      unsigned k = 0;
      auto *dest = c.ExpandReorders ? c.controlBlock(&bb)
                                    : c.BasicBlockMapping.lookup(&bb);
      for (auto &i : bb) {
        if (ignored(i))
          continue;
        ++k;
        auto *t = c.InstructionMapping.lookup(&i);
        if (!t || t->getParent() == dest || !positions.count(t) ||
            (i.isTerminator() && i.getNumSuccessors()))
          continue;
        auto value = a.render(&i);
        if (value != b.render(t) || value.find('\n') != std::string::npos)
          continue;
        if (!started) {
          os << "\n@@ moves @@\n";
          started = true;
        }
        os << provenance(&i);
        os << "> %" << a.name(&bb) << ':' << k << " -> %"
           << b.name(t->getParent()) << ':' << positions.lookup(t) << " | "
           << value << '\n';
        moved.insert(&i);
        moved.insert(t);
        ++c.DiffStatistics.moved;
      }
    }
    return text;
  }

  // Remaining crossing pairs use the original monotone hunk layout.
  DenseSet<const Instruction *>
  inlinePairs(const BasicBlock *l,
              const std::vector<const Instruction *> &right) const {
    DenseSet<const Instruction *> result;
    if (!l || right.empty())
      return result;
    DenseMap<const Instruction *, size_t> position;
    for (size_t j = 0; j < right.size(); ++j)
      position[right[j]] = j;
    std::vector<size_t> tails;
    std::vector<const Instruction *> ends;
    Map<Instruction> prev;
    for (auto &i : *l) {
      auto it = position.find(c.InstructionMapping.lookup(&i));
      if (it == position.end())
        continue;
      size_t j = it->second;
      size_t k =
          std::lower_bound(tails.begin(), tails.end(), j) - tails.begin();
      if (k)
        prev[&i] = ends[k - 1];
      if (k == tails.size()) {
        tails.push_back(j);
        ends.push_back(&i);
      } else {
        tails[k] = j;
        ends[k] = &i;
      }
    }
    if (!ends.empty())
      for (auto *i = ends.back(); i; i = prev.lookup(i))
        result.insert(i);
    return result;
  }
  std::string block(const BasicBlock *l, const BasicBlock *r) {
    std::vector<const Instruction *> right;
    if (r)
      for (auto &i : *r)
        if (!ignored(i) && !moved.count(&i))
          right.push_back(&i);
    auto inPlace = inlinePairs(l, right);
    std::vector<Row> rows;
    size_t j = 0;
    auto insert = [&]() { rows.push_back({"", b.render(right.at(j++))}); };
    if (l)
      for (auto &i : *l)
        if (!ignored(i) && !moved.count(&i)) {
          auto *t =
              inPlace.count(&i) ? c.InstructionMapping.lookup(&i) : nullptr;
          if (t)
            while (j < right.size() && right[j] != t)
              insert();
          Row row{a.render(&i), t ? b.render(right.at(j++)) : ""};
          if (t && row.changed() && c.NormalizeICmp &&
              swappedComparison(a, b, &i, t))
            row.after = row.before;
          rows.push_back(std::move(row));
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
    if (l)
      for (auto *e : edits.lookup(l)) {
        auto &x = e->before;
        auto &y = e->after;
        auto *term = x.source->getTerminator();
        // Ordinary +/- rows already contain both labels. Explain changes
        // invisible after SSA naming, or where the direct and folded paths
        // differ.
        if (!e->trampolineChanged &&
            a.render(term) != b.render(y.source->getTerminator()))
          continue;
        auto describe = [](View &v, const EdgeSide &z) {
          return "%" + v.name(z.source) + "[" + std::to_string(z.index) +
                 "] -> %" + v.name(z.direct) + " (" +
                 z.direct->begin()->getOpcodeName() + ", canonical %" +
                 v.name(z.canonical) + ", depth " + std::to_string(z.depth) +
                 ")";
        };
        s += (e->directChanged || !e->conditionMapped ? "! edge " : "! path ") +
             e->change() + " " + describe(a, x) + " => " + describe(b, y) +
             "\n";
      }
    s += moves(l, r);
    DenseSet<const BasicBlock *> seen;
    if (l)
      for (auto &bb : *l) {
        auto *t = c.controlBlock(&bb);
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
