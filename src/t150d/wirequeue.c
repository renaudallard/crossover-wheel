/*
 * wirequeue.c - packets waiting for a wheel that is slower than the daemon.
 *
 * The daemon can build force feedback packets faster than the wheel will
 * take them. Measured: the emitter flushes up to four dirty slots, at most
 * once every four milliseconds, and a constant costs two packets because
 * Thrustmaster's own driver pairs every update with a control, so a game
 * holding three slots asks for at least 1250 packets a second. The fastest
 * the vendor's driver ever puts two packets on that wire, in
 * tmp/oldffb/directX_constforce.pcapng, is 1.344 ms apart, so the wheel takes
 * on the order of 740 a second.
 *
 * The excess has to go somewhere. A plain queue makes it latency: 0.1.23
 * shipped one and the tester's log ends "the writer dropped 12860 packet(s)",
 * which is a queue that spent the session full, so every force waited behind
 * a hundred and twenty seven others before reaching the wheel. He felt it as
 * a wheel with no resistance to a quick turn, which is what a force arriving
 * a fifth of a second late is.
 *
 * So the queue coalesces. The wheel holds one value per parameter, so a
 * packet still waiting when a newer one arrives for the same parameter was
 * never going to be felt: the newer value takes its place, in its place. The
 * depth is then bounded by how many distinct packets exist rather than by
 * how fast the game talks, and the wheel always gets the freshest state the
 * daemon has.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <string.h>

#include "t150/t150.h"
#include "wirequeue.h"

/*
 * What makes two packets the same parameter. Every packet the daemon builds
 * starts with an opcode and then names what it addresses: ff_first and
 * ff_update carry a little endian parameter id at bytes 1 and 2, ff_commit
 * and the control packet carry the slot at byte 1, and the settings, gain
 * and input packets are short and identify themselves by their own second
 * byte. Three bytes and the length cover all of them.
 *
 * The length matters because a condition's ff_first and its ff_update share
 * the opcode 0x05 and are told apart by the ids at bytes 1 and 2, and a
 * length that also differed would be a second guard. It costs nothing to
 * have both.
 *
 * A control packet's mode is byte 2, so a play and a stop for one slot are
 * different keys and neither can swallow the other. Telling them apart is
 * necessary but not sufficient: see same_target below for the order.
 */
static int
same_parameter(const struct t150_wire *a, const uint8_t *buf, size_t len)
{
	size_t n;

	if (a->len != len)
		return 0;

	n = len < 3 ? len : 3;

	return memcmp(a->buf, buf, n) == 0;
}

/*
 * How many leading bytes name what a packet addresses, as opposed to which
 * value it carries there. A parameter id is two bytes, a slot or a setting
 * number is one, and the gain and input packets address the only thing they
 * can.
 */
static size_t
target_len(uint8_t op)
{
	switch (op) {
	case T150_FF_FIRST_CONSTANT:	/* 0x02, and 0x05 for a condition, */
	case T150_FF_UPDATE_CONSTANT:	/* carry the parameter id at 1 and 2 */
	case T150_FF_UPDATE_PERIODIC:
	case T150_FF_UPDATE_CONDITION:
		return 3;
	case T150_FF_COMMIT_F0:		/* the slot at byte 1 */
	case T150_FF_OP_CONTROL:
	case T150_OP_SETTINGS:		/* which setting, at byte 1 */
		return 2;
	default:			/* gain and input: the opcode is all */
		return 1;
	}
}

/*
 * Whether a packet carries effect parameters, which is every packet of an
 * upload: ff_first and ff_update under any of their class bytes, and the
 * commit. A control packet, a setting, the gain and the input are not. The
 * condition class byte is one value for both ff_first and ff_update, so it
 * is named once.
 */
static int
is_parameter(uint8_t op)
{
	return op == T150_FF_FIRST_CONSTANT || op == T150_FF_FIRST_CONDITION ||
	    op == T150_FF_UPDATE_CONSTANT || op == T150_FF_UPDATE_PERIODIC ||
	    op == T150_FF_COMMIT_F0;
}

/* A first or an update, which writes a parameter block, unlike a commit. */
static int
is_block(uint8_t op)
{
	return is_parameter(op) && op != T150_FF_COMMIT_F0;
}

