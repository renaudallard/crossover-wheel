/*
 * revs_check - reading an engine's revs, and the lights they make.
 *
 * The proxy reads the revs inside a bottle and no machine here runs it, so
 * the reading is plain C that this checks on any machine: the Escape a
 * Logitech SDK title sends, Assetto Corsa's two blocks, and how many lights
 * the daemon makes of the result.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "t150/revs.h"

static int failures;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

static void
put_u32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v & 0xff);
	b[1] = (uint8_t)((v >> 8) & 0xff);
	b[2] = (uint8_t)((v >> 16) & 0xff);
	b[3] = (uint8_t)((v >> 24) & 0xff);
}

static void
put_float(uint8_t *b, float f)
{
	memcpy(b, &f, sizeof(f));
}

/* The Escape as mescon logged it from Assetto Corsa EVO. */
static void
escape(uint8_t b[T150_REVS_ESCAPE_LEN], float rpm, float first, float red)
{
	put_u32(b, T150_REVS_ESCAPE_LEN);
	put_u32(b + 4, 1);
	put_float(b + 8, rpm);
	put_float(b + 12, first);
	put_float(b + 16, red);
}

static void
test_escape(void)
{
	uint8_t b[T150_REVS_ESCAPE_LEN];
	struct t150_revs r;

	escape(b, 6123.4f, 7000.0f, 8000.0f);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) != 0)
		fail("the SDK's revs escape was not read");
	else if (r.rpm != 6123 || r.first != 7000 || r.redline != 8000)
		fail("the SDK's revs escape was misread");

	if (t150_revs_from_escape(5, b, sizeof(b), &r) == 0)
		fail("command 5, the SDK's range, was read as revs");
	if (t150_revs_from_escape(0, b, sizeof(b) - 1, &r) == 0)
		fail("a short escape was read as revs");
	if (t150_revs_from_escape(0, NULL, sizeof(b), &r) == 0)
		fail("an escape with no buffer was read");

	put_u32(b + 4, 2);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) == 0)
		fail("an escape of another type was read as revs");

	escape(b, 6000.0f, 7000.0f, 8000.0f);
	put_u32(b, 24);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) == 0)
		fail("an escape naming another size was read as revs");

	escape(b, -1.0f, 7000.0f, 8000.0f);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) == 0)
		fail("negative revs were read");
	escape(b, NAN, 7000.0f, 8000.0f);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) == 0)
		fail("a NaN was read as revs");
	escape(b, 6000.0f, 7000.0f, INFINITY);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) == 0)
		fail("an infinite redline was read");
	escape(b, 6000.0f, 7000.0f, (float)T150_REVS_MAX + 1.0f);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) == 0)
		fail("a redline above any engine's was read");

	/* A redline of zero is the game saying there is no engine. */
	escape(b, 0.0f, 0.0f, 0.0f);
	if (t150_revs_from_escape(0, b, sizeof(b), &r) != 0 ||
	    r.redline != 0)
		fail("a game's dark escape was not read");
}

static void
ac_blocks(uint8_t *phys, uint8_t *stat, int32_t packet, int32_t rpms,
    int32_t max)
{
	memset(phys, 0, T150_AC_PHYSICS_LEN);
	memset(stat, 0, T150_AC_STATIC_LEN);
	put_u32(phys, (uint32_t)packet);
	put_u32(phys + 20, (uint32_t)rpms);
	/* "1.7" in UTF-16, which is what opens the static block. */
	stat[0] = '1';
	stat[2] = '.';
	stat[4] = '7';
	put_u32(stat + 412, (uint32_t)max);
}

static void
test_ac(void)
{
	uint8_t phys[T150_AC_PHYSICS_LEN], stat[T150_AC_STATIC_LEN];
	struct t150_revs r;
	int32_t packet = 0;

	ac_blocks(phys, stat, 42, 5500, 7800);
	if (t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat), &r,
	    &packet) != 0)
		fail("Assetto Corsa's blocks were not read");
	else if (r.rpm != 5500 || r.redline != 7800 || r.first != 0 ||
	    packet != 42)
		fail("Assetto Corsa's blocks were misread");

	if (t150_revs_from_ac(phys, sizeof(phys) - 1, stat, sizeof(stat), &r,
	    &packet) == 0)
		fail("a short physics block was read");
	if (t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat) - 1, &r,
	    &packet) == 0)
		fail("a short static block was read");

	/* Read with any other character width the second unit is zero. */
	stat[2] = 0;
	if (t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat), &r,
	    &packet) == 0)
		fail("a static block that is not UTF-16 was read");

	ac_blocks(phys, stat, 1, -5, 7800);
	if (t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat), &r,
	    &packet) == 0)
		fail("negative revs were read from the physics block");
	ac_blocks(phys, stat, 1, 5000, 40000);
	if (t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat), &r,
	    &packet) == 0)
		fail("a redline above any engine's was read");

	/* The menus leave the engine at zero, which is dark. */
	ac_blocks(phys, stat, 1, 0, 0);
	if (t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat), &r,
	    &packet) != 0 || r.redline != 0)
		fail("an engine at zero was not read");
}

