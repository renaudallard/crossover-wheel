/*
 * wirequeue_check - the rules the writer's queue has to keep.
 *
 * The queue exists because the daemon builds packets faster than the wheel
 * takes them, and the whole question is what to throw away. Getting that
 * wrong is not visible in a log: 0.1.23's plain queue looked healthy and was
 * quietly delivering forces a fifth of a second stale. So the rules are
 * written down here and checked, on any machine, with no wheel and no Mac.
 *
 * The packet bytes below are real ones, taken from Thrustmaster's own
 * capture tmp/oldffb/directX_constforce.pcapng.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdio.h>
#include <string.h>

#include "t150/encode.h"
#include "t150/t150.h"

#include "wirequeue.h"

static int failures;

static void
check_int(const char *what, long got, long want)
{
	if (got == want)
		return;

	fprintf(stderr, "FAIL %s: want %ld, got %ld\n", what, want, got);
	failures++;
}

/* The next packet out, as a hex string, or "" when there is none. */
static const char *
next(struct t150_wirequeue *q)
{
	static char out[3 * T150_PKT_MAX + 1];
	struct t150_wire w;
	size_t i;

	out[0] = '\0';
	if (!t150_wq_pop(q, &w))
		return out;

	for (i = 0; i < w.len; i++)
		snprintf(out + i * 3, 4, "%02x ", w.buf[i]);
	if (w.len > 0)
		out[w.len * 3 - 1] = '\0';

	return out;
}

static void
check_next(const char *what, struct t150_wirequeue *q, const char *want)
{
	const char *got = next(q);

	if (strcmp(got, want) == 0)
		return;

	fprintf(stderr, "FAIL %s\n  want: %s\n  got:  %s\n", what, want, got);
	failures++;
}

#define PUSH(q, ...) do {						\
	const uint8_t p__[] = { __VA_ARGS__ };				\
	(void)t150_wq_push((q), p__, sizeof(p__));			\
} while (0)

/* ff_update for slot 0's constant, which is the packet a game modulates. */
#define UPDATE(q, level)	PUSH((q), 0x03, 0x0e, 0x00, (level))
#define CONTROL_PLAY(q)		PUSH((q), 0x41, 0x00, 0x41, 0x01)
#define CONTROL_STOP(q)		PUSH((q), 0x41, 0x00, 0x00, 0x01)

/*
 * The rule the whole file exists for. A game sending faster than the wheel
 * accepts must not build a backlog: the wheel holds one level per effect, so
 * a level still waiting when the next arrives was never going to be felt.
 */
static void
test_a_superseded_level_is_replaced_not_queued(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	UPDATE(&q, 0x10);
	UPDATE(&q, 0x20);
	UPDATE(&q, 0x30);

	check_int("three levels for one effect wait as one packet",
	    (long)t150_wq_depth(&q), 1);
	check_next("and the packet carries the newest level", &q,
	    "03 0e 00 30");
	check_next("with nothing behind it", &q, "");
	check_int("the two it replaced are counted as merged",
	    (long)q.merged, 2);
	check_int("and none of them counts as dropped", (long)q.dropped, 0);
}

/* Different parameters are different packets and all of them must go. */
static void
test_different_parameters_do_not_merge(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	UPDATE(&q, 0x10);			/* slot 0 */
	PUSH(&q, 0x03, 0x0f, 0x00, 0x20);	/* another parameter id */
	PUSH(&q, 0x01, 0x00, 0x00);		/* a commit */

	check_int("three parameters wait as three packets",
	    (long)t150_wq_depth(&q), 3);
	check_next("first in, first out", &q, "03 0e 00 10");
	check_next("then the second", &q, "03 0f 00 20");
	check_next("then the third", &q, "01 00 00");
}

/*
 * The merge that would be a bug. A stop and a play address the same slot and
 * differ only in the mode byte, and losing either one leaves the wheel doing
 * the opposite of what the game asked for. The key covers byte 2 for exactly
 * this.
 */
static void
test_a_stop_cannot_swallow_a_play(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	CONTROL_PLAY(&q);
	CONTROL_STOP(&q);

	check_int("a play and a stop are two packets",
	    (long)t150_wq_depth(&q), 2);
	check_next("the play goes first", &q, "41 00 41 01");
	check_next("and the stop follows it", &q, "41 00 00 01");
}

/*
 * The same rule, one packet further on, which is where it used to break. A
 * repeat merged into the oldest copy of itself, so a stop that arrived after
 * a play took the earlier stop's place in front of it and the wheel was left
 * playing an effect the game had stopped. Nothing swallowed anything: a play
 * and a stop stayed two packets throughout, and the order alone was wrong.
 */
