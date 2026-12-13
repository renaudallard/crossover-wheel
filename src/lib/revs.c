/*
 * revs.c - reading an engine's revs, and lighting a wheel's LEDs by them.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "t150/revs.h"

#include "le.h"

/*
 * Assetto Corsa's blocks as its documentation declares them, packed to four
 * with a 16-bit wchar_t, only as far as the fields read here. Declared so the
 * offsets below are the compiler's rather than counted by hand: every member
 * is at most four bytes wide, so natural alignment is the packing the game
 * uses. The field order is the one Kunos documents, and the same in the MIT
 * licensed mdjarv/assettocorsasharedmemory. RESEARCH.md G16.
 */
struct ac_physics {
	int32_t		packet_id;
	float		gas;
	float		brake;
	float		fuel;
	int32_t		gear;
	int32_t		rpms;
};

struct ac_static {
	uint16_t	sm_version[15];
	uint16_t	ac_version[15];
	int32_t		number_of_sessions;
	int32_t		num_cars;
	uint16_t	car_model[33];
	uint16_t	track[33];
	uint16_t	player_name[33];
	uint16_t	player_surname[33];
	uint16_t	player_nick[33];
	int32_t		sector_count;
	float		max_torque;
	float		max_power;
	int32_t		max_rpm;
};

#define AC_OFF_PACKET	offsetof(struct ac_physics, packet_id)
#define AC_OFF_RPMS	offsetof(struct ac_physics, rpms)
#define AC_OFF_MAX_RPM	offsetof(struct ac_static, max_rpm)

_Static_assert(AC_OFF_RPMS == 20, "rpms is the sixth field");
_Static_assert(AC_OFF_MAX_RPM == 412, "maxRpm follows five names");
_Static_assert(T150_AC_PHYSICS_LEN == AC_OFF_RPMS + 4, "through rpms");
_Static_assert(T150_AC_STATIC_LEN == AC_OFF_MAX_RPM + 4, "through maxRpm");

/* A float the game wrote, as whole revs, or -1 for one that is not revs. */
static int
float_revs(const uint8_t *b, uint32_t *out)
{
	float f;

	memcpy(&f, b, sizeof(f));
	if (!isfinite(f) || f < 0.0f || f > (float)T150_REVS_MAX)
		return -1;
	*out = (uint32_t)(f + 0.5f);

	return 0;
}

int
t150_revs_from_escape(uint32_t command, const void *buf, size_t len,
    struct t150_revs *out)
{
	const uint8_t *b = buf;
	struct t150_revs r;

	if (command != T150_REVS_ESCAPE_CMD || b == NULL ||
	    len != T150_REVS_ESCAPE_LEN)
		return -1;
	/* Its own size, then a type of 1, the only one ever seen. */
	if (get_u32(b) != T150_REVS_ESCAPE_LEN || get_u32(b + 4) != 1)
		return -1;
	if (float_revs(b + 8, &r.rpm) != 0 ||
	    float_revs(b + 12, &r.first) != 0 ||
	    float_revs(b + 16, &r.redline) != 0)
		return -1;
	*out = r;

	return 0;
}

/*
 * Whether the static block opens with a UTF-16 version string such as "1.7":
 * two printable 16-bit units in a row. maxRpm sits behind five names, so its
 * offset holds only if the game wrote 16-bit characters, and read any other
 * way the second unit is zero. A block that fails this is not read at all.
 */
static int
static_layout_ok(const uint8_t *b)
{
	unsigned int u0 = b[0] | (unsigned int)b[1] << 8;
	unsigned int u1 = b[2] | (unsigned int)b[3] << 8;

	return u0 >= 0x20 && u0 < 0x7f && u1 >= 0x20 && u1 < 0x7f;
}

int
t150_revs_from_ac(const uint8_t *physics, size_t plen, const uint8_t *statics,
    size_t slen, struct t150_revs *out, int32_t *packet)
{
	int32_t rpm, max;

	if (physics == NULL || statics == NULL ||
	    plen < T150_AC_PHYSICS_LEN || slen < T150_AC_STATIC_LEN)
		return -1;
	if (!static_layout_ok(statics))
		return -1;

	rpm = get_i32(physics + AC_OFF_RPMS);
	max = get_i32(statics + AC_OFF_MAX_RPM);
	if (rpm < 0 || rpm > (int32_t)T150_REVS_MAX ||
	    max < 0 || max > (int32_t)T150_REVS_MAX)
		return -1;

	out->rpm = (uint32_t)rpm;
	out->first = 0;		/* the game names none */
	out->redline = (uint32_t)max;
	*packet = get_i32(physics + AC_OFF_PACKET);

	return 0;
}

/*
 * The first light at the first rpm, one more at each equal step after it, and
 * every light at the redline. Where the first light is depends on the style.
 * Both starting points a game does not give are choices made here, not
 * anything a game or Logitech publishes: half the redline keeps an idling
 * engine dark while leaving the climb to the redline something to watch, and
 * T150_REVS_SHIFT_START is near enough the top to read as shift lights.
 */
unsigned int
t150_revs_lit(const struct t150_revs *r, unsigned int n,
    enum t150_revs_style style)
{
	uint32_t first = r->first;

	if (n == 0 || r->redline == 0)
		return 0;
	if (style != T150_REVS_SHIFT)
		first = r->redline / 2;
	else if (first == 0 || first >= r->redline)
		first = (uint32_t)((uint64_t)r->redline *
		    T150_REVS_SHIFT_START / 100);
	if (r->rpm >= r->redline)
		return n;
	if (r->rpm < first)
		return 0;

	return 1 + (unsigned int)((uint64_t)(r->rpm - first) * (n - 1) /
	    (r->redline - first));
}
