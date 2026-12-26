/*
 * wheel_t150.c - the T150, as the daemon sees it outside the effect path.
 *
 * Nothing here is new knowledge. The identity and boot switch come from
 * t150.h and the packets from the encoders in src/lib/encode.c, in the order
 * the backend and the session used to write them inline: the autocentre
 * force before its enable flag, which is the order crossover-wheelctl uses and
 * the one RESEARCH.md A15 was measured with. See t150d.h for what this
 * descriptor covers and why the effect path is not part of it.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stddef.h>
#include <stdint.h>

#include "t150/encode.h"
#include "t150/t150.h"
#include "t150d.h"

_Static_assert(T150_SEQ_MAX >= T150_SLOT_MAX,
    "the scrub is one stop per slot and must fit in a sequence");

/*
 * Wrap one packet an encoder has written into out->buf. An encoder never
 * writes past the length it was given and returns 0 when the packet does not
 * fit, so len is at most T150_PKT_MAX here.
 */
static size_t
one(struct t150_wire *out, size_t len)
{
	if (len == 0)
		return 0;
	out->len = (uint8_t)len;

	return 1;
}

static size_t
t150_scrub(struct t150_wire *out, size_t max)
{
	size_t i;

	if (max < T150_SLOT_MAX)
		return 0;
	for (i = 0; i < T150_SLOT_MAX; i++)
		if (one(&out[i], t150_enc_control(out[i].buf,
		    sizeof(out[i].buf), (uint8_t)i, 0, 0)) == 0)
			return 0;

	return T150_SLOT_MAX;
}

/*
 * Both packets, because the enable flag alone releases nothing: clearing it
 * leaves the wheel gripped, which is PROTOCOL.md's warning and was measured.
 */
static size_t
t150_autocenter(struct t150_wire *out, size_t max, uint32_t force)
{
	if (max < 2)
		return 0;
	if (one(&out[0], t150_enc_autocenter_force(out[0].buf,
	    sizeof(out[0].buf), force)) == 0)
		return 0;
	if (one(&out[1], t150_enc_autocenter_enable(out[1].buf,
	    sizeof(out[1].buf), force != 0)) == 0)
		return 0;

	return 2;
}

static size_t
t150_input(struct t150_wire *out, size_t max, int open)
{
	if (max < 1)
		return 0;
	if (open)
		return one(out, t150_enc_input_open(out->buf,
		    sizeof(out->buf)));

	return one(out, t150_enc_input_close(out->buf, sizeof(out->buf)));
}

static size_t
t150_gain(struct t150_wire *out, size_t max, uint32_t gain)
{
	if (max < 1)
		return 0;

	return one(out, t150_enc_gain(out->buf, sizeof(out->buf), gain));
}

static size_t
t150_range(struct t150_wire *out, size_t max, unsigned int degrees)
{
	if (max < 1)
		return 0;

	return one(out, t150_enc_range(out->buf, sizeof(out->buf), degrees));
}

const struct t150_wheel t150_wheel_t150 = {
	.vid		= T150_VID,
	.pid		= T150_PID_FIRMWARE,
	.boot_pid	= T150_PID_BOOT,
	.boot_switch	= T150_SWITCH_VALUE,
	.range_min	= T150_RANGE_MIN,
	.range_max	= T150_RANGE_MAX,
	.scrub		= t150_scrub,
	.autocenter	= t150_autocenter,
	.input		= t150_input,
	.gain		= t150_gain,
	.range		= t150_range,
	.leds_count	= 0,		/* it has no rev lights */
	.leds		= NULL,
};