static void
test_a_repeated_stop_does_not_overtake_a_play(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	CONTROL_STOP(&q);
	CONTROL_PLAY(&q);
	CONTROL_STOP(&q);

	check_int("a repeat behind a play is its own packet",
	    (long)t150_wq_depth(&q), 3);
	check_int("so nothing was merged", (long)q.merged, 0);
	check_next("the first stop goes first", &q, "41 00 00 01");
	check_next("then the play", &q, "41 00 41 01");
	check_next("and the game's last word is the wheel's", &q,
	    "41 00 00 01");
}

/*
 * The settings share the shape and the hazard. A safe state ends with the
 * autocenter force at zero and the enable at zero, and an enable that
 * merged into an earlier enable would arrive before the disable that
 * followed it, leaving the wheel gripped.
 */
static void
test_a_repeated_setting_does_not_overtake_its_opposite(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	PUSH(&q, 0x40, 0x04, 0x01, 0x00);	/* autocenter on */
	PUSH(&q, 0x40, 0x04, 0x00, 0x00);	/* and off again */
	PUSH(&q, 0x40, 0x04, 0x01, 0x00);	/* on once more */

	check_int("three states of one setting wait as three packets",
	    (long)t150_wq_depth(&q), 3);
	check_next("in the order they were asked for", &q, "40 04 01 00");
	check_next("second", &q, "40 04 00 00");
	check_next("and the newest last", &q, "40 04 01 00");
}

/*
 * Merging must not reorder. An update that arrives while its own commit is
 * still waiting has to stay in front of that commit, or the wheel is given a
 * level for an effect it has not been told about yet.
 */
static void
test_a_merge_keeps_its_place_in_the_queue(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	UPDATE(&q, 0x10);
	PUSH(&q, 0x01, 0x00, 0x00);		/* the commit that follows it */
	UPDATE(&q, 0x99);			/* a newer level, same packet */

	check_next("the newest level still comes before the commit", &q,
	    "03 0e 00 99");
	check_next("and the commit is still behind it", &q, "01 00 00");
}

/* The three packets of an upload for slot 0, as the encoders build them. */
#define FIRST(q)	PUSH((q), 0x02, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, \
			    0x00, 0x00)
#define COMMIT(q, ms)	PUSH((q), 0x01, 0x00, 0x00, 0x40, (ms), 0x00, 0x00, \
			    0x00, 0x00, 0x0e, 0x00, 0x1c, 0x00, 0x00, 0x00)

/*
 * A stop is a barrier for the parameters behind it. A level uploaded after a
 * stop used to merge into the level before it, ahead of the stop, so the
 * wheel rendered the new level for as long as the queue took to reach the
 * stop: a constant re-uploaded the other way after a stop was a kick in that
 * direction first. same_target could not see it, because a stop and a level
 * for one slot carry different keys.
 */
static void
test_a_level_after_a_stop_stays_behind_it(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	UPDATE(&q, 0x40);
	CONTROL_STOP(&q);
	UPDATE(&q, 0xc0);			/* full scale the other way */

	check_int("a level after a stop is its own packet",
	    (long)t150_wq_depth(&q), 3);
	check_next("the level before the stop goes first", &q, "03 0e 00 40");
	check_next("then the stop", &q, "41 00 00 01");
	check_next("and the new level only once the wheel has stopped", &q,
	    "03 0e 00 c0");
}

/* And the barrier is a stop, not a play: a modulated constant still coalesces. */
static void
test_a_play_is_not_a_barrier(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	UPDATE(&q, 0x10);
	CONTROL_PLAY(&q);
	UPDATE(&q, 0x20);
	CONTROL_PLAY(&q);
	UPDATE(&q, 0x30);
	CONTROL_PLAY(&q);

	check_int("three levels and their plays wait as two packets",
	    (long)t150_wq_depth(&q), 2);
	check_next("the newest level", &q, "03 0e 00 30");
	check_next("and one play behind it", &q, "41 00 41 01");
}

/*
 * A play stays behind the level it is for. The writer has taken the first
 * level and not its play, so the next level waits behind that play, and a
 * second play that merged into the first left the wheel with a level and
 * nothing after it.
 */
