// The PlayStation SDK (PsyQ) as host code for a recomp module: the library functions a game links statically,
// replaced at their entries (PSXRecomp function filters) so they no longer drive the simulated hardware. Each module
// gives the addresses of its own copies (its game.toml lists them in mod_function_entry_funcs; sdk/tools/find-psyq.py
// finds them) and calls psx_sdk_install from its plugin. A zero address leaves that function as the game's.
//
// DEADSTATION_SDK=emulated: none of them replaced. DEADSTATION_SDK_OFF=name,...: those left as the game's, for comparisons:
// drawotag, loadimage, moveimage, vsync (VSync's wait), vsyncquery (VSync(-1)), pad (LIBPAD), disc (LIBCD, LIBDS and
// the stream), gtemath (LIBGTE).
#pragma once
#include <cstddef>
#include <cstdint>

// LIBDS (PsyQ's drive as a queue of commands), each function's entry. None of them reaches the drive model, which
// stays idle: files are found in the disc image's ISO 9660 tree, a stream's sectors are read on a thread of their own and
// delivered at the drive's speed each vertical blank, XA audio and audio tracks straight into the SPU's CD input, a movie's
// sectors into StSetRing's ring (PsxStreamAddresses) as LIBCD's interrupt handler leaves them.
struct PsxLibdsAddresses
{
	uint32_t init = 0, reset = 0, close = 0, command = 0, packet = 0, sync = 0, dataSync = 0, ready = 0, flush = 0;
	uint32_t systemStatus = 0, queueLen = 0, status = 0, shellOpen = 0, mix = 0, getSector = 0, getSector2 = 0;
	uint32_t controlF = 0, control = 0, controlB = 0, getToc = 0, read2 = 0, searchFile = 0;
	uint32_t startReadySystem = 0, endReadySystem = 0, readySystemMode = 0;
	uint32_t syncCallback = 0, readyCallback = 0, dataCallback = 0;
};

// LIBCD (PsyQ's drive as commands and callbacks), each function's entry: the same host drive as LIBDS's, every command
// complete as it's given. CdRead's sectors come from the disc thread in a batch, CdReadSync counting them until they're
// in RAM; a stream's data sectors (CdlReadS, CdlReadN) go to the game's CdReadyCallback as the drive's interrupt gave
// them (CdlDataReady, CdGetSector taking each), run from LIBETC's vertical blank interrupt (PsxSdkAddresses's
// vsyncInterrupt): the drive's interrupts of a blank all at once, where an interrupt's code runs. CdRead2 with
// CdlModeStream: a movie's sectors into StSetRing's ring (PsxStreamAddresses), as with LIBDS.
struct PsxLibcdAddresses
{
	uint32_t init = 0, reset = 0, flush = 0, sync = 0, lastCom = 0, diskReady = 0, readyCallback = 0;
	uint32_t control = 0, controlF = 0, controlB = 0, mix = 0, getSector = 0, searchFile = 0, read = 0, readSync = 0;
	uint32_t read2 = 0;
	uint32_t initVol = 0;		// CD_initvol, which CdInit and DsInit run: the SPU's CD volume, CD audio on (called, not replaced)
};

// LIBCD's streaming (StSetRing, StGetNext): where a movie's sectors go
struct PsxStreamAddresses
{
	uint32_t ring = 0, ringSize = 0;	// StSetRing's buffer (headers, 32 bytes a slot, then bodies, 2016) and its slots: the variables it sets
	uint32_t getNext = 0;			// StGetNext: with no frame ready, guest time to the blank that brings one
	uint32_t readSlot = 0;			// the slot StGetNext reads next (its variable)
};

// LIBPAD (PsyQ 4.x, PadInitDirect's): no serial port. PadInitDirect keeps the game's two buffers, PadStartCom installs
// nothing, and each vertical blank they're written as LIBPAD leaves them (psx_pad_reply), the second port's as no pad; the
// queries answer for that pad. The first is a DualShock in analog mode (0x73, its sticks) while the runtime's pad is (an
// H700's sticks, L1 + R1 + Select), else digital (0x41): the player switches the mode, never the game.
struct PsxLibpadAddresses
{
	uint32_t initDirect = 0, startCom = 0, startComMain = 0, stopCom = 0, stopComMain = 0, getState = 0, infoMode = 0;
	uint32_t infoAct = 0, infoComb = 0, setActAlign = 0, setMainMode = 0, setAct = 0, chkVsync = 0;
};

// LIBGTE's arithmetic, the same integer results without the GTE (each GTE operation is a call through its simulation)
struct PsxLibgteAddresses
{
	uint32_t mulMatrix0 = 0;		// MulMatrix0(m0, m1, m2): m2 = m0 x m1's rotations, the GTE's 16-bit saturation, its rotation left as m0's
	uint32_t squareRoot0 = 0, squareRootTable = 0;		// SquareRoot0(a), by the library's table (its address)
	uint32_t vectorNormal = 0, vectorNormalS = 0, inverseRootTable = 0;	// VectorNormal(S), by its table of inverse roots
};

