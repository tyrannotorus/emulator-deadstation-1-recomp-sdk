// The PlayStation's memory from a module's host code: RAM read and written straight (any of its mirrors: KUSEG, KSEG0,
// KSEG1), anything else (the scratchpad, I/O) through the runtime.
#pragma once
#include <cstdint>

extern "C" {
extern uint8_t *g_psx_ram;
uint32_t psx_mod_read_word(uint32_t addr);
void psx_mod_write_word(uint32_t addr, uint32_t value);
}

inline uint32_t ramWord(uint32_t a) { return *(const uint32_t *)(g_psx_ram + (a & 0x1FFFFC)); }
inline int16_t ramHalf(uint32_t a) { return *(const int16_t *)(g_psx_ram + (a & 0x1FFFFE)); }
inline uint8_t ramByte(uint32_t a) { return g_psx_ram[a & 0x1FFFFF]; }
inline void ramSetWord(uint32_t a, uint32_t v) { *(uint32_t *)(g_psx_ram + (a & 0x1FFFFC)) = v; }
// any address: RAM straight, the scratchpad and I/O (0x1F...) through the runtime
inline uint32_t guestWord(uint32_t a) { return (a >> 24) == 0x1F ? psx_mod_read_word(a) : ramWord(a); }
inline void guestSetWord(uint32_t a, uint32_t v)
{
	if ((a >> 24) == 0x1F)
		psx_mod_write_word(a, v);
	else
		ramSetWord(a, v);
}
// a word's halves, as the GTE's registers and the PlayStation's matrices pack them
inline int16_t lo16(uint32_t v) { return (int16_t)(v & 0xFFFF); }
inline int16_t hi16(uint32_t v) { return (int16_t)(v >> 16); }
// the GTE's IR registers' saturation
inline int32_t saturate16(int64_t v) { return v > 0x7FFF ? 0x7FFF : v < -0x8000 ? -0x8000 : (int32_t)v; }
