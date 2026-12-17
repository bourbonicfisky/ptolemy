// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "hvf-link.h"

// Bounded scalar region ABI for trusted, self-contained test kernels.
// Inputs: X0 output start, X13 five binary64 constants, X14 exclusive
// byte limit for a 4-byte store start, X16 positive branch budget.
// Outputs: W1 (EAX) and guest stores. No live-in flags or XMM lanes.
// BRK 0 = done, 1 = budget exhausted, 2 = output bounds.
size_t translate_hvf_scalar(const uint8_t *, size_t, unsigned literals, uint32_t *, HVFFault *);