/*
 * Whether a waiting packet carries parameters of the effect in this slot. The
 * commit names the slot, and a first and an update the slot's two parameter
 * ids.
 */
static int
parameter_of(const struct t150_wire *w, uint8_t slot)
{
	unsigned int id;

	if (!is_parameter(w->buf[0]))
		return 0;
	if (w->buf[0] == T150_FF_COMMIT_F0)
		return w->buf[1] == slot;

	id = w->buf[1] | (unsigned int)w->buf[2] << 8;

	return id == t150_ff_pk_id0(slot) || id == t150_ff_pk_id1(slot);
}

/*
 * Whether two packets are two states of one thing, which is a wider question
 * than same_parameter's. A play and a stop for one slot are different
 * parameters and the same target, and so are an autocenter enable and its
 * disable.
 *
 * And so are a constant's first and a spring's for one slot: the class byte
 * says how the block is laid out, the id behind it which block it is. Told
 * apart by the class, a slot loaded as a constant, a spring and a constant
 * again had the last constant merge into the one ahead of the spring, and the
 * wheel was left with the spring's block under a constant's commit.
 */
static int
same_target(const struct t150_wire *a, const uint8_t *buf, size_t len)
{
	size_t n;

	if (a->len == 0)
		return 0;

	n = target_len(buf[0]);
	if (is_block(a->buf[0]) && is_block(buf[0]))
		return n <= a->len && n <= len &&
		    memcmp(a->buf + 1, buf + 1, n - 1) == 0;
	if (a->buf[0] != buf[0])
		return 0;

	return n <= a->len && n <= len && memcmp(a->buf, buf, n) == 0;
}

void
t150_wq_init(struct t150_wirequeue *q)
{
	memset(q, 0, sizeof(*q));
}

/*
 * Everything waiting is thrown away. Called when the wheel has gone: there
 * is nowhere to put these, and a wheel that comes back is re-uploaded from
 * the session rather than from whatever was in flight when it left.
 */
void
t150_wq_clear(struct t150_wirequeue *q)
{
	q->tail = q->head;
}

unsigned int
t150_wq_depth(const struct t150_wirequeue *q)
{
	return q->head - q->tail;
}

void
t150_wq_classic(struct t150_wirequeue *q, int classic)
{
	q->classic = classic != 0;
}

/*
 * The rev lights, an extended command. Nothing else addresses them, so a
 * newer state takes the place of one still waiting, wherever it stands: the
 * strip is not a force, and its order against the forces means nothing. Left
 * to append, a strip that changes faster than a slow wheel takes writes would
 * fill the queue that the forces need. RESEARCH.md G16.
 */
#define classic_leds	t150_classic_is_leds

/* The operations of a classic slot command, in its low nibble. */
#define CLASSIC_LOAD	0x01u
#define CLASSIC_STOP	0x03u
#define CLASSIC_UPDATE	0x0cu

/*
 * Which of a classic Logitech wheel's four force slots a command addresses,
 * as the bits of its high nibble, or 0 for one that addresses none. A slot
 * command is a load (0x01), a stop (0x03) or an update (0x0c) in its low
 * nibble, and 0xf3 stops all four. The loop mode, the extended commands and
 * the centring spring address no slot. RESEARCH.md G3 and G8.
 */
static unsigned int
classic_slots(const uint8_t *buf, size_t len)
{
	uint8_t op;

	if (len < 2)
		return 0;
	op = buf[0] & 0x0fu;
	if (op != CLASSIC_LOAD && op != CLASSIC_STOP && op != CLASSIC_UPDATE)
		return 0;

	return buf[0] >> 4;
}

