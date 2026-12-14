#pragma once
#include "Core/Context.h"
namespace patch {
// IDs are local to a function pair. Zero means no proven stack root.
class MemoryObjects {
  DenseMap<const Value *, unsigned> ids;

public:
  MemoryObjects(const Function &, const Function &, Map<Instruction> &);
  unsigned root(const Value *) const;
  std::string path(const Instruction &) const;
};
} // namespace patch
