/*
 * revs.h - an engine's revs, for a wheel's rev lights.
 *
 * DirectInput has no call for a wheel's lights, so a game that drives them
 * says its revs some other way, and the proxy reads them from where it can:
 * an Escape on the wheel's device, which is how a Logitech SDK title tells
 * Logitech's own driver, or the shared memory the Assetto Corsa family
 * publishes. What a number of lit LEDs is made of them is the daemon's
 * question, so the proxy passes the revs on as they are. RESEARCH.md G16.
 *
 * Plain C with no Windows type in it, so the daemon, the proxy and a test on
 * any machine share one copy of every rule.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_REVS_H
#define T150_REVS_H

#include <stddef.h>
#include <stdint.h>

/*
 * All three in whole revolutions a minute. A redline of 0 is no engine, which
 * is dark. A first of 0, or one that is not below the redline, is a game that
 * named no first light, and the daemon then starts the lights itself.
 */
struct t150_revs {
	uint32_t	rpm;
	uint32_t	first;		/* where the first light comes on */
	uint32_t	redline;	/* every light on from here */
};

/* No engine turns faster, so a value above it is not revs. */
#define T150_REVS_MAX		30000u

/*
 * The Escape a Logitech SDK title sends: command 0, twenty bytes, its own
 * size, a type of 1, then the revs, the first light and the redline as
 * floats. Measured in Assetto Corsa EVO by the mescon driver. Returns 0 and
 * fills out for one of those, -1 for anything else.
 */
#define T150_REVS_ESCAPE_CMD	0u
#define T150_REVS_ESCAPE_LEN	20u

int	t150_revs_from_escape(uint32_t command, const void *buf, size_t len,
	    struct t150_revs *out);

/*
 * Assetto Corsa's and Competizione's two blocks, Local\acpmf_physics and
 * Local\acpmf_static: the revs from the first and the redline from the
 * second. *packet is the physics block's counter, which moves every physics
 * step, so a caller can tell a game that has stopped publishing from one
 * holding its revs. Returns 0 and fills both, -1 when either block is too
 * short or does not look like the layout these offsets belong to.
 */
#define T150_AC_PHYSICS_NAME	"Local\\acpmf_physics"
#define T150_AC_STATIC_NAME	"Local\\acpmf_static"
#define T150_AC_PHYSICS_LEN	24u	/* through rpms */
#define T150_AC_STATIC_LEN	416u	/* through maxRpm */

int	t150_revs_from_ac(const uint8_t *physics, size_t plen,
	    const uint8_t *statics, size_t slen, struct t150_revs *out,
	    int32_t *packet);

/*
 * How the strip fills. A bar runs from half the redline to the redline,
 * whatever the game says. Shift lights start at the game's own first light,
 * or at T150_REVS_SHIFT_START of the redline for a game that names none, so
 * the strip stays dark until a shift is near.
 */
enum t150_revs_style {
	T150_REVS_BAR = 0,
	T150_REVS_SHIFT
};

#define T150_REVS_SHIFT_START	85u	/* percent of the redline */

/* How many of n lights the revs light, filling from the first. */
unsigned int t150_revs_lit(const struct t150_revs *r, unsigned int n,
	    enum t150_revs_style style);

#endif /* T150_REVS_H */
