// The PlayStation SDK as host code (psx_sdk.h). Each replacement does what the library call achieves, directly:
//  - DrawOTag: the ordering table's packets to the GPU at once (PSXRecomp's psx_native_gpu_list, patch 0017), where
//    the library would start a linked-list DMA that the runtime walks packet by packet in device time;
//  - LoadImage / MoveImage: the GPU's own commands and pixels to its port, no DMA block transfer;
//  - VSync's wait: guest time straight to the next vertical blank, where the library polls the blank counter for the
//    rest of the frame (and times out after 32768 polls, a count, not a time: with the runtime's lean CPU timing a
//    frame's wait could run out before the blank); VSync(-1): the counter, read from RAM;
//  - LIBPAD: no serial port (each byte of a pad's reply an interrupt through the BIOS, with its multitap probing:
//    hundreds of serial events a frame), the pads written as the library leaves them each blank;
//  - LIBGTE's arithmetic: the GTE's integer results, without its simulation;
//  - LIBDS and the stream: psx_disc.cpp.
// libgpu runs its calls through its command queue only to wait for a busy GPU; done here at once when the GPU is free (no
// GPU DMA running, GP0 between commands), the queue (and DrawSync) stay as the game's and see an idle GPU. A call made
// while the GPU is busy stays the game's, queued behind the work in order.
#include "psx_sdk.h"
#include "psx_sdk_internal.h"
#include "frame.h"
#include "gte.h"
#include "guest.h"

#include "cpu_state.h"
#include "mod_plugins.h"

#include <algorithm>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
void gpu_write_gp0(uint32_t val);
void gpu_write_gp1(uint32_t val);
uint32_t psx_native_gpu_list(uint32_t addr);
int psx_gpu_gp0_idle(void);
int psx_gpu_dma_busy(void);
uint16_t sio_get_pad_buttons_slot(int slot);
int sio_get_pad_analog(int slot);
void sio_get_pad_sticks(int slot, uint8_t out[4]);
int overlay_capture_set_path(const char *path);
void overlay_capture_set_enabled(int enabled);
void overlay_capture_on_dma(uint32_t load_addr, uint32_t size, const uint8_t *bytes);
void overlay_capture_write_json(void);
extern uint64_t g_dirty_ram_insns_run;
}