/*
 * The classic wheel's rule, which is the T150's reasoning with that wheel's
 * commands: a command for one slot only ever merges into the newest one
 * waiting for that slot, where it stands, so nothing that addresses the slot
 * is passed. What the wheel is left holding is what it would have held, and
 * only states that were never going to be felt are skipped.
 *
 * - A stop after a stop is the same state, and is dropped.
 * - A stop after a load or an update takes its place: that force was going
 *   to end before anything else touched the slot.
 * - A load or an update after a load or an update of the same kind takes
 *   its place with the newer parameters. An update keeps the header waiting
 *   there; a load replaces it, since after the wheel was scrubbed an update
 *   may still be waiting for a slot that is no longer playing.
 * - A load after a stop is where a reload must not lose the stop before it,
 *   since nothing says the wheel takes a new kind over one it is rendering.
 *   It merges only behind two stops, taking the newer one's place while the
 *   older still stops the slot first. Behind one it waits: what the slot
 *   held before that stop is not in the queue, since a stop takes the place
 *   of a force waiting before it.
 *
 * - The rev lights take the place of the rev lights, see classic_leds.
 *
 * Anything else is appended, as is a command for several slots, and one
 * waiting for several slots is merged into only by a stop that it already
 * makes. The constant slot near no force is what this is for: the mixer
 * stops it at no force and loads it again with the next, and a force
 * hovering there while the wheel is slow would otherwise fill the queue.
 * Merged, a slot waits as at most a stop and one force, or two stops.
 *
 * Returns 1 when the command is accounted for, merged or dropped.
 */
static int
classic_merge(struct t150_wirequeue *q, const uint8_t *buf, size_t len)
{
	unsigned int slots = classic_slots(buf, len), i;
	struct t150_wire *w = NULL, *w2 = NULL;
	uint8_t op = buf[0] & 0x0fu, wop;

	if (classic_leds(buf, len)) {
		for (i = q->head; i != q->tail; ) {
			struct t150_wire *c = &q->ring[--i % T150_WQ_MAX];

			if (c->len == len && classic_leds(c->buf, c->len)) {
				memcpy(c->buf, buf, len);
				q->merged++;
				return 1;
			}
		}
		return 0;
	}

	if (slots == 0 || (slots & (slots - 1)) != 0)
		return 0;

	for (i = q->head; i != q->tail; ) {
		struct t150_wire *c = &q->ring[--i % T150_WQ_MAX];

		if ((classic_slots(c->buf, c->len) & slots) == 0)
			continue;
		if (w != NULL) {
			w2 = c;
			break;
		}
		w = c;
	}
	if (w == NULL)
		return 0;
	wop = w->buf[0] & 0x0fu;

	if (op == CLASSIC_STOP && wop == CLASSIC_STOP) {
		q->merged++;
		return 1;
	}
	if (classic_slots(w->buf, w->len) != slots || w->len != len)
		return 0;

	if (op == CLASSIC_STOP) {
		memcpy(w->buf, buf, len);
	} else if (wop != CLASSIC_STOP) {
		if (w->buf[1] != buf[1])
			return 0;
		if (op == CLASSIC_UPDATE)
			memcpy(w->buf + 1, buf + 1, len - 1);
		else
			memcpy(w->buf, buf, len);
	} else {
		if (op != CLASSIC_LOAD || w2 == NULL ||
		    (w2->buf[0] & 0x0fu) != CLASSIC_STOP)
			return 0;
		memcpy(w->buf, buf, len);
	}
	q->merged++;

	return 1;
}

/*
 * Newest value, oldest position. Replacing a waiting packet where it stands
 * is what keeps the order the daemon asked for: a queue that moved the merged
 * packet to the back could put an update after the commit that defines it, or
 * a level after the stop that ended it, and both of those are wrong on the
 * wire.
 *
 * The cost of holding the position is that a value can be written earlier
 * than the daemon asked for it, ahead of another packet queued in between.
 * That is only sound while nothing queued in between addresses the same
 * thing, so the search runs from the newest end and stops at the first
 * packet that does. If that packet carries the same value the merge is
 * safe, because nothing after it has anything to say about this target; if
 * it carries a different one the newcomer has to go behind it.
 *
 * Searching from the oldest end instead is what this did, and it reordered
 * a repeat: given a stop, a play and a stop for one slot, the second stop
 * merged into the first and the wheel was left playing an effect the game
 * had stopped. A play and a stop are different parameters, so neither ever
 * swallowed the other, which is what made it look safe.
 *
 * The search also stops at three packets that are not the same target at all:
 * a waiting stop, for a commit the first or update it belongs behind, and for
 * a play the parameters it starts. See the loop for what each of those
 * reordered.
 *
 * Returns 0 whether the packet was appended or merged, and -1 when it could
 * not be taken: either it cannot be represented, or the queue is full. A
 * caller that is told 0 may record the packet as written; that is the whole
 * contract, and it is why a full queue refuses rather than making room.
 */