struct PsxSdkAddresses
{
	// libgpu
	uint32_t drawOTag = 0;		// DrawOTag(u_long *ot): the display list straight to the GPU, no DMA
	uint32_t loadImage = 0;		// LoadImage(RECT *, u_long *): pixels straight to the GPU
	uint32_t moveImage = 0;		// MoveImage(RECT *, int x, int y)
	uint32_t gpuSize = 0;		// libgpu's limits for images: width, height (s16 each; 0: 1024 x 512)
	// libetc: VSync's wait for the vertical blank counter (v_wait(target, timeout)), that counter, and VSync itself (VSync(-1)
	// answered from the counter, without the library's reads of GPUSTAT and a timer)
	uint32_t vsyncWait = 0;
	uint32_t vsyncCounter = 0;
	uint32_t vsync = 0;
	uint32_t vsyncInterrupt = 0;	// its handler of the blank's interrupt (it counts the blank, then runs VSyncCallback's functions)
	PsxLibpadAddresses pad;
	PsxLibdsAddresses ds;
	PsxLibcdAddresses cd;
	PsxStreamAddresses stream;
	PsxLibgteAddresses gte;
	void (*beforeDrawOTag)() = nullptr;	// told as the game draws an ordering table
	uint32_t (*drawOTagFrom)(uint32_t ot) = nullptr;	// where in it to start: a module that's drawn its frame itself, what's left; 0, nothing
	void (*streamPosition)(uint32_t lba) = nullptr;		// the sector a stream is at, as the drive reports it (GetlocP, and each XA sector played)
	// The module's own work each vertical blank, after the SDK's (PSXRecomp takes one blank callback a plugin, silently refusing
	// a second: the SDK's is it)
	void (*everyBlank)() = nullptr;
	// A game of several executables loaded at the same addresses (a title, the game, an ending), each linking its own copy of the
	// libraries: this set is the one whose executable is in RAM while the word at residentAt is residentWord (0: always)
	uint32_t residentAt = 0, residentWord = 0;
};

// The libraries replaced, as the addresses say, and the SDK's blank callback registered
void psx_sdk_install(const char *pluginId, const PsxSdkAddresses& addresses);
// The same for a game of several executables, a set each (residentAt, residentWord): at each replaced function's entry, the
// set of the executable in RAM. LIBPAD and the disc are the first set's.
void psx_sdk_install(const char *pluginId, const PsxSdkAddresses *executables, size_t count);
// The host code on (not DEADSTATION_SDK=emulated), and a name in DEADSTATION_SDK_OFF's list (whole names, comma-separated):
// the switches a module's own replacements go by too
bool psx_sdk_native();
bool psx_sdk_off(const char *name);

// A pad's reply as the PlayStation's pad libraries leave it in a game's buffer: byte 0 0x00 (received), byte 1 its ID, then
// its buttons, active low: 0x41 a digital pad; with analog, a DualShock in analog mode (the runtime's: an H700's sticks,
// L1 + R1 + Select) 0x73, its sticks after (right x, y, left x, y). slot: the runtime's pad (0 the handheld's).
void psx_pad_reply(uint32_t buffer, int slot, bool analog = false);
// no pad there: 0xFF, 0x00
void psx_pad_none(uint32_t buffer);

// Sector reads from the disc image on the disc thread (nothing on the game's thread waits for the disc), into RAM as a DMA
// would: each word through the RAM path, code pages marked, overlay capture told. The data go in at the next vertical
// blank after they're read, or at psx_disc_reads_busy; done (on the game's thread) then. One batch at a time.
struct PsxDiscRead
{
	uint32_t lba, dest, size;
};
void psx_disc_reads(const PsxDiscRead *reads, int count, void (*done)(uint32_t bytes));
// A batch under way; if its data are read, they go to RAM now (done called) and it's no longer
bool psx_disc_reads_busy();
// An LBA from a CdlLOC (minute, second, sector in BCD) in guest memory
uint32_t psx_disc_lba(uint32_t cdlLoc);

// VRAM as the renderer holds it, 1024 x 512 of 16-bit pixels, or nullptr. To read, from the module's thread, what the game
// uploaded and leaves alone (a sprite sheet, a CLUT): the render thread may still have the latest uploads to come.
extern "C" const uint16_t *deadstation_vram_view(void);

// The settings a module's plugin applies while the game runs, rather than as the module starts (Options, host_link.cpp):
// apply is asked of each one as it changes (key, value); true if it is one.
extern "C" void deadstation_live_settings(bool (*apply)(const char *key, const char *value));