namespace
{
PsxSdkAddresses sdk;
// Several executables loaded at the same addresses, each its own set: the one in RAM now (residentAt holds residentWord), or
// the only one. A function's static: a module installs from its own static constructor, which can run before this file's.
std::vector<PsxSdkAddresses>& executableSets()
{
	static std::vector<PsxSdkAddresses> sets;
	return sets;
}
bool resident(const PsxSdkAddresses& s)
{
	return s.residentAt == 0 || psx_mod_read_word(s.residentAt) == s.residentWord;
}
bool chooseResident()
{
	for (const PsxSdkAddresses& s : executableSets())
		if (resident(s))
		{
			sdk = s;
			return true;
		}
	return false;
}

uint16_t half(uint32_t a) { return psx_mod_read_half(a); }
// the GTE's IR registers' saturation
int32_t saturate16(int64_t v) { return v > 0x7FFF ? 0x7FFF : v < -0x8000 ? -0x8000 : (int32_t)v; }

// the GPU free for a whole command from the host: no GPU DMA running (libgpu would queue the call behind it, in order)
// and GP0 between commands. Otherwise the call stays the game's, which queues it.
bool gpuFree()
{
	return !psx_gpu_dma_busy() && psx_gpu_gp0_idle();
}

int onDrawOTag(CPUState *cpu, uint32_t)
{
	if (sdk.beforeDrawOTag != nullptr)
		sdk.beforeDrawOTag();
	if (!gpuFree())
		return 0;
	// (0: nothing left to walk)
	const uint32_t from = sdk.drawOTagFrom != nullptr ? sdk.drawOTagFrom(cpu->gpr[4]) : cpu->gpr[4];
	if (from != 0)
		psx_native_gpu_list(from);
	return 1;
}

// RECT: x, y, w, h (signed 16-bit). As libgpu's driver: w and h clamped to [0, the GPU's size], nothing sent for an
// empty image (-1), the texture cache cleared, then the transfer's header and (w * h + 1) / 2 words.
int onLoadImage(CPUState *cpu, uint32_t)
{
	if (!gpuFree())
		return 0;
	const uint32_t rect = cpu->gpr[4], p = cpu->gpr[5];
	const int32_t maxW = sdk.gpuSize ? (int16_t)half(sdk.gpuSize) : 1024, maxH = sdk.gpuSize ? (int16_t)half(sdk.gpuSize + 2) : 512;
	const int32_t w = std::clamp<int32_t>((int16_t)half(rect + 4), 0, maxW), h = std::clamp<int32_t>((int16_t)half(rect + 6), 0, maxH);
	const int32_t words = (w * h + 1) / 2;
	if (words < 1)
	{
		cpu->gpr[2] = (uint32_t)-1;
		return 1;
	}
	gpu_write_gp1(0x04000000u);
	gpu_write_gp0(0x01000000u);
	gpu_write_gp0(0xA0000000u);
	gpu_write_gp0(psx_mod_read_word(rect));
	gpu_write_gp0((uint32_t)h << 16 | (uint32_t)w);
	for (int32_t i = 0; i < words; i++)
		gpu_write_gp0(psx_mod_read_word(p + 4u * (uint32_t)i));
	cpu->gpr[2] = 0;
	return 1;
}

int onMoveImage(CPUState *cpu, uint32_t)
{
	if (!gpuFree())
		return 0;
	const uint32_t rect = cpu->gpr[4];
	const uint16_t x = half(rect), y = half(rect + 2), w = half(rect + 4), h = half(rect + 6);
	if (w == 0 || h == 0)
	{
		cpu->gpr[2] = (uint32_t)-1;
		return 1;
	}
	gpu_write_gp0(0x80000000u);
	gpu_write_gp0((uint32_t)y << 16 | x);
	gpu_write_gp0((cpu->gpr[6] & 0xFFFF) << 16 | (cpu->gpr[5] & 0xFFFF));
	gpu_write_gp0((uint32_t)h << 16 | w);
	cpu->gpr[2] = 0;
	return 1;
}

// v_wait(target, timeout): when the blank counter is short of target, guest time goes straight to the next blank; then
// the library's own wait runs, and its first branch takes that interrupt at a normal check point (libetc's handler counts
// it, the game's VSync callback runs), so it returns after one poll instead of polling a frame away.
int onVsyncWait(CPUState *cpu, uint32_t)
{
	const int32_t target = (int32_t)cpu->gpr[4];
	if ((int32_t)psx_mod_read_word(sdk.vsyncCounter) < target)
		deadstation_to_blank();
	return 0;
}

// VSync(-1): the blank count from RAM, without the library's reads of GPUSTAT and a timer it doesn't use (each read
// catches every simulated device up to the present)
int onVSync(CPUState *cpu, uint32_t)
{
	if ((int32_t)cpu->gpr[4] >= 0)
		return 0;
	cpu->gpr[2] = ramWord(sdk.vsyncCounter);
	return 1;
}

// ---- LIBPAD ----
uint32_t padBuffer[2] = { 0, 0 };
bool padsNative = false;
void writePads()
{
	if (padBuffer[0] != 0)
		psx_pad_reply(padBuffer[0], 0, true);
	if (padBuffer[1] != 0)
		psx_pad_none(padBuffer[1]);
}
int onPadInitDirect(CPUState *cpu, uint32_t)
{
	padBuffer[0] = cpu->gpr[4], padBuffer[1] = cpu->gpr[5];
	writePads();
	return 1;
}
int onPadNothing(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = 1;
	return 1;
}
int onPadZero(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = 0;
	return 1;
}
int onPadGetState(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = (cpu->gpr[4] & 0xFF) == 0x00 ? 6 : 0;	// PadStateStable, PadStateDiscon
	return 1;
}
int onPadInfoMode(CPUState *cpu, uint32_t)
{
	// InfoModeCurID (1): 4, a digital pad, or 7, a DualShock in analog mode (the runtime's, as psx_pad_reply writes it);
	// the rest (extended ID, its offset, the ID table): 0, the mode the player's to switch, not the game
	cpu->gpr[2] = (cpu->gpr[4] & 0xFF) == 0x00 && cpu->gpr[5] == 1 ? (sio_get_pad_analog(0) ? 7 : 4) : 0;
	return 1;
}

// ---- LIBGTE ----
// MulMatrix0(m0, m1, m2)
int onMulMatrix0(CPUState *cpu, uint32_t)
{
	deadstation::GteRotation a;
	a.read(cpu->gpr[4], cpu);
	deadstation::gteMultiplyRotation(a, cpu->gpr[5], cpu->gpr[6]);
	cpu->gpr[2] = cpu->gpr[6];
	return 1;
}
int onSquareRoot0(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = deadstation::squareRoot0((int32_t)cpu->gpr[4]);
	return 1;
}
// VectorNormal and VectorNormalS: the sum of squares through the library's table of inverse roots
uint32_t normalOf(int32_t x, int32_t y, int32_t z, int32_t out[3])
{
	const int16_t ix = (int16_t)x, iy = (int16_t)y, iz = (int16_t)z;
	const int32_t sum = (int32_t)((uint32_t)((int32_t)ix * ix) + (uint32_t)((int32_t)iy * iy) + (uint32_t)((int32_t)iz * iz));
	const uint32_t bits = sum >= 0 ? (uint32_t)sum : ~(uint32_t)sum;
	const int leading = (bits == 0 ? 32 : __builtin_clz(bits)) & ~1;
	const int shift = (31 - leading) >> 1;
	const int place = leading >= 24 ? (int32_t)((uint32_t)sum << (leading - 24)) : sum >> (24 - leading);
	const int16_t root = ramHalf(sdk.gte.inverseRootTable + (uint32_t)((place - 64) * 2));
	out[0] = ((int32_t)root * ix) >> (shift & 31), out[1] = ((int32_t)root * iy) >> (shift & 31), out[2] = ((int32_t)root * iz) >> (shift & 31);
	return (uint32_t)sum;
}
int onVectorNormal(CPUState *cpu, uint32_t)
{
	const uint32_t in = cpu->gpr[4], to = cpu->gpr[5];
	int32_t out[3];
	cpu->gpr[2] = normalOf((int32_t)guestWord(in), (int32_t)guestWord(in + 4), (int32_t)guestWord(in + 8), out);
	psx_mod_write_word(to, (uint32_t)out[0]), psx_mod_write_word(to + 4, (uint32_t)out[1]), psx_mod_write_word(to + 8, (uint32_t)out[2]);
	return 1;
}
int onVectorNormalS(CPUState *cpu, uint32_t)
{
	const uint32_t in = cpu->gpr[4], to = cpu->gpr[5];
	int32_t out[3];
	cpu->gpr[2] = normalOf((int16_t)psx_mod_read_half(in), (int16_t)psx_mod_read_half(in + 2), (int16_t)psx_mod_read_half(in + 4), out);
	psx_mod_write_half(to, (uint16_t)out[0]), psx_mod_write_half(to + 2, (uint16_t)out[1]), psx_mod_write_half(to + 4, (uint16_t)out[2]);
	return 1;
}

// DEADSTATION_CAPTURE=FILE (a dev's tool): the code that ran interpreted (loaded from the disc as the game played), written
// every 5 s for overlays/overlay_captures.json (tools/merge_captures.py). The runtime starts capturing at a CD DMA, and
// with the disc as host code there are none; this starts it.
const char *captureTo = nullptr;
void captureTick()
{
	static unsigned blanks = 0;
	static uint64_t lastInstructions = 0;
	if (++blanks % 300 != 0)
		return;
	static bool started = false;
	if (!started)
	{
		started = true;
		overlay_capture_set_path(captureTo);
		overlay_capture_set_enabled(1);
	}
	overlay_capture_on_dma(0x1F0000, 4, g_psx_ram + 0x1F0000);
	overlay_capture_write_json();
	std::fprintf(stderr, "recomp capture: %llu instructions interpreted in these 300 blanks\n", (unsigned long long)(g_dirty_ram_insns_run - lastInstructions));
	lastInstructions = g_dirty_ram_insns_run;
}

// the SDK's vertical blank, then the module's
void onBlank()
{
	if (executableSets().size() > 1)
		chooseResident();
	if (padsNative)
		writePads();
	if (captureTo != nullptr)
		captureTick();
	deadstation::libs::discBlank();
	if (sdk.everyBlank != nullptr)
		sdk.everyBlank();
}

}

