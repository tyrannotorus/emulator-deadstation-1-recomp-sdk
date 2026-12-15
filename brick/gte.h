// The GTE's rotation arithmetic as host code, for a module's own matrix functions (and the SDK's LIBGTE): the same integer
// results as the GTE's MVMVA, its 16-bit saturation of the IR registers included, without its simulation.
#pragma once
#include <cstdint>

struct CPUState;

namespace deadstation
{
struct GteRotation
{
	int32_t m[9];
	// a MATRIX's rotation (3 x 3 s16) from guest memory, left in the GTE's rotation registers as the library leaves it
	void read(uint32_t matrix, CPUState *cpu);
	int64_t row(int r, int32_t x, int32_t y, int32_t z) const
	{
		return (int64_t)m[3 * r] * x + (int64_t)m[3 * r + 1] * y + (int64_t)m[3 * r + 2] * z;
	}
};
// out's rotation = a x the MATRIX at b, a column at a time as the GTE does (MulMatrix0's)
void gteMultiplyRotation(const GteRotation& a, uint32_t b, uint32_t out);
// SquareRoot0(a): by the GTE's leading bit count and the library's table (the one psx_sdk_install was given)
uint32_t squareRoot0(int32_t a);
}
