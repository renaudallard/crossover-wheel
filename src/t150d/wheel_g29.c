/*
 * wheel_g29.c - the Logitech G29 as the daemon sees it outside the effect
 * path.
 *
 * It speaks the classic protocol the G923's PlayStation edition does, on
 * the same sixteen byte report, so it is driven by the same host mixer and
 * the commands in wheel_classic.c. Only its identity and its switch differ.
 * Everything here is read from new-lg4ff and the G29's own firmware,
 * RESEARCH.md G13 to G15, and no G29 has been near it.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stddef.h>
#include <stdint.h>

#include "t150/g29.h"
#include "t150d.h"

_Static_assert(G29_SWITCH_LEN * G29_SWITCH_COUNT <= T150_PKT_MAX - 1,
    "the switch reports must fit the descriptor's boot report");

static int
g29_boot_ident(unsigned int release)
{
	return g29_release_is_g29(release);
}

/*
 * As the G923: no input to open and no gain on the wire, the host mixer
 * scaling every force itself.
 */
const struct t150_wheel t150_wheel_g29 = {
	.vid		= G29_VID,
	.pid		= G29_PID,
	.boot_pid	= G29_PID_COMPAT,
	.boot_switch	= 0,
	/*
	 * The compatibility mode's output report is unnumbered and seven
	 * bytes long, in all four of the firmware's descriptors for those
	 * modes (RESEARCH.md G15), so each command is one whole report.
	 */
	.boot_report_id	= 0,
	.boot_report_len = G29_SWITCH_LEN,
	.boot_report_count = G29_SWITCH_COUNT,
	.boot_report	= G29_SWITCH_PAYLOAD,
	.boot_ident	= g29_boot_ident,
	/*
	 * Unnumbered and sixteen bytes long, as the firmware's native
	 * descriptor declares it (RESEARCH.md G13), so the commands go out
	 * padded with zeros, as for the G923.
	 */
	.out_report_id	= 0,
	.out_report_len	= 16,
	.range_min	= G29_RANGE_MIN,
	.range_max	= G29_RANGE_MAX,
	.host_mixer	= 1,
	.scrub		= t150_classic_scrub,
	.autocenter	= t150_classic_autocenter,
	.input		= NULL,
	.gain		= NULL,
	.range		= t150_classic_range,
	.leds_count	= T150_CLASSIC_LEDS,
	.leds		= t150_classic_leds,
};
