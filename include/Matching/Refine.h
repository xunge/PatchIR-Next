#pragma once
#include "Core/Context.h"
namespace patch {
// Refine the block-local alignment without changing either input module.
void refineInstructions(PairedModuleContext &C);
} // namespace patch