static void
test_a_play_does_not_overtake_its_level(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	CONTROL_PLAY(&q);
	UPDATE(&q, 0x20);
	CONTROL_PLAY(&q);

	check_int("the level waits between two plays", (long)t150_wq_depth(&q),
	    3);
	UPDATE(&q, 0x30);
	CONTROL_PLAY(&q);
	check_int("and the next level adds nothing", (long)t150_wq_depth(&q),
	    3);
	check_next("the play that was waiting", &q, "41 00 41 01");
	check_next("the newest level", &q, "03 0e 00 30");
	check_next("and a play behind it", &q, "41 00 41 01");

	/* Slot 9's ids need their high byte, and slot 0's play is not its. */
	PUSH(&q, 0x41, 0x09, 0x41, 0x01);
	CONTROL_PLAY(&q);
	PUSH(&q, 0x03, 0x0a, 0x01, 0x20);
	PUSH(&q, 0x41, 0x09, 0x41, 0x01);
	CONTROL_PLAY(&q);
	check_int("only the slot's own parameters hold a play back",
	    (long)t150_wq_depth(&q), 4);
	check_next("slot 9's first play", &q, "41 09 41 01");
	check_next("slot 0's play, merged", &q, "41 00 41 01");
	check_next("slot 9's level", &q, "03 0a 01 20");
	check_next("and its play", &q, "41 09 41 01");
}

/* Levels behind a stop still coalesce among themselves. */
static void
test_levels_behind_a_stop_still_coalesce(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	CONTROL_STOP(&q);
	UPDATE(&q, 0x10);
	UPDATE(&q, 0x20);
	UPDATE(&q, 0x30);

	check_int("a stop and three levels wait as two packets",
	    (long)t150_wq_depth(&q), 2);
	check_next("the stop first", &q, "41 00 00 01");
	check_next("then the newest level", &q, "03 0e 00 30");
}

/*
 * A commit never overtakes the first and update it belongs behind. A game
 * redefining an effect while the writer still holds the previous commit sends
 * all three again, and the new commit merged into the old commit's place,
 * ahead of the two packets that define it. The wheel got the new commit, the
 * play behind it, and then a bare ff_first, which is a sequence no wheel has
 * been seen receiving.
 */
static void
test_a_commit_does_not_overtake_its_own_first_and_update(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	COMMIT(&q, 0xe8);			/* one second */
	CONTROL_PLAY(&q);
	FIRST(&q);				/* the redefinition */
	UPDATE(&q, 0x20);
	COMMIT(&q, 0xb8);			/* three seconds */
	CONTROL_PLAY(&q);

	check_int("the redefinition stays a whole set behind the play",
	    (long)t150_wq_depth(&q), 6);
	check_next("the old commit", &q,
	    "01 00 00 40 e8 00 00 00 00 0e 00 1c 00 00 00");
	check_next("the play that followed it", &q, "41 00 41 01");
	check_next("then the new first", &q,
	    "02 1c 00 00 00 00 00 00 00");
	check_next("its update", &q, "03 0e 00 20");
	check_next("its commit after both, where it belongs", &q,
	    "01 00 00 40 b8 00 00 00 00 0e 00 1c 00 00 00");
	check_next("and the play that starts it last", &q, "41 00 41 01");
}

/*
 * When the old commit is the newest thing waiting, the new set still replaces
 * it in place: the barrier is only for a commit that would pass a first or an
 * update, not for one that merges into the position ahead of them.
 */
static void
test_a_whole_set_uploaded_twice_replaces_itself_in_place(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	FIRST(&q);
	UPDATE(&q, 0x10);
	COMMIT(&q, 0xe8);
	CONTROL_PLAY(&q);
	FIRST(&q);
	UPDATE(&q, 0x20);
	COMMIT(&q, 0xb8);

	check_int("two sets and a play wait as one set and a play",
	    (long)t150_wq_depth(&q), 4);
	check_next("first", &q, "02 1c 00 00 00 00 00 00 00");
	check_next("the newest update", &q, "03 0e 00 20");
	check_next("the newest commit", &q,
	    "01 00 00 40 b8 00 00 00 00 0e 00 1c 00 00 00");
	check_next("and the play", &q, "41 00 41 01");
}

/*
 * A slot loaded as a constant, a spring and a constant again before the
 * writer reaches any of it. The blocks of the three are the same ones, so the
 * last constant's have to stay behind the spring's.
 */
