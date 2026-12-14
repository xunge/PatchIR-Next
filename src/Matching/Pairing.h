#pragma once
#include "Matching/Memory.h"
namespace patch::detail {
using Inst = const Instruction *;
using List = std::vector<Inst>;

// Both indices must change atomically: reclaiming an endpoint displaces
// its old partner. No two definitions may share a name in the output view.
struct Pairing {
  Map<Instruction> &forward;
  Map<Instruction> reverse;
  explicit Pairing(Map<Instruction> &pairs) : forward(pairs) {
    for (auto &it : pairs)
      reverse[it.second] = it.first;
  }
  void remove(Inst a) {
    if (auto *b = forward.lookup(a)) {
      reverse.erase(b);
      forward.erase(a);
    }
  }
  void bind(Inst a, Inst b) {
    remove(a);
    if (auto *old = reverse.lookup(b))
      remove(old);
    forward[a] = b;
    reverse[b] = a;
  }
};

void checkFlow(const Function &, const Function &, Pairing &,
               const MemoryObjects &);
} // namespace patch::detail