int
t150_wq_push(struct t150_wirequeue *q, const uint8_t *buf, size_t len)
{
	unsigned int i;

	if (len == 0 || len > sizeof(q->ring[0].buf))
		return -1;

	if (q->classic) {
		if (classic_merge(q, buf, len))
			return 0;
		goto append;
	}

	for (i = q->head; i != q->tail; ) {
		struct t150_wire *w = &q->ring[--i % T150_WQ_MAX];

		/*
		 * Three things a merge must not pass, and same_target cannot
		 * see any of them, because it keys on the parameter id and a
		 * control or a commit for the same slot carries a different
		 * one.
		 *
		 * A stop that is still waiting is a barrier for every
		 * parameter packet behind it. A level uploaded after a stop
		 * used to merge into the level before it, ahead of the stop,
		 * so the wheel rendered the new level for as long as the queue
		 * took to reach the stop: a full scale constant re-uploaded
		 * the other way after a stop was a kick in that direction
		 * first. Any slot's stop, not only this packet's, because the
		 * slot of a parameter packet is only recoverable from its id
		 * and this file does not know that arithmetic. Stops are
		 * rare and levels are not, so the coalescing that matters is
		 * untouched.
		 *
		 * And a commit never passes a first or an update. A game
		 * redefining an effect while the writer still holds the
		 * previous commit sends first, update and commit again, and
		 * the commit merged into the old commit's place, ahead of the
		 * two packets that define it: the wheel received the new
		 * commit, then the play behind it, then a bare ff_first,
		 * which flush_slot says is a sequence no wheel has been seen
		 * receiving.
		 *
		 * Nor does a play pass the parameters it starts. The writer
		 * takes a level and leaves its play waiting, the next level
		 * goes behind that play, and its own play then merged into
		 * the one ahead of it: the wheel got the level with nothing
		 * after it, which session_emit says a tester felt as a worse
		 * force. Only this slot's parameters, since a play names its
		 * slot, so the plays of several effects still coalesce.
		 *
		 * All three are checked in tests/wirequeue_check.c against
		 * the emitter's own sequences.
		 */
		if (is_parameter(buf[0]) && w->buf[0] == T150_FF_OP_CONTROL &&
		    w->buf[2] == T150_FF_CTRL_STOP)
			break;
		if (buf[0] == T150_FF_COMMIT_F0 && is_parameter(w->buf[0]) &&
		    w->buf[0] != T150_FF_COMMIT_F0)
			break;
		if (buf[0] == T150_FF_OP_CONTROL && len > 2 &&
		    buf[2] == T150_FF_CTRL_PLAY && parameter_of(w, buf[1]))
			break;

		if (!same_target(w, buf, len))
			continue;
		if (!same_parameter(w, buf, len))
			break;

		memcpy(w->buf, buf, len);
		q->merged++;

		return 0;
	}

	/*
	 * Nothing waiting addresses this, so it is new work. Full here means
	 * the wheel has stopped taking writes altogether rather than merely
	 * lagging, since coalescing has already collapsed everything it can.
	 *
	 * Refuse the newcomer rather than making room for it. Discarding the
	 * oldest is what this did, and the packet it discarded had already
	 * been reported written: the session recorded it in the slot's sent
	 * bytes, stopped believing the slot was dirty, and never sent it
	 * again, so a force could go missing with every layer reporting
	 * success. Refusing is the only answer that stays true, because it is
	 * the one the caller can still act on: the slot stays dirty and the
	 * next pass tries again.
	 */
append:
	if (q->head - q->tail >= T150_WQ_MAX) {
		q->dropped++;

		return -1;
	}

	q->ring[q->head % T150_WQ_MAX].len = (uint8_t)len;
	memcpy(q->ring[q->head % T150_WQ_MAX].buf, buf, len);
	q->head++;

	return 0;
}

/* One packet out, oldest first, or 0 if there is nothing waiting. */
int
t150_wq_pop(struct t150_wirequeue *q, struct t150_wire *out)
{
	if (q->head == q->tail)
		return 0;

	*out = q->ring[q->tail % T150_WQ_MAX];
	q->tail++;

	return 1;
}
