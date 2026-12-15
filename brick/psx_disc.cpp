// The disc as host code (psx_sdk.h): no drive. A game's data are files and its music is audio; on the PlayStation they came
// through a CD drive, here they do not. None of the library's commands reach the drive model, which stays idle: no spin-up,
// no directory search or table of contents read through it, no seeks, no sector interrupts, no waits on any of it (on the
// simulated hardware those waits were most of a game's start-up, and an XA stream's events a large share of its frames).
// The game's own logic above the library (its music monitor, its movie player) stays as it is, and sees:
//  - a file search: the file found in the image's ISO 9660 tree by host code; the table of contents: the image's tracks;
//  - a read or play command: the stream starts here, and each vertical blank the sectors due at the drive's speed are
//    delivered: XA audio sectors (of the filter's file and channel) decoded straight into the SPU's CD input, audio tracks
//    likewise; for a movie its video sectors written straight into the game's StSetRing ring in the form LIBCD's interrupt
//    handler leaves them, for the game's own StGetNext and StFreeRing; with LIBCD, its data sectors to the game's
//    CdReadyCallback, run from the blank's interrupt as the drive's interrupt ran it;
//  - a read of so many sectors (CdRead): a batch, below;
//  - a mix: the volumes those sectors are mixed at.
// The disc thread: nothing on the game's thread waits for the disc. Reading the image means decompressing it (CHD hunks:
// milliseconds each, tens of them for a file) on a slow SD card, which stalled frames by up to a quarter of a second. So a
// batch of reads goes to this thread and its data into RAM at the next blank after they're read; a stream's sectors are read
// ahead into a queue each blank takes them from.
#include "psx_sdk.h"
#include "psx_sdk_internal.h"
#include "frame.h"
#include "guest.h"

#include "cpu_state.h"
#include "mod_plugins.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
int psx_native_raw_sector(uint32_t lba, uint8_t *raw);
int psx_native_track_count(void);
uint32_t psx_native_track_start(int track);
uint32_t psx_native_disc_sectors(void);
void psx_native_xa_start(void);
double spu_cd_pace(void);
void psx_native_xa_sector(const uint8_t *raw);
void psx_native_cdda_sector(const uint8_t *raw);
void psx_native_cd_mix(uint8_t l_to_l, uint8_t l_to_r, uint8_t r_to_r, uint8_t r_to_l);
int psx_cdrom_read_user_sector(uint32_t lba, uint8_t *out);
void psx_dispatch_call(CPUState *cpu, uint32_t addr, uint32_t return_addr);
void overlay_capture_before_dma(uint32_t load_addr, uint32_t size);
void overlay_capture_on_dma(uint32_t load_addr, uint32_t size, const uint8_t *data);
void dirty_ram_mark_executable_range(uint32_t phys, uint32_t len);
void psx_write_word(uint32_t address, uint32_t value);
uint8_t *memory_get_ram_ptr(void);
}

