// Frame-loop services (frame.h)
#include "frame.h"

#include <algorithm>

extern "C" {
#include "interrupts.h"
#include "psx_cycles.h"
#include "timers.h"
#include "cdrom.h"
#include "dma.h"
#include "sio.h"
extern uint32_t i_mask, i_stat;
extern uint32_t psx_cycle_rate;		// patch 0030

uint32_t deadstation_game_frames = 0;
double deadstation_frame_period_ms = 1000.0 / 60.0;
int deadstation_no_present = 0;
}

namespace
{
// guest time forward, at the PlayStation's own rate (256: a cycle a cycle)
void advance(uint32_t cycles)
{
	psx_cyc_batch_flush();
	const uint32_t rate = psx_cycle_rate;
	psx_cycle_rate = 256u;
	psx_advance_cycles(std::max(cycles, 1u));
	psx_cycle_rate = rate;
}
}

void deadstation_to_blank()
{
	advance(interrupts_cycles_to_vblank() + 1u);
}

void deadstation_to_interrupt()
{
	advance(std::min(timers_cycles_to_irq(i_mask), interrupts_cycles_to_vblank() + 1u));
}

void deadstation_to_next_interrupt()
{
	if ((i_stat & i_mask) != 0)
		return;
	advance(std::min({ timers_cycles_to_irq(i_mask), cdrom_cycles_to_irq(i_mask), dma_cycles_to_irq(i_mask), sio_cycles_to_irq(i_mask),
			interrupts_cycles_to_vblank() + 1u }));
}

bool deadstation::RealTime::pass(Clock::time_point at, bool held, unsigned most)
{
	const double period = deadstation_frame_period_ms;
	const double since = std::chrono::duration<double, std::milli>(at - from).count();
	if (from == Clock::time_point {} || held || since > (double)kept * period + period * 12)
	{
		from = at;
		kept = 0;
	}
	else
	{
		kept++;
		const double behind = since - (double)kept * period;
		if (behind < 0)
		{
			from = at;
			kept = 0;
		}
		else if (behind >= period && skipped < most)
		{
			skipped++;
			return true;
		}
	}
	skipped = 0;
	return false;
}
