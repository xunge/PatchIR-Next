#pragma once
#include "Core/Context.h"
#include "llvm/IR/ModuleSlotTracker.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include <map>
#include <set>
namespace patch {
using Records = std::map<std::string, std::string>;
struct View {
  ValueToValueMapTy copies;
  std::unique_ptr<Module> module;
  std::unique_ptr<ModuleSlotTracker> slots;
  std::set<std::string> suppressed;
  Records definitions, records;
  View(const Module &m);
  Value *get(const Value *v) const { return copies.lookup(v); }
  std::string name(const Value *v) const { return get(v)->getName().str(); }
  void prepare(const PairedModuleContext &);
  std::string render(const Value *v);
  std::string expand(StringRef s) const;
};
void normalizeGlobals(const PairedModuleContext &, View &, View &);
void normalize(const PairedModuleContext &, View &, View &);
} // namespace patch
