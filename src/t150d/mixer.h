/*
 * mixer.h - the host side mixer for the classic Logitech protocol.
 *
 * The G923 in its PlayStation edition renders four things itself: one
 * constant force and three conditions. Every other effect a game can create
 * has to be computed on the host and summed into that one constant, again
 * and again while it plays. RESEARCH.md G3 has the evidence. This is that
 * computation, and nothing else: it is handed the effects the session holds
 * and the current time, and it hands back the packets that would bring the
 * wheel's four slots up to date.
 *
 * Like the session it reads no clock and touches no device, so
 * tests/mixer_check.c can drive it through simulated time on any machine.
 *
 * session.c drives it for a wheel whose descriptor sets host_mixer. It is
 * tested on a G923 and works, and no G29 has been near it. The wire layout is
 * the one RESEARCH.md G3 reads out of the Linux drivers. The code is this
 * project's own, because those drivers are GPL and this project is not.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_MIXER_H
#define T150_MIXER_H

#include <stddef.h>
#include <stdint.h>

#include "t150/effect.h"
#include "wire.h"

/*
 * The wheel's force slots. Slot 0 is the constant force, and the other
 * three each take one condition.
 */
#define T150_MIX_SLOTS		4u
#define T150_MIX_CONSTANT	0u

/* Every command is one output report of this many bytes. */
#define T150_MIX_CMD_LEN	7u

/*
 * How often new-lg4ff recomputes the sum, and so the interval a caller
 * should aim for while anything time varying plays. It is that driver's
 * default rather than a measurement of this wheel.
 */
#define T150_MIX_PERIOD_MS	2u

/* The packets the setup sends: the loop mode, then every slot. */
#define T150_MIX_SETUP_LEN	(1u + T150_MIX_SLOTS)

/* One effect as the session holds it. */
struct t150_mix_effect {
	/*
	 * Downgraded and with its own gain already folded in, as the session
	 * stores it. Kept by pointer, since the session owns it.
	 */
	const struct t150_effect *ef;
	uint64_t	 started_ms;	/* when the game started it */
	uint8_t		 iterations;	/* 0 plays it once, as for the T150 */
};

/* What the mixer believes the wheel holds. */
struct t150_mix {
	uint8_t		 sent[T150_MIX_SLOTS][T150_MIX_CMD_LEN];
	/* Whether sent[] is what the wheel has, slot by slot. */
	uint8_t		 known[T150_MIX_SLOTS];
	/*
	 * Which effect holds each condition slot, as its own slot number plus
	 * one, 0 for none, so wider than a slot number: every one of those
	 * has to be told apart from none. A condition keeps its wire slot for
	 * as long as it runs with any strength of its own, so stopping one
	 * never moves another.
	 */
	uint16_t	 owner[T150_MIX_SLOTS];
	/*
	 * Whether the last pass left work for the next one: a slot it stopped
	 * so that it could be loaded, a condition waiting for a slot that pass
	 * freed, or packets it had no room for. Nothing about the effects says
	 * so, so a caller deciding when to pass again has to ask this.
	 */
	uint8_t		 pending;
};

/*
 * Forget everything, so the next pass states every slot. For a fresh wheel,
 * and for a caller whose write failed: the mixer records a packet as sent
 * when it hands it out, so a refused write has to be undone this way.
 */
void	t150_mix_forget(struct t150_mix *m);

/*
 * The packets that leave the wheel quiet and the mixer knowing it: the loop
 * mode new-lg4ff sets before anything else, then all four slots stopped.
 * Returns how many, which is T150_MIX_SETUP_LEN, or 0 when max is smaller
 * than that.
 */
size_t	t150_mix_setup(struct t150_mix *m, struct t150_wire *out, size_t max);

/*
 * The force one effect contributes at now_ms, in DirectInput units before
 * the device gain: its envelope, its waveform, and for a constant or a ramp
 * the direction. 0 for a condition, which the wheel renders itself, and for
 * an effect outside its window.
 */
int32_t	t150_mix_level(const struct t150_mix_effect *fx, uint64_t now_ms);

/*
 * Whether an effect is inside its window at now_ms: past its start delay,
 * and not past its duration times its iterations.
 */
int	t150_mix_running(const struct t150_mix_effect *fx, uint64_t now_ms);

/*
 * The next moment at or after now_ms when what an effect contributes can
 * change: now_ms itself while it changes continuously, as a periodic, a
 * ramp, an attack or a fade does, otherwise when its start delay runs out,
 * its fade begins, its next iteration starts its envelope again, or it ends.
 * UINT64_MAX when nothing about it will change again.
 */
uint64_t t150_mix_next(const struct t150_mix_effect *fx, uint64_t now_ms);

/*
 * One pass. Sums every running constant, ramp and periodic into slot 0,
 * gives each running condition with any strength a slot of its own while one
 * is free, scales the lot by the device gain, 0 to 10000, since this wheel has
 * no gain of its own on the wire, and writes into out the commands for the
 * slots whose state differs from what the wheel holds, recording them as sent.
 *
 * Returns how many packets it wrote, at most T150_MIX_SLOTS. With max less
 * than that it may leave a changed slot for the next pass; it never writes
 * past max.
 *
 * Each effect's slot field is what identifies it from one pass to the next,
 * so two running conditions must not share one; the second is left out.
 */
size_t	t150_mix_pass(struct t150_mix *m, const struct t150_mix_effect *fx,
	    size_t n, uint32_t device_gain, uint64_t now_ms,
	    struct t150_wire *out, size_t max);

#endif /* T150_MIXER_H */
