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
// any address: RAM (its 8 MB of mirrors) straight, the rest (the scratchpad, I/O, the BIOS) through the runtime
inline bool inRam(uint32_t a) { return (a & 0x1FFFFFFF) < 0x800000; }
inline uint32_t guestWord(uint32_t a) { return inRam(a) ? ramWord(a) : psx_mod_read_word(a); }
inline void guestSetWord(uint32_t a, uint32_t v)
{
	if (inRam(a))
		ramSetWord(a, v);
	else
		psx_mod_write_word(a, v);
}
// a word's halves, as the GTE's registers and the PlayStation's matrices pack them
inline int16_t lo16(uint32_t v) { return (int16_t)(v & 0xFFFF); }
inline int16_t hi16(uint32_t v) { return (int16_t)(v >> 16); }