static void
lit(const char *what, uint32_t rpm, uint32_t first, uint32_t red,
    unsigned int n, enum t150_revs_style style, unsigned int want)
{
	struct t150_revs r = { rpm, first, red };
	unsigned int got = t150_revs_lit(&r, n, style);

	if (got != want) {
		fprintf(stderr, "FAIL %s: %u lit, wanted %u\n", what, got,
		    want);
		failures++;
	}
}

#define BAR	T150_REVS_BAR
#define SHIFT	T150_REVS_SHIFT

static void
test_lit(void)
{
	/* Shift lights: the first at the game's first, all five at the redline. */
	lit("below the first light", 6999, 7000, 8000, 5, SHIFT, 0);
	lit("at the first light", 7000, 7000, 8000, 5, SHIFT, 1);
	lit("a quarter of the way", 7250, 7000, 8000, 5, SHIFT, 2);
	lit("half way", 7500, 7000, 8000, 5, SHIFT, 3);
	lit("three quarters", 7750, 7000, 8000, 5, SHIFT, 4);
	lit("just short of the redline", 7999, 7000, 8000, 5, SHIFT, 4);
	lit("at the redline", 8000, 7000, 8000, 5, SHIFT, 5);
	lit("past the redline", 9000, 7000, 8000, 5, SHIFT, 5);

	/* Shift lights with no first light named: 85% of the redline. */
	lit("short of 85%", 6799, 0, 8000, 5, SHIFT, 0);
	lit("at 85%", 6800, 0, 8000, 5, SHIFT, 1);
	lit("a quarter past 85%", 7100, 0, 8000, 5, SHIFT, 2);
	lit("a first at the redline is no first", 6800, 8000, 8000, 5, SHIFT,
	    1);
	lit("a first past the redline is no first", 6800, 9000, 8000, 5,
	    SHIFT, 1);

	/* A bar: half the redline, whatever the game says. */
	lit("an idle in a bar", 900, 0, 8000, 5, BAR, 0);
	lit("half the redline", 4000, 0, 8000, 5, BAR, 1);
	lit("a bar ignores the game's first light", 4000, 7000, 8000, 5, BAR,
	    1);
	lit("three quarters of a bar", 7000, 7000, 8000, 5, BAR, 4);
	lit("a bar at the redline", 8000, 7000, 8000, 5, BAR, 5);

	lit("no engine", 5000, 0, 0, 5, BAR, 0);
	lit("no engine, shift", 5000, 0, 0, 5, SHIFT, 0);
	lit("no lights", 5000, 0, 8000, 0, BAR, 0);
	lit("one light comes on at the first", 7000, 7000, 8000, 1, SHIFT,
	    1);
	lit("one light below the first", 6000, 7000, 8000, 1, SHIFT, 0);

	/* Anything the wire can carry, with no overflow and no division by 0. */
	lit("the widest values", UINT32_MAX - 1, 0, UINT32_MAX, 5, BAR, 4);
	lit("the widest values, shift", UINT32_MAX - 1, 0, UINT32_MAX, 5,
	    SHIFT, 4);
}

/* Every value through every rule, for a crash or a count above n. */
static void
test_lit_never_exceeds(void)
{
	static const uint32_t v[] = {
		0, 1, 2, 999, 1000, 4000, 7999, 8000, 8001, T150_REVS_MAX,
		UINT32_MAX / 2, UINT32_MAX - 1, UINT32_MAX
	};
	size_t a, b, c;
	unsigned int n;

	for (a = 0; a < sizeof(v) / sizeof(v[0]); a++)
	for (b = 0; b < sizeof(v) / sizeof(v[0]); b++)
	for (c = 0; c < sizeof(v) / sizeof(v[0]); c++)
	for (n = 0; n <= 8; n++) {
		struct t150_revs r = { v[a], v[b], v[c] };

		if (t150_revs_lit(&r, n, BAR) > n ||
		    t150_revs_lit(&r, n, SHIFT) > n) {
			fail("more lights than the wheel has");
			return;
		}
	}
}

int
main(void)
{
	test_escape();
	test_ac();
	test_lit();
	test_lit_never_exceeds();

	if (failures != 0) {
		fprintf(stderr, "revs_check: %d failure(s)\n", failures);
		return 1;
	}

	printf("revs_check: ok\n");
	return 0;
}