bool psx_sdk_native()
{
	const char *mode = std::getenv("DEADSTATION_SDK");
	return mode == nullptr || std::strcmp(mode, "emulated") != 0;
}

bool psx_sdk_off(const char *name)
{
	const char *list = std::getenv("DEADSTATION_SDK_OFF");
	if (list == nullptr)
		return false;
	// whole names only (vsync is not vsyncquery)
	const size_t n = std::strlen(name);
	for (const char *at = list; (at = std::strstr(at, name)) != nullptr; at += n)
		if ((at == list || at[-1] == ',') && (at[n] == 0 || at[n] == ','))
			return true;
	return false;
}

namespace deadstation
{
void GteRotation::read(uint32_t matrix, CPUState *cpu)
{
	const uint32_t w0 = guestWord(matrix), w1 = guestWord(matrix + 4), w2 = guestWord(matrix + 8), w3 = guestWord(matrix + 12), w4 = guestWord(matrix + 16);
	m[0] = lo16(w0), m[1] = hi16(w0), m[2] = lo16(w1), m[3] = hi16(w1), m[4] = lo16(w2), m[5] = hi16(w2), m[6] = lo16(w3), m[7] = hi16(w3), m[8] = lo16(w4);
	cpu->gte_ctrl[0] = w0, cpu->gte_ctrl[1] = w1, cpu->gte_ctrl[2] = w2, cpu->gte_ctrl[3] = w3, cpu->gte_ctrl[4] = (uint32_t)(int32_t)(int16_t)w4;
}
uint32_t squareRoot0(int32_t a)
{
	const uint32_t bits = a < 0 ? ~(uint32_t)a : (uint32_t)a;
	int lz = bits == 0 ? 32 : __builtin_clz(bits);
	if (lz == 32)
		return 0;
	lz &= ~1;
	const int32_t i = lz < 24 ? a >> (24 - lz) : a << (lz - 24);
	return (uint32_t)((int32_t)ramHalf(sdk.gte.squareRootTable + (uint32_t)(i - 0x40) * 2) << ((31 - lz) >> 1)) >> 12;
}
void gteMultiplyRotation(const GteRotation& a, uint32_t b, uint32_t out)
{
	const uint32_t w0 = guestWord(b), w1 = guestWord(b + 4), w2 = guestWord(b + 8), w3 = guestWord(b + 12), w4 = guestWord(b + 16);
	const int32_t m00 = lo16(w0), m01 = hi16(w0), m02 = lo16(w1), m10 = hi16(w1), m11 = lo16(w2), m12 = hi16(w2), m20 = lo16(w3), m21 = hi16(w3), m22 = lo16(w4);
	const int32_t i00 = saturate16(a.row(0, m00, m10, m20) >> 12), i10 = saturate16(a.row(1, m00, m10, m20) >> 12), i20 = saturate16(a.row(2, m00, m10, m20) >> 12);
	const int32_t i01 = saturate16(a.row(0, m01, m11, m21) >> 12), i11 = saturate16(a.row(1, m01, m11, m21) >> 12), i21 = saturate16(a.row(2, m01, m11, m21) >> 12);
	const int32_t i02 = saturate16(a.row(0, m02, m12, m22) >> 12), i12 = saturate16(a.row(1, m02, m12, m22) >> 12), i22 = saturate16(a.row(2, m02, m12, m22) >> 12);
	guestSetWord(out, (uint32_t)i01 << 16 | ((uint32_t)i00 & 0xFFFF));
	guestSetWord(out + 4, (uint32_t)i10 << 16 | ((uint32_t)i02 & 0xFFFF));
	guestSetWord(out + 8, (uint32_t)i12 << 16 | ((uint32_t)i11 & 0xFFFF));
	guestSetWord(out + 12, (uint32_t)i21 << 16 | ((uint32_t)i20 & 0xFFFF));
	guestSetWord(out + 16, (uint32_t)i22);
}
}