namespace
{
uint32_t fromBcd(uint8_t v) { return (v >> 4) * 10u + (v & 15u); }
uint8_t toBcd(uint32_t v) { return (uint8_t)(v / 10 * 16 + v % 10); }

std::mutex isoLock;			// the image's reader: one caller at a time

// an LBA as a CdlLOC: minute, second, sector in BCD, from the disc's start (its 2 s before the first sector counted)
void msf(uint32_t lba, uint8_t *loc)
{
	const uint32_t t = lba + 150;
	loc[0] = toBcd(t / 4500), loc[1] = toBcd(t / 75 % 60), loc[2] = toBcd(t % 75);
}
// ... in guest memory
void toMsf(uint32_t lba, uint32_t at)
{
	uint8_t loc[3];
	msf(lba, loc);
	for (uint32_t i = 0; i < 3; i++)
		psx_mod_write_byte(at + i, loc[i]);
}

// a file's place in the image's ISO 9660 tree, by its path as a game gives it (\\DIR\\NAME.EXT;1)
bool isoFind(const char *path, uint32_t& lba, uint32_t& size)
{
	uint8_t sector[2048];
	std::lock_guard<std::mutex> hold(isoLock);
	if (!psx_cdrom_read_user_sector(16, sector))
		return false;
	auto le32 = [](const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; };
	uint32_t dir = le32(sector + 156 + 2), dirSize = le32(sector + 156 + 10);
	for (const char *part = path; *part != 0;)
	{
		while (*part == '\\')
			part++;
		const char *partEnd = part;
		while (*partEnd != 0 && *partEnd != '\\')
			partEnd++;
		const size_t length = (size_t)(partEnd - part);
		if (length == 0)
			break;
		bool found = false;
		for (uint32_t done = 0; done < dirSize && !found; done += 2048, dir++)
		{
			if (!psx_cdrom_read_user_sector(dir, sector))
				return false;
			for (uint32_t o = 0; o < 2048 && sector[o] != 0; o += sector[o])
				if (sector[o + 32] == length && std::memcmp(sector + o + 33, part, length) == 0)
				{
					lba = le32(sector + o + 2), size = le32(sector + o + 10);
					found = true;
					break;
				}
		}
		if (!found)
			return false;
		dir = lba, dirSize = size;
		part = partEnd;
	}
	return true;
}
struct Sector
{
	uint32_t lba, generation;
	uint8_t raw[2352];
};
constexpr unsigned SectorQueue = 96;
constexpr uint32_t SectorsAhead = 128;	// about 0.85 s of a stream at double speed
Sector *sectorQueue = nullptr;
std::atomic<uint32_t> queueHead { 0 }, queueTail { 0 };	// one writer each: the thread's tail, the blank's head
std::atomic<uint32_t> workerGeneration { 0 }, workerNext { 0 }, streamAt { 0 };
struct StreamCommand
{
	uint32_t generation = 0, lba = 0, end = 0xFFFFFFFFu;
	uint8_t mode = 0, file = 0, channel = 0;
	bool active = false, audioTrack = false, ring = false, toCpu = false;
} streamCommand;
struct ReadJob
{
	PsxDiscRead read {};
	std::vector<uint8_t> data;
};
std::vector<ReadJob> readJobs;
void (*readsDone)(uint32_t bytes) = nullptr;
bool readsQueued = false;			// (under discLock) for the thread
std::atomic<bool> readsRead { false };
bool readsWaiting = false;			// on the game's thread: a batch handed over, not in RAM yet
std::mutex discLock;
std::condition_variable discWake;
std::once_flag discStarted;

void discThread()
{
	StreamCommand stream;
	uint32_t next = 0;
	uint32_t generation = 0;
	for (;;)
	{
		bool jobs = false;
		{
			std::unique_lock<std::mutex> hold(discLock);
			for (;;)
			{
				if (readsQueued)
				{
					readsQueued = false;
					jobs = true;
					break;
				}
				if (streamCommand.generation != generation)
				{
					stream = streamCommand;
					generation = stream.generation;
					next = stream.lba;
					workerNext = next;
					workerGeneration = generation;
				}
				if (stream.active && next < stream.end && queueTail.load() - queueHead.load() < SectorQueue && next < streamAt.load() + SectorsAhead)
					break;
				discWake.wait_for(hold, std::chrono::milliseconds(20));
			}
		}
		if (jobs)
		{
			for (ReadJob& job : readJobs)
			{
				job.data.assign(job.read.size, 0);
				uint8_t sector[2048];
				for (uint32_t done = 0, lba = job.read.lba; done < job.read.size; done += 2048, lba++)
				{
					std::lock_guard<std::mutex> hold(isoLock);
					if (!psx_cdrom_read_user_sector(lba, sector))
					{
						std::fprintf(stderr, "recomp disc: sector %u unreadable\n", lba);
						break;
					}
					std::memcpy(job.data.data() + done, sector, std::min<uint32_t>(2048, job.read.size - done));
				}
			}
			readsRead = true;
			continue;
		}
		Sector& out = sectorQueue[queueTail.load() % SectorQueue];
		bool ok;
		{
			std::lock_guard<std::mutex> hold(isoLock);
			ok = psx_native_raw_sector(next, out.raw);
		}
		if (!ok)
		{
			stream.active = false;
			continue;
		}
		out.lba = next, out.generation = generation;
		const uint8_t submode = out.raw[0x12];
		const bool audio = (submode & 0x04) != 0;
		const bool keep = stream.audioTrack || (audio ? (stream.mode & 0x40) != 0 && ((stream.mode & 0x08) == 0 || (out.raw[0x10] == stream.file && out.raw[0x11] == stream.channel)) : stream.ring || stream.toCpu);
		if (keep)
			queueTail.fetch_add(1);
		workerNext = ++next;
	}
}
void startThread()
{
	std::call_once(discStarted, [] {
		sectorQueue = new Sector[SectorQueue];
		std::thread(discThread).detach();
	});
}
void streamTo(uint32_t lba, uint32_t end, bool active, bool audioTrack, bool ring, bool toCpu, uint8_t mode, uint8_t file, uint8_t channel)
{
	startThread();
	std::lock_guard<std::mutex> hold(discLock);
	streamCommand.generation++;
	streamCommand.lba = lba, streamCommand.end = end, streamCommand.active = active, streamCommand.audioTrack = audioTrack, streamCommand.ring = ring;
	streamCommand.toCpu = toCpu;
	streamCommand.mode = mode, streamCommand.file = file, streamCommand.channel = channel;
	streamAt = lba;
	discWake.notify_one();
}

// a batch read: its data into RAM as a DMA would
void readsFinish()
{
	readsWaiting = false;
	uint32_t bytes = 0;
	for (const ReadJob& job : readJobs)
	{
		if (job.read.size == 0)
			continue;
		const uint32_t start = job.read.dest & 0x1FFFFC, live = 0x200000;
		const uint32_t span = std::min(job.read.size, start < live ? live - start : 0u);
		if (span != 0)
			overlay_capture_before_dma(start, span);
		for (uint32_t i = 0; i + 4 <= span; i += 4)
		{
			uint32_t word;
			std::memcpy(&word, job.data.data() + i, 4);
			psx_write_word(start + i, word);
		}
		if (span != 0)
		{
			dirty_ram_mark_executable_range(start, span & ~3u);
			overlay_capture_on_dma(start, span, memory_get_ram_ptr() + start);
		}
		bytes += job.read.size;
	}
	readJobs.clear();
	if (readsDone != nullptr)
		readsDone(bytes);
}

// ---- the drive, as the libraries' commands see it ----
PsxStreamAddresses stream;
void (*position)(uint32_t lba) = nullptr;
struct HostDrive
{
	bool streaming = false, audioTrack = false, trackEnded = false, ring = false, toCpu = false;
	uint32_t lba = 0, loc = 0, trackEnd = 0;
	uint8_t mode = 0, filterFile = 1, filterChannel = 0, command = 0;
	uint8_t response[8] = { 0x02 };		// the last command's (CdSync gives it)
	uint32_t responseSize = 1;
	float budget = 0;
	uint32_t ringWrite = 0;
	uint32_t generation = 0;
	uint32_t syncCallback = 0, readyCallback = 0, dataCallback = 0;
} drive;
unsigned xaSectors = 0, audioSectors = 0, ringFrames = 0, dataSectors = 0, cpuLost = 0, told = 0;
unsigned blanks = 0;
bool cdInterrupts = false;		// LIBCD's drive, its interrupts run from the blank's: a stream's data sectors go to the game

// the status byte: 0x02 the motor on, 0x20 reading, 0x80 playing (0x40 seeking, 0x10 the shell open: never)
uint8_t statusByte() { return drive.streaming ? (drive.audioTrack ? 0x82 : 0x22) : 0x02; }

void driveStop()
{
	if (drive.streaming)
		streamTo(0, 0, false, false, false, false, 0, 0, 0);
	drive.streaming = drive.ring = drive.audioTrack = drive.toCpu = false;
}
void driveRead(uint32_t lba, bool ring)
{
	if (told++ < 40)
		std::fprintf(stderr, "recomp disc: stream from sector %u, mode %02X, filter %u/%u%s, blank %u\n", lba, drive.mode,
				drive.filterFile, drive.filterChannel, ring ? ", a movie" : "", blanks);
	drive.lba = lba, drive.streaming = true, drive.audioTrack = false, drive.ring = ring, drive.budget = 0;
	drive.toCpu = !ring && cdInterrupts;
	if (ring)
		drive.ringWrite = 0;
	psx_native_xa_start();
	drive.generation = streamCommand.generation + 1;
	streamTo(lba, 0xFFFFFFFFu, true, false, ring, drive.toCpu, drive.mode, drive.filterFile, drive.filterChannel);
}
void drivePlay(uint32_t lba)
{
	if (told++ < 40)
		std::fprintf(stderr, "recomp disc: audio track from sector %u\n", lba);
	drive.lba = lba, drive.streaming = true, drive.audioTrack = true, drive.ring = false, drive.trackEnded = false, drive.budget = 0;
	// to the next track's start
	drive.trackEnd = psx_native_disc_sectors();
	const int tracks = psx_native_track_count();
	for (int t = 1; t <= tracks; t++)
	{
		const uint32_t start = psx_native_track_start(t);
		if (start > lba && start < drive.trackEnd)
			drive.trackEnd = start;
	}
	drive.generation = streamCommand.generation + 1;
	streamTo(lba, drive.trackEnd, true, true, false, false, drive.mode, 0, 0);
}
// a drive command (CdlSetloc ...) and its parameters in guest memory, done as it's given: its response kept (the status,
// or what the command answers) and written to result if there is one
void driveCommand(uint32_t command, uint32_t param, uint32_t result)
{
	// (a read's, a seek's or a play's parameters are where: a Setloc first)
	if (param != 0 && (command == 0x02 || command == 0x03 || command == 0x06 || command == 0x15 || command == 0x16 || command == 0x1B))
		drive.loc = psx_disc_lba(param);
	drive.command = (uint8_t)command;
	switch (command)
	{
	case 0x03:	// Play
		drivePlay(drive.loc);
		break;
	case 0x06:	// ReadN
	case 0x1B:	// ReadS
		driveRead(drive.loc, false);
		break;
	case 0x07:	// Standby
	case 0x08:	// Stop
	case 0x09:	// Pause
		driveStop();
		break;
	case 0x0D:	// Setfilter
		if (param != 0)
			drive.filterFile = psx_mod_read_byte(param), drive.filterChannel = psx_mod_read_byte(param + 1);
		break;
	case 0x0E:	// Setmode
		if (param != 0)
			drive.mode = psx_mod_read_byte(param);
		break;
	case 0x15:	// SeekL
	case 0x16:	// SeekP: the head there, reading no more
		driveStop();
		drive.lba = drive.loc;
		break;
	case 0x11:	// GetlocP
		if (position != nullptr)
			position(drive.lba);
		break;
	default:
		break;
	}
	uint8_t *r = drive.response;
	r[0] = statusByte();
	drive.responseSize = 1;
	switch (command)
	{
	case 0x0F:	// Getparam: the status, the mode, 0, the filter's file and channel
		r[1] = drive.mode, r[2] = 0, r[3] = drive.filterFile, r[4] = drive.filterChannel;
		drive.responseSize = 5;
		break;
	case 0x10:	// GetlocL: the sector's header (its position, mode 2) and subheader (the filter's file and channel)
		msf(drive.lba, r);
		r[3] = 2, r[4] = drive.filterFile, r[5] = drive.filterChannel, r[6] = 0, r[7] = 0;
		drive.responseSize = 8;
		break;
	case 0x11:	// GetlocP: the track and index, the position in the track, on the disc
	{
		const int tracks = psx_native_track_count();
		int track = 1;
		for (int t = 2; t <= tracks; t++)
			if (psx_native_track_start(t) <= drive.lba)
				track = t;
		const uint32_t in = drive.lba - std::min(drive.lba, psx_native_track_start(track));
		r[0] = toBcd((uint32_t)track), r[1] = 1, r[2] = toBcd(in / 4500), r[3] = toBcd(in / 75 % 60), r[4] = toBcd(in % 75);
		msf(drive.lba, r + 5);
		drive.responseSize = 8;
		break;
	}
	case 0x13:	// GetTN: the status, the first track and the last
		r[1] = 1, r[2] = toBcd((uint32_t)psx_native_track_count());
		drive.responseSize = 3;
		break;
	case 0x14:	// GetTD: the status, a track's start (track 0: the disc's end) as minute and second
	{
		const uint32_t track = param != 0 ? fromBcd(psx_mod_read_byte(param)) : 0;
		uint8_t loc[3];
		msf(track == 0 ? psx_native_disc_sectors() : psx_native_track_start((int)track), loc);
		r[1] = loc[0], r[2] = loc[1];
		drive.responseSize = 3;
		break;
	}
	default:
		break;
	}
	if (result != 0)
		for (uint32_t i = 0; i < drive.responseSize; i++)
			psx_mod_write_byte(result + i, r[i]);
}

// a movie's video sector into the game's ring, as LIBCD's handler leaves it: the frame's sectors contiguous (their headers
// beside them, a frame that won't fit before the end leaving a wrap mark), status 2 on its first header when complete.
// False: no room yet (the stream waits: no frame is ever dropped).
bool ringSector(const uint8_t *user)
{
	const uint16_t *id = (const uint16_t *)user;
	const uint32_t index = id[2], count = id[3];
	const uint32_t ring = ramWord(stream.ring) & 0x1FFFFF, slots = ramWord(stream.ringSize);
	if (id[0] != 0x0160 || count == 0 || count > slots || index >= count)
		return true;
	auto header = [&](uint32_t slot) { return (uint16_t *)(g_psx_ram + ring + slot * 0x20); };
	if (index == 0)
	{
		uint32_t at = drive.ringWrite;
		// (a frame may not end on the ring's last slot: StFreeRing would leave the game's read position past the ring)
		if (at + count >= slots)
		{
			if (at < slots)
			{
				if (*header(at) > 1)
					return false;
				*header(at) = 1;
			}
			at = 0;
		}
		for (uint32_t i = 0; i < count; i++)
			if (*header(at + i) > 1)
				return false;
		drive.ringWrite = at;
	}
	const uint32_t slot = drive.ringWrite + index;
	if (slot >= slots)
		return true;
	std::memcpy(header(slot), user, 0x20);
	std::memcpy(g_psx_ram + ring + slots * 0x20 + slot * 0x7E0, user + 0x20, 0x7E0);
	*header(slot) = 3;	// in use, not ready
	if (index + 1 == count)
	{
		*header(drive.ringWrite) = 2;	// the frame ready for StGetNext
		ringFrames++;
		drive.ringWrite += count;
		if (drive.ringWrite >= slots)
			drive.ringWrite = 0;
	}
	return true;
}

// a stream's data sectors for the game's CdReadyCallback, from the blank they arrive at to the blank's interrupt (each from
// its header on: CdGetSector takes the user data, or the whole sector in mode 0x20)
struct CpuSector
{
	uint8_t data[2340];
};
constexpr uint32_t CpuSectors = 8;
CpuSector cpuQueue[CpuSectors];
uint32_t cpuHead = 0, cpuTail = 0;
const uint8_t *cpuSector = nullptr;		// the one the callback is given (CdGetSector's)
uint32_t cpuTaken = 0, cpuSize = 0;
void sectorToCpu(const uint8_t *raw)
{
	if (cpuTail - cpuHead == CpuSectors)	// not taken in time: lost, as from the drive's buffer
		cpuHead++, cpuLost++;
	std::memcpy(cpuQueue[cpuTail++ % CpuSectors].data, raw + 12, sizeof(CpuSector::data));
	dataSectors++;
}
// a guest function run as an interrupt runs one, from code that's an interrupt's: what it interrupts keeps its registers
void interruptCall(CPUState *cpu, uint32_t function, uint32_t a0, uint32_t a1)
{
	uint32_t gpr[32];
	std::memcpy(gpr, cpu->gpr, sizeof gpr);
	const uint32_t hi = cpu->hi, lo = cpu->lo, pc = cpu->pc;
	cpu->gpr[4] = a0, cpu->gpr[5] = a1;
	psx_dispatch_call(cpu, function, gpr[31]);
	std::memcpy(cpu->gpr, gpr, sizeof gpr);
	cpu->hi = hi, cpu->lo = lo, cpu->pc = pc;
}
// LIBETC's handler of the blank's interrupt (it then runs as the game's): the drive's interrupts since the last, each data
// sector to the game's CdReadyCallback (CdlDataReady; its result pointer 0, the library's own buffer not kept)
int onBlankInterrupt(CPUState *cpu, uint32_t)
{
	for (; cpuHead != cpuTail; cpuHead++)
	{
		if (drive.readyCallback == 0)
			continue;
		cpuSector = cpuQueue[cpuHead % CpuSectors].data + ((drive.mode & 0x20) != 0 ? 0 : 12);
		cpuTaken = 0, cpuSize = (drive.mode & 0x20) != 0 ? 2340 : 2048;
		interruptCall(cpu, drive.readyCallback, 1, 0);
		cpuSector = nullptr;
	}
	return 0;
}

// ---- LIBDS, and what LIBCD shares with it ----
int returnOne(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = 1;
	return 1;
}
int returnZero(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = 0;
	return 1;
}
uint32_t initVol = 0;
// LIBCD's CD_initvol as the library runs it (the SPU's CD volume), the CD's sound mixed straight
void cdAudioOn(CPUState *cpu)
{
	if (initVol != 0)
	{
		const uint32_t ra = cpu->gpr[31];
		psx_dispatch_call(cpu, initVol, ra);
		cpu->gpr[31] = ra;
	}
	psx_native_cd_mix(0x80, 0, 0x80, 0);
}
int dsInit(CPUState *cpu, uint32_t)
{
	cdAudioOn(cpu);
	cpu->gpr[2] = 1;
	return 1;
}
int dsReset(CPUState *cpu, uint32_t)
{
	driveStop();
	cpu->gpr[2] = 1;
	return 1;
}
// DsPacket(mode, position, command, callback, count)
int dsPacket(CPUState *cpu, uint32_t)
{
	drive.mode = (uint8_t)cpu->gpr[4];
	if (cpu->gpr[5] != 0)
		drive.loc = psx_disc_lba(cpu->gpr[5]);
	driveCommand(cpu->gpr[6], 0, 0);
	cpu->gpr[2] = 1;
	return 1;
}
// DsCommand(command, parameters, callback, count)
int dsCommand(CPUState *cpu, uint32_t)
{
	driveCommand(cpu->gpr[4] & 0xFF, cpu->gpr[5], 0);
	cpu->gpr[2] = 1;
	return 1;
}
// DsControl, DsControlB, DsControlF(command, parameters, result)
int onControl(CPUState *cpu, uint32_t)
{
	driveCommand(cpu->gpr[4] & 0xFF, cpu->gpr[5], cpu->gpr[6]);
	cpu->gpr[2] = 1;
	return 1;
}
int onMix(CPUState *cpu, uint32_t)
{
	const uint32_t v = cpu->gpr[4];
	psx_native_cd_mix(psx_mod_read_byte(v), psx_mod_read_byte(v + 1), psx_mod_read_byte(v + 2), psx_mod_read_byte(v + 3));
	cpu->gpr[2] = 1;
	return 1;
}
int dsStatus(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = statusByte();
	return 1;
}
int dsSync(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = 2;	// complete
	return 1;
}
int dsReady(CPUState *cpu, uint32_t)
{
	// 4: an audio track's end; otherwise nothing new
	cpu->gpr[2] = drive.trackEnded ? 4 : 0;
	drive.trackEnded = false;
	return 1;
}
int dsSyncCallback(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = drive.syncCallback, drive.syncCallback = cpu->gpr[4];
	return 1;
}
int onReadyCallback(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = drive.readyCallback, drive.readyCallback = cpu->gpr[4];
	return 1;
}
int dsDataCallback(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = drive.dataCallback, drive.dataCallback = cpu->gpr[4];
	return 1;
}
// a read to stream, by its mode: bit 8 (CdlModeStream), a movie's: its sectors into StSetRing's ring
void read2(uint32_t lba, uint32_t mode)
{
	deadstation::libs::ramDump();
	drive.mode = (uint8_t)mode;
	driveRead(lba, (mode & 0x100) != 0);
}
// DsRead2(position, mode)
int dsRead2(CPUState *cpu, uint32_t)
{
	read2(psx_disc_lba(cpu->gpr[4]), cpu->gpr[5]);
	cpu->gpr[2] = 1;
	return 1;
}
// CdRead2(mode): from where the last Setloc left the drive
int cdRead2(CPUState *cpu, uint32_t)
{
	read2(drive.loc, cpu->gpr[4]);
	cpu->gpr[2] = 1;
	return 1;
}
// DsGetToc(table): [0] the disc's end, [t] track t's start, as minute, second, 0, 0
int dsGetToc(CPUState *cpu, uint32_t)
{
	const uint32_t table = cpu->gpr[4];
	const int tracks = psx_native_track_count();
	toMsf(psx_native_disc_sectors(), table);
	for (int t = 1; t <= tracks; t++)
		toMsf(psx_native_track_start(t), table + 4u * (uint32_t)t);
	cpu->gpr[2] = (uint32_t)tracks;
	return 1;
}
// DsSearchFile(CdlFILE *, name): position (BCD), size, the name
int onSearchFile(CPUState *cpu, uint32_t)
{
	char path[64] = {};
	for (uint32_t i = 0; i < sizeof(path) - 1; i++)
		if ((path[i] = (char)psx_mod_read_byte(cpu->gpr[5] + i)) == 0)
			break;
	const uint32_t file = cpu->gpr[4];
	uint32_t lba = 0, size = 0;
	if (!isoFind(path, lba, size))
	{
		std::fprintf(stderr, "recomp disc: no file %s in the disc image\n", path);
		cpu->gpr[2] = 0;
		return 1;
	}
	psx_mod_write_word(file, 0);
	toMsf(lba, file);
	psx_mod_write_word(file + 4, size);
	const char *base = std::strrchr(path, '\\');
	base = base != nullptr ? base + 1 : path;
	for (uint32_t i = 0; i < 16; i++)
		psx_mod_write_byte(file + 8 + i, i < std::strlen(base) ? (uint8_t)base[i] : 0);
	std::fprintf(stderr, "recomp disc: %s at sector %u, %u bytes\n", path, lba, size);
	cpu->gpr[2] = file;
	return 1;
}
// ---- LIBCD ----
int cdInit(CPUState *cpu, uint32_t)
{
	driveStop();
	cdAudioOn(cpu);
	drive.readyCallback = 0;
	cpu->gpr[2] = 1;
	return 1;
}
// CdSync(mode, result): the command complete (CdlComplete), its response in result
int cdSync(CPUState *cpu, uint32_t)
{
	if (cpu->gpr[5] != 0)
		for (uint32_t i = 0; i < drive.responseSize; i++)
			psx_mod_write_byte(cpu->gpr[5] + i, drive.response[i]);
	cpu->gpr[2] = 2;
	return 1;
}
int cdLastCom(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = drive.command;
	return 1;
}
// CdDiskReady(mode): the disc in, the shell closed (CdlComplete)
int cdDiskReady(CPUState *cpu, uint32_t)
{
	cpu->gpr[2] = 2;
	return 1;
}
// CdGetSector(buffer, words): from the data sector the ready callback is given, on from what's been taken
int cdGetSector(CPUState *cpu, uint32_t)
{
	const uint32_t to = cpu->gpr[4], bytes = cpu->gpr[5] * 4;
	if (cpuSector == nullptr || cpuTaken + bytes > cpuSize)
	{
		cpu->gpr[2] = 0;
		return 1;
	}
	for (uint32_t i = 0; i < bytes; i += 4)
	{
		uint32_t word;
		std::memcpy(&word, cpuSector + cpuTaken + i, 4);
		guestSetWord(to + i, word);
	}
	cpuTaken += bytes;
	cpu->gpr[2] = 1;
	return 1;
}
// CdRead(sectors, buffer, mode): from where the last Setloc left the drive, a batch on the disc thread (an earlier
// batch, the game's or the module's, finished first: one at a time)
bool cdReading = false;
uint32_t cdReadSectors = 0, cdReadAsked = ~0u;
int cdRead(CPUState *cpu, uint32_t)
{
	const uint32_t sectors = cpu->gpr[4], mode = cpu->gpr[6] & 0xFF;
	if ((mode & 0x20) != 0)
	{
		std::fprintf(stderr, "recomp disc: CdRead of whole sectors (mode %02X), which no module has needed: not read\n", mode);
		cpu->gpr[2] = 0;
		return 1;
	}
	while (psx_disc_reads_busy())
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	drive.mode = (uint8_t)mode;
	const PsxDiscRead read { drive.loc, cpu->gpr[5], sectors * 2048 };
	psx_disc_reads(&read, 1, nullptr);
	drive.loc += sectors;
	cdReading = true, cdReadSectors = sectors;
	cpu->gpr[2] = 1;
	return 1;
}
// CdReadSync(mode, result): the sectors left, none once they're in RAM; mode 0 waits for them. Asked twice in one blank,
// the game is waiting in a loop: guest time to the blank, which brings them
int cdReadSync(CPUState *cpu, uint32_t)
{
	if (cdReading && psx_disc_reads_busy())
	{
		if (cpu->gpr[4] != 0)
		{
			if (cdReadAsked == blanks)
				deadstation_to_blank();
			cdReadAsked = blanks;
			cpu->gpr[2] = cdReadSectors;
			return 1;
		}
		while (psx_disc_reads_busy())
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	cdReading = false;
	if (cpu->gpr[5] != 0)
		psx_mod_write_byte(cpu->gpr[5], statusByte());
	cpu->gpr[2] = 0;
	return 1;
}

// StGetNext with no frame ready: the movie's loop would spin until the blank that brings the next (its own body then runs
// and answers "not ready"), so guest time goes to that blank
int stGetNext(CPUState *, uint32_t)
{
	if (!drive.ring)
		return 0;
	const uint32_t ring = ramWord(stream.ring) & 0x1FFFFF;
	const uint32_t slot = ramWord(stream.readSlot);
	uint16_t status = *(const uint16_t *)(g_psx_ram + ring + slot * 0x20);
	if (status == 1)
		status = *(const uint16_t *)(g_psx_ram + ring);
	if (status != 2)
		deadstation_to_blank();
	return 0;
}
}

uint32_t psx_disc_lba(uint32_t at)
{
	const uint32_t m = psx_mod_read_byte(at), s = psx_mod_read_byte(at + 1), f = psx_mod_read_byte(at + 2);
	const uint32_t lba = (fromBcd((uint8_t)m) * 60u + fromBcd((uint8_t)s)) * 75u + fromBcd((uint8_t)f);
	return lba >= 150 ? lba - 150 : 0;
}

void psx_disc_reads(const PsxDiscRead *reads, int count, void (*done)(uint32_t bytes))
{
	readJobs.clear();
	readJobs.resize((size_t)std::max(count, 0));
	for (int i = 0; i < count; i++)
		readJobs[(size_t)i].read = reads[i];
	readsDone = done;
	readsWaiting = true;
	startThread();
	std::lock_guard<std::mutex> hold(discLock);
	readsRead = false;
	readsQueued = true;
	discWake.notify_one();
}

bool psx_disc_reads_busy()
{
	if (readsWaiting && readsRead.load())
		readsFinish();
	return readsWaiting;
}

namespace deadstation::libs
{
static bool discInstalled = false;

void installDisc(const char *id, const PsxSdkAddresses& a)
{
	stream = a.stream;
	position = a.streamPosition;
	initVol = a.cd.initVol;
	const auto filter = [id](uint32_t at, PSXModFunctionFilterCallback f) {
		if (at != 0)
			psx_mod_register_function_filter_plugin(id, at, f);
	};
	const PsxLibdsAddresses& ds = a.ds;
	filter(ds.init, dsInit);
	filter(ds.reset, dsReset);
	filter(ds.close, dsReset);
	filter(ds.command, dsCommand);
	filter(ds.packet, dsPacket);
	filter(ds.sync, dsSync);
	filter(ds.dataSync, dsSync);
	filter(ds.ready, dsReady);
	for (uint32_t f : { ds.flush, ds.systemStatus, ds.getSector, ds.getSector2, ds.startReadySystem, ds.endReadySystem, ds.readySystemMode })
		filter(f, returnOne);
	for (uint32_t f : { ds.queueLen, ds.shellOpen })
		filter(f, returnZero);
	filter(ds.status, dsStatus);
	filter(ds.mix, onMix);
	for (uint32_t f : { ds.controlF, ds.control, ds.controlB })
		filter(f, onControl);
	filter(ds.getToc, dsGetToc);
	filter(ds.read2, dsRead2);
	filter(ds.searchFile, onSearchFile);
	filter(ds.syncCallback, dsSyncCallback);
	filter(ds.readyCallback, onReadyCallback);
	filter(ds.dataCallback, dsDataCallback);
	const PsxLibcdAddresses& cd = a.cd;
	filter(cd.init, cdInit);
	filter(cd.reset, dsReset);
	filter(cd.flush, returnOne);
	filter(cd.sync, cdSync);
	filter(cd.lastCom, cdLastCom);
	filter(cd.diskReady, cdDiskReady);
	filter(cd.readyCallback, onReadyCallback);
	for (uint32_t f : { cd.control, cd.controlF, cd.controlB })
		filter(f, onControl);
	filter(cd.mix, onMix);
	filter(cd.getSector, cdGetSector);
	filter(cd.searchFile, onSearchFile);
	filter(cd.read, cdRead);
	filter(cd.readSync, cdReadSync);
	filter(cd.read2, cdRead2);
	cdInterrupts = cd.readyCallback != 0 && a.vsyncInterrupt != 0;
	if (cdInterrupts)
		filter(a.vsyncInterrupt, onBlankInterrupt);
	filter(a.stream.getNext, stGetNext);
	discInstalled = ds.init != 0 || cd.init != 0 || a.stream.getNext != 0;
}

// each vertical blank: a batch read's data into RAM, and the sectors the drive would have reached
void discBlank()
{
	if (++blanks % 600 == 0 && discInstalled)
		std::fprintf(stderr, "recomp disc: so far %u XA sectors, %u audio track sectors, %u movie frames, %u data sectors to the game (%u lost)\n",
				xaSectors, audioSectors, ringFrames, dataSectors, cpuLost);
	if (readsWaiting && readsRead.load())
		readsFinish();
	if (!drive.streaming)
		return;
	// (as fast as the CD's sound is being played: sound doesn't go by frames. A console's 75 sectors a second at a 60 Hz blank)
	drive.budget = std::min(drive.budget + (drive.audioTrack ? 1.25f : (drive.mode & 0x80) ? 2.5f : 1.25f) * (float)spu_cd_pace(), 16.f);
	discWake.notify_one();
	while (drive.budget >= 1.f && drive.streaming)
	{
		if (drive.audioTrack && drive.lba >= drive.trackEnd)
		{
			drive.streaming = false, drive.trackEnded = true;
			return;
		}
		// an earlier stream's sectors out first: a full queue of them would stop the disc thread reading this one's
		uint32_t head = queueHead.load();
		const uint32_t tail = queueTail.load();
		while (head != tail && sectorQueue[head % SectorQueue].generation != drive.generation)
			queueHead = ++head;
		// not read yet: the stream waits for the disc thread (nothing here waits)
		if (workerGeneration.load() != drive.generation || workerNext.load() <= drive.lba)
			return;
		if (head != tail && sectorQueue[head % SectorQueue].lba == drive.lba)
		{
			const uint8_t *raw = sectorQueue[head % SectorQueue].raw;
			if (drive.audioTrack)
				psx_native_cdda_sector(raw), audioSectors++;
			else if ((raw[0x12] & 0x04) != 0)
			{
				psx_native_xa_sector(raw);
				xaSectors++;
				if (!drive.ring && position != nullptr)
					position(drive.lba);
			}
			else if (drive.ring)
			{
				if (!ringSector(raw + 24))
					return;	// the frame waits for room; the budget stays
			}
			else if (drive.toCpu)
				sectorToCpu(raw);
			queueHead = head + 1;
		}
		drive.lba++;
		streamAt = drive.lba;
		drive.budget -= 1.f;
	}
}
}