static void
test_another_class_in_the_slot_is_not_passed(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	FIRST(&q);
	UPDATE(&q, 0x10);
	COMMIT(&q, 0xe8);
	PUSH(&q, 0x05, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46,
	    0x54);
	PUSH(&q, 0x05, 0x0e, 0x00, 0x32, 0x32, 0x00, 0x00, 0x00, 0x00, 0x54,
	    0x54);
	PUSH(&q, 0x01, 0x00, 0x40, 0x40, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x0e,
	    0x00, 0x1c, 0x00, 0x00, 0x00);
	FIRST(&q);
	UPDATE(&q, 0x20);
	COMMIT(&q, 0xe8);

	check_int("three sets wait as three", (long)t150_wq_depth(&q), 9);
	check_next("the constant's first", &q, "02 1c 00 00 00 00 00 00 00");
	check_next("its update as it was", &q, "03 0e 00 10");
	(void)next(&q);
	check_next("the spring's first", &q,
	    "05 1c 00 00 00 00 00 00 00 46 54");
	check_next("its update", &q, "05 0e 00 32 32 00 00 00 00 54 54");
	(void)next(&q);
	check_next("the new constant's first", &q,
	    "02 1c 00 00 00 00 00 00 00");
	check_next("and its update", &q, "03 0e 00 20");
}

/*
 * Two effects modulating at once, which is what a game actually does: the
 * depth is set by how many effects there are, not by how fast they change.
 */
static void
test_depth_is_bounded_by_the_effects_not_by_the_rate(void)
{
	struct t150_wirequeue q;
	int i;

	t150_wq_init(&q);
	for (i = 0; i < 500; i++) {
		UPDATE(&q, (uint8_t)i);
		CONTROL_PLAY(&q);
		PUSH(&q, 0x05, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		    0x00, 0x46, 0x54);
	}

	check_int("a thousand updates over three parameters wait as three",
	    (long)t150_wq_depth(&q), 3);
	check_int("and nothing was dropped", (long)q.dropped, 0);
}

/*
 * The backstop. Only distinct parameters can fill the queue now, so reaching
 * the limit means the wheel has stopped taking writes rather than merely
 * lagging behind. What is already in stays in: every one of those packets has
 * been reported written, and the caller has stopped keeping a copy.
 */
static void
test_a_full_queue_keeps_what_it_accepted(void)
{
	struct t150_wirequeue q;
	unsigned int i;

	t150_wq_init(&q);
	for (i = 0; i < T150_WQ_MAX + 2; i++) {
		uint8_t p[4] = { 0x03, (uint8_t)(i & 0xff),
		    (uint8_t)(i >> 8), 0x00 };

		(void)t150_wq_push(&q, p, sizeof(p));
	}

	check_int("the queue holds its limit and no more",
	    (long)t150_wq_depth(&q), (long)T150_WQ_MAX);
	check_int("the overflow is counted", (long)q.dropped, 2);
	check_next("and nothing already accepted was thrown away for it", &q,
	    "03 00 00 00");
}

/*
 * What the caller is told matters more than what is kept. A packet the queue
 * refuses must be refused out loud: the session records a packet as being on
 * the wheel the moment the write reports success, and stops resending it, so
 * a silent discard loses a force with every layer reporting success.
 */
static void
test_a_full_queue_refuses_rather_than_lying(void)
{
	struct t150_wirequeue q;
	uint8_t p[4] = { 0x03, 0x00, 0x00, 0x00 };
	unsigned int i;

	t150_wq_init(&q);
	for (i = 0; i < T150_WQ_MAX; i++) {
		p[1] = (uint8_t)(i & 0xff);
		p[2] = (uint8_t)(i >> 8);
		check_int("every packet up to the limit is taken",
		    t150_wq_push(&q, p, sizeof(p)), 0);
	}

	p[1] = 0xff;
	p[2] = 0xff;
	check_int("and the one that does not fit is refused",
	    t150_wq_push(&q, p, sizeof(p)), -1);
}

/* A wheel that has gone leaves nothing behind for one that comes back. */
static void
test_clearing_empties_the_queue(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	UPDATE(&q, 0x10);
	CONTROL_PLAY(&q);
	t150_wq_clear(&q);

	check_int("a cleared queue is empty", (long)t150_wq_depth(&q), 0);
	check_next("and hands out nothing", &q, "");

	/* And it still works afterwards, which a botched wrap would break. */
	UPDATE(&q, 0x20);
	check_next("a cleared queue still takes packets", &q, "03 0e 00 20");
}

/* Nothing the daemon cannot represent gets in. */
static void
test_refusals(void)
{
	struct t150_wirequeue q;
	uint8_t big[T150_PKT_MAX + 1];

	t150_wq_init(&q);
	memset(big, 0x03, sizeof(big));

	check_int("an oversized packet is refused",
	    t150_wq_push(&q, big, sizeof(big)), -1);
	check_int("an empty packet is refused", t150_wq_push(&q, big, 0), -1);
	check_int("and neither reaches the queue", (long)t150_wq_depth(&q), 0);
}

