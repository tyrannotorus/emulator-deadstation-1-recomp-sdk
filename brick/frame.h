// Frame-loop services for a module, on the game's thread: its frames counted where it makes them, its waits for the
// vertical blank taken straight to the blank, real time kept against the panel's period.
#pragma once
#include <chrono>
#include <cstdint>

extern "C" {
// The game's own frames: a module adds one where the game finishes building a frame (its frame end), never one a present.
// The perf line and Show FPS count these (host.cpp).
extern uint32_t deadstation_game_frames;
// The panel's period in ms, the pacer's (Panel::matchRate): what a frame of real time is
extern double deadstation_frame_period_ms;
// The next vertical blank shows nothing new and isn't to be shown at all: a step of the game with no frame to give (its
// time still passes, the pacer letting it)
extern int deadstation_no_present;
}

// Guest time straight to the next vertical blank: the devices catch up in one service, its interrupt pending, and the game's
// next interrupt check takes it (its handler counts it, its callbacks run). A wait for the blank that costs nothing, at the
// PlayStation's own cycle rate whatever the module set (psx_cycle_rate). From a function filter: interrupts are never
// delivered from here.
void deadstation_to_blank();
// The same to whichever comes first, the next blank or the next root counter interrupt (a frame that ends on a timer)
void deadstation_to_interrupt();
// The same to whichever comes first, the next blank or any device's next interrupt it can take (the root counters', the
// drive's, DMA's, the serial port's): for a wait that polls for what an interrupt's handler sets (a TestEvent loop), its
// time in one step. Nothing while an interrupt is pending.
void deadstation_to_next_interrupt();

namespace deadstation
{
// Real time kept against the panel's period, for a game whose logic runs at every blank: each pass says when it reached its
// blank; a whole period behind, the next pass is to be logic alone, drawing nothing, at most `most` such in a row. Ahead of
// time, after a long stop (more than 12 periods), or a pass the pacer held (one with no frame that took most of a period:
// it's owed nothing), the count starts again.
class RealTime
{
public:
	using Clock = std::chrono::steady_clock;
	// at: when the pass reached its blank; true: the next pass draws nothing
	bool pass(Clock::time_point at, bool held, unsigned most);
	void reset() { from = Clock::time_point {}; }

private:
	Clock::time_point from {};
	unsigned kept = 0, skipped = 0;
};
}
