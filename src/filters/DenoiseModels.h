#pragma once

#include "PhotoDenoise.h"

namespace PhotoCrap::Denoise
{
// Verifies the pinned graph, acquiring its package on first use. Throws on failure.
QString modelPath(Domain domain, const Cancel &cancel);
} // namespace PhotoCrap::Denoise