/*
 * A packet whose length differs is a different packet even when its first
 * bytes agree, which is what tells a condition's ff_first from its ff_update:
 * both open with 0x05.
 */
static void
test_length_is_part_of_the_key(void)
{
	struct t150_wirequeue q;

	t150_wq_init(&q);
	PUSH(&q, 0x05, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	    0x46, 0x54);
	PUSH(&q, 0x05, 0x1c, 0x00, 0x00);

	check_int("same opening bytes, different length, two packets",
	    (long)t150_wq_depth(&q), 2);
}

/*
 * The property the whole design rests on: two packets that address different
 * things on the wheel must never look alike to the queue. Checked against the
 * real encoders rather than against hand written bytes, over every slot the
 * wheel has, because a key that collided across slots would silently drop one
 * slot's force in favour of another's and nothing in a log would say so.
 *
 * Within one slot the opposite is wanted and is not checked here: a slot
 * holds one effect at a time, so a slot changing from a constant to a sine
 * has its old packets superseded, which is a merge and is correct.
 */
static void
test_no_two_slots_look_alike(void)
{
	struct t150_wirequeue q;
	unsigned int slot;
	unsigned int pushed = 0;

	t150_wq_init(&q);

	for (slot = 0; slot < T150_SLOT_MAX; slot++) {
		struct t150_effect ef;
		uint8_t b[T150_PKT_MAX];
		size_t r;

		memset(&ef, 0, sizeof(ef));
		ef.kind = T150_EFFECT_CONSTANT;
		ef.slot = (uint8_t)slot;

		if ((r = t150_enc_ff_first(b, sizeof(b), &ef)) > 0) {
			(void)t150_wq_push(&q, b, r);
			pushed++;
		}
		if ((r = t150_enc_ff_update(b, sizeof(b), &ef)) > 0) {
			(void)t150_wq_push(&q, b, r);
			pushed++;
		}
		if ((r = t150_enc_ff_commit(b, sizeof(b), &ef)) > 0) {
			(void)t150_wq_push(&q, b, r);
			pushed++;
		}
		if ((r = t150_enc_control(b, sizeof(b), (uint8_t)slot, 1,
		    1)) > 0) {
			(void)t150_wq_push(&q, b, r);
			pushed++;
		}
		if ((r = t150_enc_control(b, sizeof(b), (uint8_t)slot, 0,
		    1)) > 0) {
			(void)t150_wq_push(&q, b, r);
			pushed++;
		}
	}

	check_int("every slot's packets stay distinct from every other's",
	    (long)t150_wq_depth(&q), (long)pushed);
	check_int("so nothing merged", (long)q.merged, 0);
	check_int("and nothing was dropped", (long)q.dropped, 0);
}

/* ------------------------------------------------------------------ */
/*
 * The classic Logitech commands of a wheel with a host mixer, which merge by
 * their own rule. RESEARCH.md G3 has the layout: the high nibble says which
 * slots, the low nibble 0x01 load, 0x03 stop, 0x0c update.
 */

static void
classic(struct t150_wirequeue *q)
{
	t150_wq_init(q);
	t150_wq_classic(q, 1);
}

static void
test_classic_updates_of_one_slot_merge(void)
{
	struct t150_wirequeue q;

	classic(&q);
	PUSH(&q, 0x1c, 0x00, 0x90, 0, 0, 0, 0);
	PUSH(&q, 0x1c, 0x00, 0xa0, 0, 0, 0, 0);
	PUSH(&q, 0x1c, 0x00, 0xb0, 0, 0, 0, 0);
	check_int("three updates of the constant wait as one",
	    (long)t150_wq_depth(&q), 1);
	check_next("carrying the newest force", &q,
	    "1c 00 b0 00 00 00 00");
}

/*
 * The sequence the T150's rule got wrong for these commands, which is why
 * the writer could not take such a wheel: a condition slot loaded, stopped
 * and loaded with another kind has to give the wheel the stop before the
 * new kind. The stop takes the place of the spring, which was never going
 * to be felt, and the damper waits behind it.
 */