void deadstation::libs::ramDump()
{
	if (const char *dump = std::getenv("DEADSTATION_RAM_DUMP"))
		if (FILE *f = std::fopen(dump, "wb"))
		{
			std::fwrite(g_psx_ram, 1, 0x200000, f);
			std::fclose(f);
		}
}

void psx_pad_reply(uint32_t buffer, int slot, bool analog)
{
	const uint16_t buttons = sio_get_pad_buttons_slot(slot);
	analog = analog && sio_get_pad_analog(slot);
	psx_mod_write_byte(buffer, 0x00);
	psx_mod_write_byte(buffer + 1, analog ? 0x73 : 0x41);
	psx_mod_write_byte(buffer + 2, (uint8_t)(buttons & 0xFF));
	psx_mod_write_byte(buffer + 3, (uint8_t)(buttons >> 8));
	if (analog)
	{
		uint8_t sticks[4];	// left x, y, right x, y
		sio_get_pad_sticks(slot, sticks);
		psx_mod_write_byte(buffer + 4, sticks[2]);
		psx_mod_write_byte(buffer + 5, sticks[3]);
		psx_mod_write_byte(buffer + 6, sticks[0]);
		psx_mod_write_byte(buffer + 7, sticks[1]);
	}
}

void psx_pad_none(uint32_t buffer)
{
	psx_mod_write_byte(buffer, 0xFF);
	psx_mod_write_byte(buffer + 1, 0x00);
}