static void
test_classic_reload_does_not_overtake_its_stop(void)
{
	struct t150_wirequeue q;

	classic(&q);
	PUSH(&q, 0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	check_next("the stop, in the spring's place", &q,
	    "23 00 00 00 00 00 00");
	check_next("then the damper", &q, "21 0c 08 00 08 00 ff");
	check_next("and nothing else", &q, "");

	/* The same with a load of the same kind: nothing says it is safe. */
	classic(&q);
	PUSH(&q, 0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0b, 0x40, 0x40, 0x77, 0x00, 0x80);
	check_next("the stop", &q, "23 00 00 00 00 00 00");
	check_next("then the new spring", &q, "21 0b 40 40 77 00 80");
	check_next("and nothing else", &q, "");
}

/*
 * A load behind a stop with nothing older for the slot is appended: what
 * the slot held before that stop is not in the queue, and may be another
 * kind.
 */
static void
test_classic_load_behind_a_lone_stop_waits(void)
{
	struct t150_wirequeue q;

	classic(&q);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	check_next("the stop", &q, "23 00 00 00 00 00 00");
	check_next("then the load", &q, "21 0c 08 00 08 00 ff");
	check_next("and nothing else", &q, "");

	/*
	 * An update behind two stops is never merged either: only a load
	 * takes the newer stop's place. A stop, a load and a stop leave two
	 * stops waiting, the second in the load's place.
	 */
	classic(&q);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x2c, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	check_next("the stop", &q, "23 00 00 00 00 00 00");
	check_next("the second stop", &q, "23 00 00 00 00 00 00");
	check_next("then the update", &q, "2c 0c 08 00 08 00 ff");
	check_next("and nothing else", &q, "");

	/* Nor a load behind a stop whose older command is not a stop. */
	classic(&q);
	PUSH(&q, 0x31, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	check_int("a load behind a load of two slots and a stop waits",
	    (long)t150_wq_depth(&q), 3);

	/* Nor across a command of another length. */
	classic(&q);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	PUSH(&q, 0x23, 0x00, 0x00);
	check_int("a stop of another length does not take a load's place",
	    (long)t150_wq_depth(&q), 3);

	/* Behind two stops, a load takes the newer one's place. */
	classic(&q);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x21, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	check_next("the first stop", &q, "23 00 00 00 00 00 00");
	check_next("then the damper", &q, "21 0c 08 00 08 00 ff");
	check_next("and nothing else", &q, "");
}

/* Stops: a repeated one is dropped, and one after a force takes its place. */
static void
test_classic_stops_merge(void)
{
	struct t150_wirequeue q;

	classic(&q);
	PUSH(&q, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0xf8, 0x81, 0x84, 0x03, 0x00, 0x00, 0x00);
	PUSH(&q, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	check_int("a second stop of the constant was dropped",
	    (long)t150_wq_depth(&q), 2);

	classic(&q);
	PUSH(&q, 0x1c, 0x00, 0xa0, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x2c, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	PUSH(&q, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	check_next("the stop took the update's place", &q,
	    "13 00 00 00 00 00 00");
	check_next("ahead of the other slot", &q, "2c 0c 08 00 08 00 ff");
	check_next("and nothing else", &q, "");

	/* A stop of one slot behind a stop of every slot is already made. */
	classic(&q);
	PUSH(&q, 0xf3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	check_int("a stop behind a stop of every slot was dropped",
	    (long)t150_wq_depth(&q), 1);

	/*
	 * A load never takes the place of a stop of several slots, which
	 * would lose the others' stop, even with a stop waiting before it.
	 */
	classic(&q);
	PUSH(&q, 0xf3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x33, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	PUSH(&q, 0x11, 0x00, 0xb0, 0x00, 0x00, 0x00, 0x00);
	check_next("the stop of everything", &q, "f3 00 00 00 00 00 00");
	check_next("the stop of slots 0 and 1", &q, "33 00 00 00 00 00 00");
	check_next("then the load", &q, "11 00 b0 00 00 00 00");
	check_next("and nothing else", &q, "");
}

/*
 * The constant slot hovering at no force while the writer is stalled: the
 * mixer stops it and loads it again on every crossing, and the queue holds
 * no more than a stop and the newest force however long that goes on.
 */
static void
test_classic_constant_near_no_force_is_bounded(void)
{
	struct t150_wirequeue q;
	int i;

	classic(&q);
	PUSH(&q, 0x11, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00);
	for (i = 0; i < 1000; i++) {
		PUSH(&q, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
		PUSH(&q, 0x11, 0x00, (uint8_t)(i & 1 ? 0x70 : 0x90), 0x00,
		    0x00, 0x00, 0x00);
	}
	check_int("a thousand crossings wait as a stop and one force",
	    (long)t150_wq_depth(&q), 2);
	check_int("and none was refused", (long)q.dropped, 0);
	check_next("the stop", &q, "13 00 00 00 00 00 00");
	check_next("then the newest force", &q, "11 00 70 00 00 00 00");

	/* Ending on a stop, the stop is what waits. */
	classic(&q);
	PUSH(&q, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	for (i = 0; i < 1000; i++) {
		PUSH(&q, 0x11, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00);
		PUSH(&q, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	}
	check_int("from a stop, the crossings wait as two stops",
	    (long)t150_wq_depth(&q), 2);
	check_next("a stop", &q, "13 00 00 00 00 00 00");
	check_next("and another", &q, "13 00 00 00 00 00 00");
}

static void
test_classic_merge_stops_at_the_slots_own_commands(void)
{
	struct t150_wirequeue q;

	/* A load of the same kind takes the place of the load before it. */
	classic(&q);
	PUSH(&q, 0x21, 0x0c, 0x08, 0, 0x08, 0, 0xff);
	PUSH(&q, 0x21, 0x0c, 0x04, 0, 0x04, 0, 0xff);
	check_next("two loads of one slot wait as the newest", &q,
	    "21 0c 04 00 04 00 ff");
	check_next("and nothing else", &q, "");

	/*
	 * A load after an update replaces it whole: the slot may have been
	 * scrubbed since the update was queued.
	 */
	classic(&q);
	PUSH(&q, 0x2c, 0x0c, 0x08, 0, 0x08, 0, 0xff);
	PUSH(&q, 0x21, 0x0c, 0x04, 0, 0x04, 0, 0xff);
	check_next("a load behind an update is the load", &q,
	    "21 0c 04 00 04 00 ff");
	check_next("and nothing else", &q, "");

	/* An update after a load becomes the load, with the newer values. */
	classic(&q);
	PUSH(&q, 0x21, 0x0c, 0x08, 0, 0x08, 0, 0xff);
	PUSH(&q, 0x2c, 0x0c, 0x04, 0, 0x04, 0, 0xff);
	check_next("an update behind a load is the load", &q,
	    "21 0c 04 00 04 00 ff");
	check_next("and nothing else", &q, "");

	/* Nor across a stop of every slot. */
	classic(&q);
	PUSH(&q, 0x1c, 0x00, 0xa0, 0, 0, 0, 0);
	PUSH(&q, 0xf3, 0x00, 0x00, 0, 0, 0, 0);
	PUSH(&q, 0x1c, 0x00, 0xb0, 0, 0, 0, 0);
	check_next("the first update", &q, "1c 00 a0 00 00 00 00");
	check_next("the stop of everything", &q, "f3 00 00 00 00 00 00");
	check_next("and the update after it", &q, "1c 00 b0 00 00 00 00");

	/* Nor into an update of another kind. */
	classic(&q);
	PUSH(&q, 0x2c, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff);
	PUSH(&q, 0x2c, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff);
	check_int("a spring update and a damper update both wait",
	    (long)t150_wq_depth(&q), 2);
}

static void
test_classic_other_slots_do_not_block_a_merge(void)
{
	struct t150_wirequeue q;

	classic(&q);
	PUSH(&q, 0x1c, 0x00, 0xa0, 0, 0, 0, 0);
	PUSH(&q, 0x2c, 0x0c, 0x08, 0, 0x08, 0, 0xff);
	PUSH(&q, 0x83, 0x00, 0x00, 0, 0, 0, 0);
	PUSH(&q, 0xf8, 0x81, 0x84, 0x03, 0, 0, 0);
	PUSH(&q, 0x1c, 0x00, 0xb0, 0, 0, 0, 0);
	check_int("the constant's second update took its first's place",
	    (long)t150_wq_depth(&q), 4);
	check_next("in the first update's place, with the newest force", &q,
	    "1c 00 b0 00 00 00 00");
}

static void
test_classic_settings_never_merge(void)
{
	struct t150_wirequeue q;

	classic(&q);
	PUSH(&q, 0xf8, 0x81, 0x84, 0x03, 0, 0, 0);
	PUSH(&q, 0xf8, 0x81, 0x28, 0x00, 0, 0, 0);
	check_int("two ranges both wait", (long)t150_wq_depth(&q), 2);

	/*
	 * Nor by the T150's rule, for which the first byte says what a packet
	 * is: the spring off, set, on and off again ends with it off.
	 */
	classic(&q);
	PUSH(&q, 0xf5, 0, 0, 0, 0, 0, 0);
	PUSH(&q, 0xfe, 0x0d, 0x07, 0x07, 0x80, 0, 0);
	PUSH(&q, 0xf4, 0, 0, 0, 0, 0, 0);
	PUSH(&q, 0xf5, 0, 0, 0, 0, 0, 0);
	check_int("four settings of the spring all wait",
	    (long)t150_wq_depth(&q), 4);
	check_next("the spring off", &q, "f5 00 00 00 00 00 00");
	check_next("its strength", &q, "fe 0d 07 07 80 00 00");
	check_next("on", &q, "f4 00 00 00 00 00 00");
	check_next("and off again", &q, "f5 00 00 00 00 00 00");

	/* And the mode survives a clear, as the backend relies on. */
	t150_wq_clear(&q);
	PUSH(&q, 0x1c, 0x00, 0xa0, 0, 0, 0, 0);
	PUSH(&q, 0x1c, 0x00, 0xb0, 0, 0, 0, 0);
	check_int("a cleared classic queue still merges classically",
	    (long)t150_wq_depth(&q), 1);
}

/*
 * The rev lights change with the revs, and nothing else addresses them, so
 * the newest state takes the place of one waiting wherever it stands, and a
 * strip that changes faster than the wheel takes writes cannot fill the queue
 * the forces need. They merge with nothing but themselves: a range waits on
 * its own, as above.
 */
static void
test_classic_rev_lights_merge(void)
{
	struct t150_wirequeue q;
	unsigned int i;

	classic(&q);
	PUSH(&q, 0xf8, 0x12, 0x01, 0, 0, 0, 0);
	PUSH(&q, 0x1c, 0x00, 0xa0, 0, 0, 0, 0);
	PUSH(&q, 0xf8, 0x81, 0x84, 0x03, 0, 0, 0);
	PUSH(&q, 0xf8, 0x12, 0x07, 0, 0, 0, 0);
	PUSH(&q, 0xf8, 0x12, 0x1f, 0, 0, 0, 0);
	check_int("three states of the lights wait as one",
	    (long)t150_wq_depth(&q), 3);
	check_next("in the first state's place, with the newest", &q,
	    "f8 12 1f 00 00 00 00");
	check_next("then the force", &q, "1c 00 a0 00 00 00 00");
	check_next("then the range, untouched", &q, "f8 81 84 03 00 00 00");
	check_next("and nothing else", &q, "");

	/* A wheel that takes nothing while the revs climb and fall. */
	classic(&q);
	for (i = 0; i < 4 * T150_WQ_MAX; i++)
		PUSH(&q, 0xf8, 0x12, (uint8_t)((1u << (i % 6)) - 1u), 0, 0, 0,
		    0);
	check_int("a strip changing for ever is one packet",
	    (long)t150_wq_depth(&q), 1);
	check_int("and nothing was refused", (long)q.dropped, 0);
}

int
main(void)
{
	test_a_superseded_level_is_replaced_not_queued();
	test_different_parameters_do_not_merge();
	test_a_stop_cannot_swallow_a_play();
	test_a_repeated_stop_does_not_overtake_a_play();
	test_a_repeated_setting_does_not_overtake_its_opposite();
	test_a_merge_keeps_its_place_in_the_queue();
	test_a_level_after_a_stop_stays_behind_it();
	test_a_play_is_not_a_barrier();
	test_a_play_does_not_overtake_its_level();
	test_levels_behind_a_stop_still_coalesce();
	test_a_commit_does_not_overtake_its_own_first_and_update();
	test_a_whole_set_uploaded_twice_replaces_itself_in_place();
	test_another_class_in_the_slot_is_not_passed();
	test_depth_is_bounded_by_the_effects_not_by_the_rate();
	test_a_full_queue_keeps_what_it_accepted();
	test_a_full_queue_refuses_rather_than_lying();
	test_clearing_empties_the_queue();
	test_refusals();
	test_length_is_part_of_the_key();
	test_no_two_slots_look_alike();
	test_classic_updates_of_one_slot_merge();
	test_classic_reload_does_not_overtake_its_stop();
	test_classic_load_behind_a_lone_stop_waits();
	test_classic_stops_merge();
	test_classic_constant_near_no_force_is_bounded();
	test_classic_merge_stops_at_the_slots_own_commands();
	test_classic_other_slots_do_not_block_a_merge();
	test_classic_settings_never_merge();
	test_classic_rev_lights_merge();

	if (failures != 0) {
		fprintf(stderr, "wirequeue_check: %d failure(s)\n", failures);
		return 1;
	}

	printf("wirequeue_check: ok\n");
	return 0;
}