namespace
{
// The library functions the SDK replaces: each one's address in a set, the switch that leaves it the game's, and the host code
struct Replacement
{
	uint32_t (*at)(const PsxSdkAddresses&);
	const char *off;
	PSXModFunctionFilterCallback with;
	bool (*wanted)(const PsxSdkAddresses&);
};
bool always(const PsxSdkAddresses&) { return true; }
bool withCounter(const PsxSdkAddresses& s) { return s.vsyncCounter != 0; }
bool withSquareRoots(const PsxSdkAddresses& s) { return s.gte.squareRootTable != 0; }
bool withInverseRoots(const PsxSdkAddresses& s) { return s.gte.inverseRootTable != 0; }
#define DS_AT(field) [](const PsxSdkAddresses& s) { return s.field; }
const Replacement replacements[] = {
	{ DS_AT(drawOTag), "drawotag", onDrawOTag, always },
	{ DS_AT(loadImage), "loadimage", onLoadImage, always },
	{ DS_AT(moveImage), "moveimage", onMoveImage, always },
	{ DS_AT(vsyncWait), "vsync", onVsyncWait, withCounter },
	{ DS_AT(vsync), "vsyncquery", onVSync, withCounter },
	{ DS_AT(gte.mulMatrix0), "gtemath", onMulMatrix0, always },
	{ DS_AT(gte.squareRoot0), "gtemath", onSquareRoot0, withSquareRoots },
	{ DS_AT(gte.vectorNormal), "gtemath", onVectorNormal, withInverseRoots },
	{ DS_AT(gte.vectorNormalS), "gtemath", onVectorNormalS, withInverseRoots },
};
#undef DS_AT

// Every replaced function's entry comes here: the replacement of the executable in RAM whose function is at this address, if
// there's one; else it's that executable's own code, run as it is.
int onEntry(CPUState *cpu, uint32_t at)
{
	for (const PsxSdkAddresses& s : executableSets())
	{
		if (!resident(s))
			continue;
		for (const Replacement& r : replacements)
			if (r.at(s) == at && r.wanted(s) && !psx_sdk_off(r.off))
			{
				sdk = s;
				return r.with(cpu, at);
			}
	}
	return 0;
}
}

void psx_sdk_install(const char *pluginId, const PsxSdkAddresses& addresses)
{
	psx_sdk_install(pluginId, &addresses, 1);
}

void psx_sdk_install(const char *pluginId, const PsxSdkAddresses *executables, size_t count)
{
	executableSets().assign(executables, executables + count);
	sdk = executableSets().empty() ? PsxSdkAddresses{} : executableSets()[0];
	captureTo = std::getenv("DEADSTATION_CAPTURE");
	psx_mod_register_vblank_plugin(pluginId, onBlank);
	if (!psx_sdk_native())
		return;
	std::vector<uint32_t> hooked;
	for (const PsxSdkAddresses& s : executableSets())
		for (const Replacement& r : replacements)
		{
			const uint32_t at = r.at(s);
			if (at != 0 && r.wanted(s) && !psx_sdk_off(r.off) && std::find(hooked.begin(), hooked.end(), at) == hooked.end())
			{
				psx_mod_register_function_filter_plugin(pluginId, at, onEntry);
				hooked.push_back(at);
			}
		}
	// LIBPAD and the disc: the first set's (a game of several executables gives them in one)
	if (sdk.pad.initDirect != 0 && !psx_sdk_off("pad"))
	{
		const PsxLibpadAddresses& p = sdk.pad;
		const auto filter = [pluginId](uint32_t at, PSXModFunctionFilterCallback f) {
			if (at != 0)
				psx_mod_register_function_filter_plugin(pluginId, at, f);
		};
		filter(p.initDirect, onPadInitDirect);
		for (uint32_t f : { p.startCom, p.startComMain, p.stopCom, p.stopComMain, p.setAct, p.setActAlign, p.setMainMode, p.chkVsync })
			filter(f, onPadNothing);
		for (uint32_t f : { p.infoAct, p.infoComb })
			filter(f, onPadZero);
		filter(p.getState, onPadGetState);
		filter(p.infoMode, onPadInfoMode);
		padsNative = true;
	}
	if (!psx_sdk_off("disc"))
		deadstation::libs::installDisc(pluginId, sdk);
}
