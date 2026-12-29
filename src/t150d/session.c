/*
 * session.c - what the daemon does with a frame.
 *
 * No sockets and no clock of its own: every entry point is handed the
 * current time. That keeps the watchdog and the emitter testable in
 * simulated time rather than by waiting.
 *
 * A frame says what the game wants; t150_session_tick decides when the wheel
 * hears about it. Effect parameters are state, so they are coalesced: a slot
 * remembers the bytes it last put on the wire and a pass sends nothing when
 * they have not moved. Everything else is an event, and events are never
 * deferred and never merged, because the wheel starting, stopping or going
 * safe is a thing that happens rather than a value that holds.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <string.h>

#include "t150/encode.h"
#include "t150/revs.h"
#include "t150/t150.h"
#include "t150d.h"

#define PKT_MAX	T150_PKT_MAX

/*
 * What to call an effect in the log. One table, because the parameter line
 * and the start and stop lines all want it and two tables would drift apart.
 * The name is the kind the wheel is given, after any downgrade, which is
 * reported on its own line when it happens.
 */
static const char *
kind_name(uint8_t kind)
{
	switch (kind) {
	case T150_EFFECT_CONSTANT:	return "constant";
	case T150_EFFECT_RAMP:		return "ramp";
	case T150_EFFECT_SQUARE:	return "square";
	case T150_EFFECT_SINE:		return "sine";
	case T150_EFFECT_TRIANGLE:	return "triangle";
	case T150_EFFECT_SAWTOOTH_UP:	return "sawtooth up";
	case T150_EFFECT_SAWTOOTH_DOWN:	return "sawtooth down";
	case T150_EFFECT_SPRING:	return "spring";
	case T150_EFFECT_DAMPER:	return "damper";
	case T150_EFFECT_FRICTION:	return "friction";
	case T150_EFFECT_INERTIA:	return "inertia";
	default:			return "nothing";
	}
}

static void
reply_ok(struct t150_reply *rep)
{
	rep->op = T150_OP_OK;
	rep->len = 0;
}

static void
reply_err(struct t150_reply *rep, enum t150_proto_err err)
{
	rep->op = T150_OP_ERROR;
	rep->payload[0] = (uint8_t)(err & 0xff);
	rep->payload[1] = (uint8_t)(err >> 8);
	rep->len = 2;
}

/* Returns 0 if the whole packet reached the backend. */
static int
emit(struct t150_session *s, const uint8_t *buf, size_t len)
{
	if (len == 0)
		return -1;

	s->armed = 1;

	return s->be->write(s->be->priv, buf, len);
}

/*
 * A sequence from the wheel's descriptor, through emit, stopping at the first
 * packet the backend refuses. Returns 0 when every packet reached it, and -1
 * when one did not or the wheel had none to give, which is what emit says of
 * a packet that would not encode.
 */
static int
emit_seq(struct t150_session *s, const struct t150_wire *w, size_t n)
{
	size_t i;

	if (n == 0)
		return -1;
	for (i = 0; i < n; i++)
		if (emit(s, w[i].buf, w[i].len) != 0)
			return -1;

	return 0;
}

/*
 * A per-effect gain is DirectInput's, not the wheel's: the wheel has one
 * device gain and no notion of a gain per slot. Fold it into the magnitudes
 * before encoding, which is what the game asked for.
 */
static int32_t
apply_gain(int32_t v, uint32_t gain)
{
	if (gain >= (uint32_t)T150_DI_MAX)
		return v;

	return (int32_t)(((int64_t)v * (int32_t)gain) / T150_DI_MAX);
}

/*
 * The gain the wheel is given: the game's, scaled by -s. Both are 0 to
 * 10000, so the product fits in 32 bits, and a game's gain above full is
 * taken as full, as it is everywhere else here.
 */
static uint32_t
wheel_gain(const struct t150_session *s, uint32_t gain)
{
	if (gain > (uint32_t)T150_DI_MAX)
		gain = (uint32_t)T150_DI_MAX;

	return gain * s->strength / (uint32_t)T150_DI_MAX;
}

/* Which -F family the game's kind of effect belongs to. */
static enum t150_fx_family
fx_family(uint8_t kind)
{
	switch (kind) {
	case T150_EFFECT_CONSTANT:
	case T150_EFFECT_RAMP:
		return T150_FX_CONSTANT;
	case T150_EFFECT_SPRING:
		return T150_FX_SPRING;
	case T150_EFFECT_DAMPER:
	case T150_EFFECT_FRICTION:
	case T150_EFFECT_INERTIA:
		return T150_FX_DAMPER;
	default:
		return T150_FX_PERIODIC;
	}
}


static void
scale_effect(struct t150_effect *ef)
{
	uint32_t g = ef->gain;

	if (g >= (uint32_t)T150_DI_MAX)
		return;

	/*
	 * The envelope rides on the same force, so it scales with it. Left
	 * alone, a halved effect kept a full strength attack and fade and
	 * pushed harder at the ends than in the middle.
	 */
	if (ef->envelope.present) {
		ef->envelope.attack_level =
		    apply_gain(ef->envelope.attack_level, g);
		ef->envelope.fade_level =
		    apply_gain(ef->envelope.fade_level, g);
	}

	switch (ef->kind) {
	case T150_EFFECT_CONSTANT:
		ef->u.constant.magnitude = apply_gain(ef->u.constant.magnitude, g);
		break;
	case T150_EFFECT_SQUARE:
	case T150_EFFECT_TRIANGLE:
	case T150_EFFECT_SINE:
	case T150_EFFECT_SAWTOOTH_UP:
	case T150_EFFECT_SAWTOOTH_DOWN:
		ef->u.periodic.magnitude = apply_gain(ef->u.periodic.magnitude, g);
		ef->u.periodic.offset = apply_gain(ef->u.periodic.offset, g);
		break;
	case T150_EFFECT_SPRING:
	case T150_EFFECT_DAMPER:
		/*
		 * The coefficients are the slope and the saturations only cap
		 * it, so scaling the caps alone left the wheel pushing at
		 * full rate everywhere below them. A condition's output is
		 * coefficient times displacement, clamped, and the gain
		 * belongs to the output.
		 */
		ef->u.condition.pos_coeff =
		    apply_gain(ef->u.condition.pos_coeff, g);
		ef->u.condition.neg_coeff =
		    apply_gain(ef->u.condition.neg_coeff, g);
		ef->u.condition.pos_saturation =
		    apply_gain(ef->u.condition.pos_saturation, g);
		ef->u.condition.neg_saturation =
		    apply_gain(ef->u.condition.neg_saturation, g);
		break;
	default:
		break;
	}
}

/*
 * A slot's effect as it goes to the wheel: what the game asked for, with its
 * own gain already folded in at upload, scaled by -F for the family of the
 * kind the game asked for. Applied here, when it is sent, rather than at the
 * upload, so a strength changed while the daemon runs reaches an effect the
 * wheel already holds, a spring loaded once at the start of a race included.
 * The encoders do not read an effect's gain, so it carries the strength into
 * scale_effect and nothing else.
 *
 * A force the wheel was let go of has no strength at all, however it comes to
 * be sent, a wheel that has been away included.
 */
static void
sent_effect(const struct t150_session *s, const struct t150_slot *sl,
    struct t150_effect *ef)
{
	*ef = sl->ef;
	ef->gain = sl->let_go ? 0 : s->fx_strength[fx_family(sl->source_kind)];
	scale_effect(ef);
}

/*
 * Put a slot's desired effect on the wheel, and only if it is not there
 * already.
 *
 * The three packets correlate through slot keys. This used to send all
 * three on any difference, justified by a claim that the only sequence a
 * wheel had been measured accepting was the set, cited to RESEARCH.md A43.
 * That citation was wrong: A43 is the end to end force delivery test and
 * says nothing about packet sequences. The vendor's own DirectInput capture
 * says the opposite, and is in this tree.
 *
 * What this saves is the common case, which is a game re-uploading an effect
 * it has not changed: that now costs a comparison instead of three writes.
 *
 * The comparison is of the encoded bytes rather than of the effect struct,
 * because the two are not the same question. A constant's level is one signed
 * byte, so sixty four DirectInput magnitudes share it, and direction is not
 * a field of the wire form at all for a periodic or a condition. Comparing
 * structs would send packets the wheel cannot tell apart, and would read
 * padding and the inactive tail of a union while doing it.
 *
 * Returns 0 when the wheel holds the effect, -1 when a write failed, and -2
 * when the effect cannot be encoded at all. The two failures are different:
 * a write may succeed next time and an encoding never will.
 */
static int control(struct t150_session *s, uint8_t slot, int play,
	    uint8_t iterations);

/* Where a ramp has slid to. Defined with the slicer, needed by do_upload. */
static int32_t ramp_level(const struct t150_slot *sl, uint64_t now_ms);

/* Whether a slot's own window has passed. Defined with the emitter. */
static int slot_expired(const struct t150_slot *sl, uint64_t now_ms);

static void session_notice_lost(struct t150_session *s);

/* Whether this wheel takes its forces from the host mixer. See t150d.h. */
static int
host_mixer(const struct t150_session *s)
{
	return s->be->wheel->host_mixer;
}

/*
 * What the mixer is to render: every slot it renders, as the effect the game
 * asked for. Returns how many, with ef holding the effects fx points into.
 */
static size_t
mix_inputs(const struct t150_session *s, struct t150_effect *ef,
    struct t150_mix_effect *fx)
{
	size_t i, n = 0;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		const struct t150_slot *sl = &s->slots[i];

		if (!sl->used || !sl->mix_on ||
		    sl->ef.kind == T150_EFFECT_NONE)
			continue;
		sent_effect(s, sl, &ef[n]);
		/*
		 * The slot keeps a ramp as a constant, which is what the T150's
		 * slicer walks. The mixer renders the slide itself, so it is
		 * given the ramp the game asked for, with the effect's gain on
		 * both ends the way do_upload puts it on the start.
		 */
		if (sl->source_kind == T150_EFFECT_RAMP) {
			uint32_t cs = s->fx_strength[T150_FX_CONSTANT];

			ef[n].kind = T150_EFFECT_RAMP;
			ef[n].u.ramp.start = apply_gain(apply_gain(
			    sl->ramp.start, sl->ef.gain), cs);
			ef[n].u.ramp.end = apply_gain(apply_gain(
			    sl->ramp.end, sl->ef.gain), cs);
		}
		fx[n].ef = &ef[n];
		fx[n].started_ms = sl->started_ms;
		fx[n].iterations = sl->iterations;
		n++;
	}

	return n;
}

/*
 * One pass of the host mixer over every slot it renders, written to the
 * wheel. Returns 0 when everything the pass produced was taken, which
 * includes a pass that had nothing to send.
 *
 * A refused write leaves the mixer believing nothing about the wheel, so the
 * next pass states every slot again: the mixer records a packet as sent when
 * it hands it out, and only forgetting undoes that.
 */
static int
mix_pass(struct t150_session *s)
{
	struct t150_effect ef[T150_SLOT_MAX];
	struct t150_mix_effect fx[T150_SLOT_MAX];
	struct t150_wire out[T150_MIX_SLOTS];
	size_t i, n, w;

	n = mix_inputs(s, ef, fx);
	w = t150_mix_pass(&s->mix, fx, n, wheel_gain(s, s->gain), s->clock_ms,
	    out, T150_MIX_SLOTS);
	s->next_mix_ms = s->clock_ms + T150_MIX_PERIOD_MS;

	/*
	 * When this pass stops being true: the soonest moment after it at
	 * which anything rendered changes on its own. Taken here, from the
	 * moment the pass describes, and not from whenever the tick next
	 * asks, which could be the very moment a start delay ran out with
	 * nothing having rendered it.
	 */
	s->mix_due_ms = UINT64_MAX;
	for (i = 0; i < n; i++) {
		uint64_t at = t150_mix_next(&fx[i], s->clock_ms);

		if (at < s->mix_due_ms)
			s->mix_due_ms = at;
	}

	for (i = 0; i < w; i++) {
		if (emit(s, out[i].buf, out[i].len) != 0) {
			t150_mix_forget(&s->mix);
			s->mix_owed = 1;
			s->mix_failed = 1;
			return -1;
		}
	}
	/* A pass that left work for the next one is owed another. */
	s->mix_owed = s->mix.pending;
	s->mix_failed = 0;

	return 0;
}

/*
 * Returns 0 when the wheel already holds the effect and nothing was sent,
 * 1 when only the update went, 2 when the whole set went, -1 when a write
 * failed and -2 when the effect cannot be encoded at all. The caller needs
 * to tell 1 from 2: a modulated constant is re-played after a bare update
 * and must not be re-played after a full upload, which carries its own.
 */
static int
flush_slot(struct t150_session *s, struct t150_slot *sl)
{
	struct t150_effect ef;
	struct t150_wire pkt[3];
	size_t i, first, last;
	int moved[3];

	/*
	 * A wheel with a host mixer is not given effects, so there is nothing
	 * to upload. A slot it renders is brought up to date by a pass, and
	 * one it does not render is used as it stands the moment it is
	 * started. Never 1: the re-play below that answer is the T150's.
	 */
	if (host_mixer(s))
		return sl->mix_on && mix_pass(s) != 0 ? -1 : 0;

	sent_effect(s, sl, &ef);
	memset(pkt, 0, sizeof(pkt));
	pkt[0].len = (uint8_t)t150_enc_ff_first(pkt[0].buf, sizeof(pkt[0].buf),
	    &ef);
	pkt[1].len = (uint8_t)t150_enc_ff_update(pkt[1].buf, sizeof(pkt[1].buf),
	    &ef);
	pkt[2].len = (uint8_t)t150_enc_ff_commit(pkt[2].buf, sizeof(pkt[2].buf),
	    &ef);

	for (i = 0; i < 3; i++) {
		if (pkt[i].len == 0)
			return -2;
		moved[i] = pkt[i].len != sl->sent[i].len ||
		    memcmp(pkt[i].buf, sl->sent[i].buf, pkt[i].len) != 0;
	}
	if (!moved[0] && !moved[1] && !moved[2])
		return 0;

	/*
	 * Which of the three actually go.
	 *
	 * A level that has moved and nothing else is one packet, because that
	 * is what the vendor's own driver sends. Its DirectInput capture,
	 * tmp/oldffb/directX_constforce.pcapng, uploads the effect once and
	 * then modulates it with twenty four bare ff_update packets and never
	 * re-states the pair around them. Re-sending all three cost this
	 * daemon two writes in every three, and every write is a synchronous
	 * IOKit call on the one thread the game is waiting on.
	 *
	 * A change to ff_first or ff_commit is a different thing: those carry
	 * the envelope, the duration and the effect's type, so the effect is
	 * being redefined rather than moved, and then the whole set goes in
	 * order. That also keeps the rule that a bare ff_first or a bare
	 * ff_commit is never sent, which is a sequence no wheel has been seen
	 * receiving.
	 *
	 * -t restores the old behaviour for anyone who needs to compare, and
	 * exists because this changes the hot path of something that works.
	 */
	if (s->always_triple || moved[0] || moved[2]) {
		first = 0;
		last = 2;
	} else {
		first = 1;
		last = 1;
	}

	/*
	 * Recorded per packet and only once its write has succeeded, and a
	 * whole set is forgotten before it goes, so a failure part way through
	 * leaves the slot believing exactly what reached the wheel and the
	 * next pass sends the set again. A packet refused with the bytes it
	 * had before otherwise compared as one the wheel holds: a new
	 * envelope moves only the first of the three, and its commit was
	 * never sent.
	 */
	if (first == 0)
		memset(sl->sent, 0, sizeof(sl->sent));
	for (i = first; i <= last; i++) {
		if (emit(s, pkt[i].buf, pkt[i].len) != 0)
			return -1;
		sl->sent[i] = pkt[i];
	}

	return first == last ? 1 : 2;
}

static int
control(struct t150_session *s, uint8_t slot, int play, uint8_t iterations)
{
	uint8_t pkt[PKT_MAX];
	size_t n;
	int r;

	/*
	 * Whether or not the pass below writes anything: a host mixer has
	 * nothing to say yet for an effect with a start delay, and the force
	 * would then come on with the watchdog off, on a game that had hung
	 * in the meantime.
	 */
	if (play)
		s->armed = 1;

	/*
	 * On a wheel with a host mixer the play state is kept here, so a start
	 * or a stop is this flag and a pass that puts the result on the wheel.
	 * The answer is the pass's, which is what lets every rule about a
	 * refused stop work unchanged. The iterations are already in the slot,
	 * where the mixer reads them.
	 */
	if (host_mixer(s)) {
		s->slots[slot].mix_on = play != 0;
		r = mix_pass(s);
	} else {
		n = t150_enc_control(pkt, sizeof(pkt), slot, play, iterations);
		r = emit(s, pkt, n);
	}

	/* A writer's 0 is not yet the wheel's, see stops_unsure. */
	if (play)
		s->stops_unsure &= (uint16_t)~(1u << slot);
	else if (r == 0 && s->be->drain != NULL)
		s->stops_unsure |= (uint16_t)(1u << slot);

	return r;
}

/*
 * Stop one slot, and separate the two facts a stop used to conflate.
 *
 * The game's intent goes down whether or not the wheel heard, because a stop
 * the wheel refused is still a stop the game asked for. Leaving playing set
 * was what let session_replay_starts, which reads it as "the game wants this
 * running", start the effect again after the wheel came back.
 *
 * What the refusal leaves is stop_owed, which keeps the slot alive so the
 * next pass and the watchdog can try again. Every release path in this file
 * goes through here, because the three that open-coded it disagreed: two
 * checked the write and refused to clear the slot, and the other two ignored
 * it and cleared the slot anyway, which forgot a wheel that was still pulling.
 *
 * Returns 0 when the wheel took the stop.
 */
static int
slot_stop(struct t150_session *s, uint8_t slot)
{
	struct t150_slot *sl = &s->slots[slot];
	int r = 0;

	if (sl->playing || sl->stop_owed)
		r = control(s, slot, 0, 0);

	sl->playing = 0;
	sl->replay = 0;
	/*
	 * Nothing says a parameter packet is inert on a stopped slot, no wheel
	 * has ever been given one, and a pass that fired just after a stop
	 * would be asking that question of a wheel someone is holding.
	 */
	sl->dirty = 0;
	sl->stop_owed = r != 0;
	/*
	 * And the next start on this slot is a new event worth a line,
	 * whichever release path this was.
	 */
	sl->start_said = 0;

	return r;
}

/*
 * A packet was refused after a writer had taken it, and it may have been any
 * of the stops the wheel has not been seen to take, so all of them are owed
 * again. A stop for a slot that is stopped already changes nothing.
 *
 * Without this a stop refused that late was lost: the slot counted as stopped,
 * the watchdog and every safe state passed over it, and the wheel went on
 * pulling after the game had gone, until something played in that slot again.
 *
 * Not a slot that plays, whose start has replaced the stop, nor one the
 * watchdog parked, whose stop is known to have landed.
 */
static void
owe_lost_stops(struct t150_session *s)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		struct t150_slot *sl = &s->slots[i];

		if (!(s->stops_unsure & 1u << i) || sl->playing ||
		    sl->restart_owed)
			continue;
		sl->used = 1;
		sl->stop_owed = 1;
	}
	s->stops_unsure = 0;
	s->stops_lost = 0;
	s->next_stops_ms = s->clock_ms + T150_STOP_RETRY_MS;
}

/* Whether any slot is still waiting for a stop the wheel would not take. */
static int
stops_owed(const struct t150_session *s)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		if (s->slots[i].used && s->slots[i].stop_owed)
			return 1;
	}

	return 0;
}

void
t150_session_init(struct t150_session *s, struct t150_backend *be,
    const char *token)
{
	size_t i;

	memset(s, 0, sizeof(*s));
	s->be = be;
	/*
	 * Agreeing with the backend from the start. A new session has nothing
	 * on the wheel to reconcile, so beginning at 0 against a backend that
	 * has already acquired it made every session's first tick look like a
	 * re-acquire: a forget, a replay armed for slots that do not exist,
	 * and a second statement of the device settings the hello had only
	 * just made. A displaced session inherits that too, which is where it
	 * reached the wheel.
	 */
	s->epoch = atomic_load(&be->epoch);
	s->lost = atomic_load(&be->lost);
	s->leds_lost = atomic_load(&be->leds_lost);
	s->wheel = be->wheel;
	s->gain = T150_DI_MAX;
	s->strength = T150_DI_MAX;
	for (i = 0; i < T150_FX_FAMILIES; i++)
		s->fx_strength[i] = T150_DI_MAX;
	/* Nothing rendered yet, so nothing that will change. */
	s->mix_due_ms = UINT64_MAX;
	if (token != NULL) {
		strncpy(s->token, token, sizeof(s->token) - 1);
		s->token[sizeof(s->token) - 1] = '\0';
	}
}

/*
 * Whether this session ever reached the wheel. One that had the wheel's
 * input opened for it owes a close; one that emitted anything may have left
 * a force or an autocenter behind. A connection that did neither, which is
 * any process that opens the port and goes away again, touched nothing, and
 * undoing nothing is three HID writes the wheel should not receive on its
 * account.
 *
 * The open is tracked rather than inferred from hello, because a client that
 * says goodbye clears hello itself and the close is still owed at that
 * point. Inferring it left the wheel's input open after every graceful
 * disconnect, which is the failure the abrupt path was written to avoid.
 */
static int
session_touched_wheel(const struct t150_session *s)
{
	return s->input_open || s->armed;
}

/* What settings_lost owes: see the restate in t150_session_tick. */
#define LOST_SPRING	0x01	/* the spring it should hold now */
#define LOST_REST	0x02	/* the gain, the range, a client's spring */

/*
 * Every packet, whatever the wheel says to the first, because on the T150 the
 * enable flag alone releases nothing. See A15. Returns 0 only when the
 * backend took every one of them, which with a writer thread means queued.
 */
static int
emit_autocenter(struct t150_session *s, uint32_t force)
{
	struct t150_wire seq[T150_SEQ_MAX];
	size_t i, n;
	int r = 0;

	n = s->be->wheel->autocenter(seq, T150_SEQ_MAX, force);
	if (n == 0)
		return -1;
	for (i = 0; i < n; i++)
		if (s->be->write(s->be->priv, seq[i].buf, seq[i].len) != 0)
			r = -1;

	return r;
}

/* What leds_said has told the log. */
#define LEDS_SAID_REVS		0x01	/* the game is sending its revs */
#define LEDS_SAID_NONE		0x02	/* and this wheel has no lights */
#define LEDS_SAID_REFUSED	0x04	/* a write of them was refused */

/*
 * Light the first lit of the wheel's rev lights, unless it is known to show
 * that already: a game says its revs fifty times a second and the strip
 * changes far less often. Written with the backend's own write rather than
 * emit, because a light is not a force and must not arm the watchdog over a
 * wheel that holds none.
 *
 * A refusal leaves the wheel's state unknown, so the next REVS is written
 * whatever it says, but not before T150_LEDS_RETRY_MS: a wheel that refuses
 * its lights would otherwise be asked at the rate of the revs. An off for a
 * session that lit any is owed until it lands, and the tick asks again,
 * because once the client has gone no revs will come to do it.
 */
static void
leds_set(struct t150_session *s, unsigned int lit)
{
	const struct t150_wheel *wh = s->be->wheel;
	struct t150_wire seq[T150_SEQ_MAX];
	size_t i, n;
	int r = 0;

	if (wh->leds == NULL || (s->leds_known && s->leds_lit == lit))
		return;

	/* A strip to light is what is owed now, not the off before it. */
	if (lit != 0) {
		s->leds_used = s->leds_lit_here = 1;
		s->leds_off_owed = 0;
	} else if (s->leds_used)
		s->leds_off_owed = 1;
	if (s->clock_ms < s->leds_retry_ms)
		return;
	n = wh->leds(seq, T150_SEQ_MAX, lit);
	if (n == 0)
		r = -1;
	for (i = 0; i < n && r == 0; i++)
		if (s->be->write(s->be->priv, seq[i].buf, seq[i].len) != 0)
			r = -1;

	if (r == 0) {
		s->leds_lit = (uint8_t)lit;
		s->leds_known = 1;
		s->leds_off_owed = 0;
		return;
	}
	s->leds_known = 0;
	s->leds_retry_ms = s->clock_ms + T150_LEDS_RETRY_MS;
	if (s->verbose && !(s->leds_said & LEDS_SAID_REFUSED))
		daemon_log("the wheel refused its rev lights\n");
	s->leds_said |= LEDS_SAID_REFUSED;
}

/*
 * Stop everything and leave the wheel as the person asked.
 *
 * keep_intent is the watchdog's, and nobody else's. It says that the stops
 * below are the daemon's guess that the game has gone rather than anything the
 * game asked for, so a slot the game had running keeps its intent in
 * restart_owed instead of being forgotten. See session_unpark for the other
 * half. Every other caller passes 0 and gets exactly what this always did.
 */
static void
session_safe_state(struct t150_session *s, const char *why, int keep_intent)
{
	uint8_t stopped[T150_SLOT_MAX];
	uint8_t held[T150_SLOT_MAX];
	unsigned int lost0;
	size_t i;

	if (s->verbose && why != NULL)
		daemon_log("safe state: %s\n", why);

	/*
	 * A refusal no tick has seen yet counts now, whatever its pace: the
	 * stops below are the ones that have to land, and a client can go
	 * between the refusal and the next tick. On a host mixer it is also
	 * what makes the pass below write anything, since the mixer believes
	 * the refused stop was taken.
	 */
	session_notice_lost(s);
	if (s->stops_lost)
		owe_lost_stops(s);
	lost0 = s->lost;

	/*
	 * Every stop goes out first and nothing is forgotten until they have
	 * all been answered for, because with a writer the answer to one of
	 * them is not known until the queue behind it has drained.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		/*
		 * What each slot was doing on the way in, because slot_stop
		 * clears it and the loop below is where there is anything
		 * true left to say about it.
		 */
		held[i] = s->slots[i].playing;
		stopped[i] = slot_stop(s, (uint8_t)i) == 0;
	}

	/*
	 * With a writer thread those answers only say the packets were queued.
	 * Wait for the queue before believing any of them.
	 *
	 * A backend that writes on this thread reports the packet that failed
	 * and leaves the hook NULL, so this costs it nothing. One that answers
	 * at queue time cannot, and a stop merely queued and then refused let
	 * the loop below erase a slot the wheel was still rendering: armed
	 * went to 0 with it, so the watchdog never looked at that slot again
	 * and nothing anywhere could stop the force. Measured against this
	 * file, ten seconds of ticks later the stop had still not been sent.
	 */
	if (s->be->drain != NULL &&
	    (s->be->drain(s->be->priv) != 0 ||
	     atomic_load(&s->be->lost) != lost0)) {
		/*
		 * Only a stop not seen to land is in doubt. A slot the
		 * watchdog parked before was stopped then, and nothing went
		 * out for it now.
		 */
		for (i = 0; i < T150_SLOT_MAX; i++) {
			if (s->stops_unsure & 1u << i)
				stopped[i] = 0;
		}
	} else
		s->stops_unsure = 0;	/* every one of them landed */

	/*
	 * Which is also where the watchdog's recovery stops. A slot is parked
	 * below only when its stop landed, so once the drain has taken the
	 * answers back nothing stopped here is parked: each goes to stop_owed
	 * instead and a client that comes back does not get it put back. That
	 * is the safe direction, since a stop the wheel would not take has to win
	 * over a restart of the same effect, and it is the older machinery
	 * doing what it always did. It is not covered by the recovery, and
	 * crossover-wheeld(8) says so.
	 */

	/*
	 * The memset is load-bearing beyond forgetting the effect: it clears
	 * the slot's record of what the wheel holds, and what it owes to be
	 * put back. slot_stop has cleared the dirty flag by then, so a pass
	 * has nothing left to write to a wheel that has just been made safe.
	 *
	 * A slot is only forgotten once its stop has actually reached the
	 * wheel. Forgetting one whose stop was refused is how this used to
	 * give up on the first failed write: used went to 0, so no later pass
	 * and no later safe state would ever look at that slot again, and the
	 * wheel kept pulling with nothing left in the daemon that could stop
	 * it. Anything else keeps the debt, which is what holds armed below.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		/*
		 * Which slots this took, said here rather than beside the
		 * stop above, because with a writer thread the answer up
		 * there is only that the packet was queued and the drain may
		 * have taken it back. A safe state that said a slot stopped
		 * when the wheel refused it would be telling the same lie
		 * do_stop used to tell about its own.
		 *
		 * Only the slots that were playing, so this is bounded by
		 * what the game had running rather than by the slot count. A
		 * tester's log showed one damper started twice with nothing
		 * at all between the two lines, and this is what was missing
		 * from the middle of it.
		 */
		if (s->verbose && held[i]) {
			if (stopped[i])
				daemon_log("slot %u %s stopped by "
				    "the safe state\n", (unsigned int)i,
				    kind_name(s->slots[i].ef.kind));
			else
				daemon_log("slot %u %s could not "
				    "be stopped by the safe state\n",
				    (unsigned int)i,
				    kind_name(s->slots[i].ef.kind));
		}
		/*
		 * A slot the watchdog took from a game that turns out to still
		 * be there is parked rather than forgotten: the effect stays
		 * loaded, the record of what the wheel holds stays true, and
		 * only the game's intent moves aside. Nothing here puts a force
		 * back; session_unpark does, and only a frame from that client
		 * reaches it.
		 */
		if (stopped[i] && keep_intent &&
		    (held[i] || s->slots[i].restart_owed)) {
			/*
			 * Or one already parked, which is not the same test.
			 * A parked slot is not playing, so a second watchdog
			 * fire found nothing held and forgot it, and the
			 * watchdog does fire again: a wheel re-acquired while
			 * the client is quiet re-states the device settings,
			 * which re-arms it. The client that finally came back
			 * then got nothing.
			 *
			 * held is left as what was really playing, because it
			 * is what the log names, and saying a slot was stopped
			 * when it had already been stopped is the lie the line
			 * beside it was written to stop telling.
			 */
			s->slots[i].restart_owed = 1;
			continue;
		}
		if (stopped[i])
			memset(&s->slots[i], 0, sizeof(s->slots[i]));
		else if (s->slots[i].used)
			s->slots[i].stop_owed = 1;
	}
	s->io_err = 0;
	s->emit_failed = 0;

	/*
	 * The autocenter last. A wheel that has been left holding a force
	 * should end up as the person asked rather than fighting whoever grabs
	 * it next, and what they asked for is -a: zero by default, which is
	 * limp, and a spring for someone running a game that sends no forces
	 * at all. Writing a hard zero here undid -a on the first client to go
	 * away and nothing put it back until the wheel was replugged.
	 *
	 * It takes the force, not the enable flag. 0x04 only says whether the
	 * autocenter survives an application opening the wheel's input, and
	 * the effect is active whenever none has, so clearing it releases
	 * nothing. This code sent only 0x04 and therefore never made the
	 * wheel safe. See PROTOCOL.md and RESEARCH.md A15, which cost six
	 * hardware sessions to learn.
	 *
	 * A spring the client set is parked for the watchdog, which is only
	 * guessing that the client has gone. Unlike a slot it is parked
	 * whether or not the stops above landed: putting a spring back
	 * starts no force the game had left running, so there is no stop for
	 * it to overtake.
	 */
	(void)emit_autocenter(s, s->autocenter);
	s->spring_parked = keep_intent && s->client_set_autocenter;

	/*
	 * And the rev lights off, for a session that lit any: a game that has
	 * gone leaves no engine, and the strip would otherwise hold its last
	 * revs until somebody else lit it. A client the watchdog was wrong
	 * about says its revs again within a second and gets them back.
	 */
	s->flashing = 0;
	if (s->leds_used)
		leds_set(s, 0);

	/*
	 * Disarming is what stops the watchdog evaluating, so it may only
	 * happen once the wheel is actually safe. While a stop is still owed
	 * the wheel may be holding a force, and staying armed is what brings
	 * the watchdog back to try again.
	 */
	s->armed = stops_owed(s);
}

/*
 * Everything the watchdog does, and then let the session go.
 *
 * The wheel's input is closed only when the daemon itself is leaving, which
 * is what force means here. It used to be closed on every client disconnect
 * as well, on the reasoning that a client which opened it owed the close, and
 * that contradicted the rule the backend states and this page documents: the
 * daemon holds the input open for as long as it holds the wheel. With the
 * input shut the firmware rests both pedals at maximum, so the next game to
 * enumerate the wheel calibrates them fully pressed and reads every press
 * backwards. Quitting one game should not do that to the next one.
 */
static void
session_release(struct t150_session *s, const char *why, int force)
{
	struct t150_wire seq[T150_SEQ_MAX];
	size_t i, n;

	session_safe_state(s, why, 0);

	/*
	 * Nothing ticks once the daemon is leaving, so a stop the wheel would
	 * not take gets its second try here or never. Before the input is
	 * closed, which only a T150 goes quiet for.
	 */
	if (force && (stops_owed(s) || s->lost != atomic_load(&s->be->lost)))
		session_safe_state(s, "the wheel refused a stop, once more", 0);

	if (force) {
		n = s->be->wheel->input != NULL ?
		    s->be->wheel->input(seq, T150_SEQ_MAX, 0) : 0;
		for (i = 0; i < n; i++)
			(void)s->be->write(s->be->priv, seq[i].buf,
			    seq[i].len);
		s->input_open = 0;
	}
	s->hello = 0;
}

/* The client is gone for good, as opposed to merely quiet. */
void
t150_session_end(struct t150_session *s, const char *why)
{
	if (!session_touched_wheel(s))
		return;

	session_release(s, why, 0);
}

/*
 * We are the ones going away. This one is unconditional: the backend opens
 * and closes the wheel's input on its own account as well, so the last thing
 * the daemon does is state the safe state outright rather than reason about
 * who owed it.
 */
void
t150_session_shutdown(struct t150_session *s, const char *why)
{
	/*
	 * The rev lights' off is not held back by an earlier refusal here:
	 * nothing ticks after this, so it is the last write there will be.
	 */
	s->leds_retry_ms = 0;
	session_release(s, why, 1);
}

void
t150_session_panic(struct t150_session *s, const char *why)
{
	if (!session_touched_wheel(s))
		return;

	session_safe_state(s, why, 0);
}

/*
 * The watchdog's own way into the safe state, which is the only one that keeps
 * what the game had running. See restart_owed and session_unpark.
 */
static void
session_watchdog(struct t150_session *s, const char *why)
{
	session_safe_state(s, why, 1);
}

/*
 * The client is still there, so the watchdog was wrong: put back what it took.
 *
 * The watchdog cannot tell a game that has gone from a game that went quiet,
 * and it has to assume the first, because the cost of being wrong the other
 * way is a wheel pulling at somebody with nothing left to stop it. But a frame
 * arriving afterwards settles it, and until now nothing acted on that. The
 * daemon had emptied its slots, the game had no idea any of it had happened,
 * and a game that starts an effect once and then only modulates it - which is
 * every road force - never asked for a start again. So parameters flowed for
 * the rest of the session and no play packet was ever sent: force feedback
 * simply stopped, with every layer reporting success. RESEARCH.md A53.
 *
 * The starts do not go from here. This restores the intent and asks for the
 * replay the tick already owns, so the parameters reach the wheel before it is
 * told to play them, exactly as they do after a re-acquire.
 */
static void
session_unpark(struct t150_session *s, uint64_t now_ms)
{
	unsigned int n = 0;
	size_t i;

	/*
	 * The spring the game set goes back with them. The safe state left
	 * the wheel at -a, the connection never dropped, so the game has no
	 * reason to say its own again: one that had turned the spring off
	 * drove the rest of the session against -a, and one that had turned
	 * it on lost it. It goes from here because it waits on nothing, and
	 * it arms the watchdog as the game setting it did, so a second
	 * silence takes it away again. Parked until the backend takes it,
	 * because a refusal leaves no other way back: the connection holds,
	 * so the proxy believes it said it, and the next frame tries again,
	 * which is the cadence a failed slot write keeps too. With a writer
	 * thread taken means queued, and a packet the wheel refuses after
	 * that comes back with the other device settings: see settings_lost.
	 */
	if (s->spring_parked) {
		s->armed = 1;
		if (emit_autocenter(s, s->client_autocenter) == 0) {
			s->spring_parked = 0;
			if (s->verbose)
				daemon_log("the game is still here, putting "
				    "back its centring spring\n");
		}
	}

	for (i = 0; i < T150_SLOT_MAX; i++) {
		struct t150_slot *sl = &s->slots[i];

		if (!sl->used || !sl->restart_owed)
			continue;
		sl->restart_owed = 0;
		/*
		 * Except one whose own window has passed while the client was
		 * quiet. The game asked for a force of a stated length and
		 * that length is over, so putting it back would be starting
		 * something nobody asked to hear again. The effect stays
		 * loaded, like every other stop.
		 */
		if (slot_expired(sl, now_ms))
			continue;
		sl->playing = 1;
		/*
		 * Owed to the wheel again, whether or not the wheel still holds
		 * it. The comparison in flush_slot is what decides: with the
		 * same wheel the bytes match and the pass writes nothing, and
		 * with one re-acquired while the client was quiet the record
		 * was cleared and the whole set goes. Without this the replay
		 * below would send a play for parameters a scrubbed wheel does
		 * not have.
		 */
		sl->dirty = 1;
		sl->replay = 1;
		n++;
	}
	if (n == 0)
		return;

	s->replay_why = ", the game was still there";
	if (s->verbose)
		daemon_log("the game is still here, putting back "
		    "%u effect(s) the watchdog stopped\n", n);
}

/*
 * Hand an outgoing session's unpaid stops, and the spring it owed, to the one
 * taking its place.
 *
 * A stop the wheel refused is a slot it may still be rendering, and the
 * newcomer's own table knows nothing about it. A displacement threw that debt
 * away with the session holding it, so the one thing that knew the wheel might
 * still be pulling went at the moment the wheel changed hands.
 *
 * Only the debt travels. The effect itself does not: the newcomer owns the
 * slot from here and will upload its own, and what is owed is a stop rather
 * than anything to play.
 *
 * The spring the same way. The outgoing session's safe state writes -a, and a
 * refusal of it is seen as a rise in the writer's lost count, which the
 * newcomer takes as its starting point. A client connecting before the next
 * tick therefore never knew, and the wheel kept the departed game's spring.
 * Owed whether the rise was seen or not. The outgoing session's clock goes
 * across whether or not anything is owed, because a refusal can land after the
 * newcomer has taken its starting count, and a fresh clock then let a client
 * reconnecting in a loop have -a said on every connection.
 */
void
t150_session_inherit_debts(struct t150_session *to,
    const struct t150_session *from)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		if (!from->slots[i].used || !from->slots[i].stop_owed)
			continue;
		to->slots[i].used = 1;
		to->slots[i].stop_owed = 1;
	}
	/* And a stop the writer may still see refused, or has. */
	to->stops_unsure |= from->stops_unsure;
	if (from->stops_lost || from->lost != atomic_load(&from->be->lost))
		to->stops_lost = 1;
	to->next_stops_ms = from->next_stops_ms;

	if ((from->settings_lost & LOST_SPRING) ||
	    from->lost != atomic_load(&from->be->lost))
		to->settings_lost |= LOST_SPRING;
	to->next_spring_ms = from->next_spring_ms;

	/*
	 * And a dark strip: an off that did not land, or one the writer may
	 * have refused after taking it, which only the outgoing session's
	 * count can say. The newcomer then owes the off itself, and its own
	 * safe state turns the strip off as well.
	 */
	if (from->leds_off_owed || (from->leds_used &&
	    from->leds_lost != atomic_load(&from->be->leds_lost))) {
		to->leds_used = 1;
		to->leds_off_owed = 1;
	}
	to->leds_retry_ms = from->leds_retry_ms;
}

/*
 * The device settings a client inherits rather than asks for.
 *
 * The wheel keeps a device gain of its own and nothing here ever set it, so
 * every force was scaled by whatever the wheel powered up with or whatever
 * the last process left behind. DirectInput's device gain defaults to full
 * and a game that wants less says so with DIPROP_FFGAIN, so full is the
 * honest starting point: it means do not attenuate, and it leaves the
 * strength where the game's own settings put it.
 *
 * What the wheel is given is that gain scaled by -s, the person's own
 * strength, see wheel_gain: full by default, which leaves it as it is.
 *
 * It is the gain the client last asked for that goes back, not the literal
 * full scale this used to send. The proxy sends DIPROP_FFGAIN when the game
 * sets it and again only after a reconnect or an error answered to it, so
 * writing full here was the end of the driver's chosen strength: a wheel
 * re-acquired mid race put every force back to full and nothing said so. A
 * daemon restarted under a running game is the proxy's case:
 * t150_device_replay_props says the gain again at its next effect upload.
 *
 * The rotation range has no DirectInput property at all. On Windows it is
 * set in the vendor's control panel and a game merely assumes the wheel is
 * already at the number in its settings, so a game asking for 900 degrees
 * reaches nothing. -r is that control panel, and leaving it unset leaves the
 * wheel's own range alone.
 *
 * Both are sent on hello and again whenever the wheel has been re-acquired,
 * because a wheel that has been away has forgotten them, and after the writer
 * dropped a packet that may have been one of them.
 */
static void
session_apply_settings(struct t150_session *s)
{
	const struct t150_wheel *wh = s->be->wheel;
	struct t150_wire seq[T150_SEQ_MAX];
	unsigned int deg;
	size_t n;

	/*
	 * Both writes are reported rather than discarded. A tester asked why
	 * setting the range changed nothing and no log anywhere could say
	 * whether the packet had reached the wheel, been refused, or never
	 * been sent because the option was not passed. Three different faults
	 * with one silence between them is not a diagnosis anybody can make.
	 */
	if (s->be->wheel->gain == NULL) {
		/*
		 * A wheel with no gain of its own on the wire, whose forces
		 * the host mixer scales: the next pass is owed, since what it
		 * renders depends on this.
		 */
		s->mix_owed = 1;
		if (s->verbose)
			daemon_log("device gain set to %u of %u: "
			    "applied by the daemon\n", wheel_gain(s, s->gain),
			    (unsigned)T150_DI_MAX);
	} else if ((n = s->be->wheel->gain(seq, T150_SEQ_MAX,
	    wheel_gain(s, s->gain))) > 0) {
		int r = emit_seq(s, seq, n);

		if (s->verbose)
			daemon_log("device gain set to %u of %u: "
			    "%s\n", wheel_gain(s, s->gain),
			    (unsigned)T150_DI_MAX,
			    r == 0 ? "sent" : "the write failed");
	}
	/* Said when it is not full, since it is not the game's doing. */
	if (s->verbose && s->strength < (uint32_t)T150_DI_MAX)
		daemon_log("the game's gain of %u is scaled to a strength of "
		    "%u, see -s\n", s->gain, s->strength);
	/*
	 * The centring spring goes back too, but only when the client chose
	 * one: it set it once and has no reason to say it again, and a wheel
	 * that has been away has forgotten it. The -a value is not re-stated
	 * here, because the backend applies that on every acquire and the safe
	 * state restores it, so saying it again would be two packets telling
	 * the wheel what it already holds.
	 *
	 * Nor is a spring the watchdog has parked. The client is quiet, so the
	 * wheel is meant to be at -a until it speaks, and session_unpark gives
	 * the spring back then. Stating it here put it on a wheel nobody was
	 * driving until the watchdog took it again.
	 */
	if (s->client_set_autocenter && !s->spring_parked)
		(void)emit_autocenter(s, s->client_autocenter);

	if (s->range_deg == 0) {
		if (s->verbose)
			daemon_log("no rotation range given, the "
			    "wheel keeps its own. See -r\n");
		return;
	}

	/*
	 * -r is checked against every wheel the daemon may drive, because
	 * which one is attached is not known when it is read, so the one
	 * found may not take it. It is brought to the nearest number this
	 * wheel does take, and said so, rather than left out: the menu's
	 * widest row is the T150's 1080, which on a G923 or a G29 means their
	 * 900, and leaving it out left the wheel at whatever range it had
	 * while the menu showed its widest. A range a client sends is still
	 * refused when the wheel cannot take it; that one names this wheel.
	 */
	deg = s->range_deg;
	if (deg < wh->range_min)
		deg = wh->range_min;
	else if (deg > wh->range_max)
		deg = wh->range_max;
	if (deg != s->range_deg && s->verbose)
		daemon_log("a rotation range of %u degrees is outside "
		    "this wheel's %u to %u, so it is set to %u\n", s->range_deg,
		    wh->range_min, wh->range_max, deg);
	if ((n = wh->range(seq, T150_SEQ_MAX, deg)) > 0) {
		int r = emit_seq(s, seq, n);

		if (s->verbose)
			daemon_log("rotation range set to %u "
			    "degrees: %s\n", deg,
			    r == 0 ? "sent" : "the write failed");
	}
}

void
t150_session_restate(struct t150_session *s)
{
	size_t i;

	/*
	 * The gain and the range for a client that is there and talking. Not
	 * by pending, which a session that took the wheel by displacement
	 * keeps for good, and not while the client is quiet, when the gain
	 * would arm the watchdog over the safe state it left: then they wait,
	 * as a dropped packet's do, for the client's next frame.
	 */
	if (s->hello && s->clock_ms - s->last_frame_ms < T150_WATCHDOG_MS)
		session_apply_settings(s);
	else if (s->hello)
		s->settings_lost |= LOST_REST;
	/*
	 * -a, wherever it is what the wheel should hold: no client, a client
	 * that set no spring of its own, or one whose spring the watchdog has
	 * parked. Not armed: a spring is no force a game left behind.
	 */
	if (!s->hello || !s->client_set_autocenter || s->spring_parked)
		(void)emit_autocenter(s, s->autocenter);
	/*
	 * Every playing effect at the new strengths, as session_forget_wire
	 * marks them: the pass compares the bytes, so one whose strength did
	 * not move costs nothing. Not a stopped slot, which do_start flushes
	 * when it is played.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++)
		if (s->slots[i].used && s->slots[i].playing &&
		    s->slots[i].ef.kind != T150_EFFECT_NONE)
			s->slots[i].dirty = 1;
	if (host_mixer(s) && (s->hello || stops_owed(s)))
		s->mix_owed = 1;
	/* The lights at the new style, from the next revs. */
	if (!s->leds_flash)
		s->flashing = 0;
	s->leds_known = 0;
}

/* Constant-time enough for a token that is not a security boundary anyway. */
static int
token_ok(const struct t150_session *s, const uint8_t *payload, size_t len)
{
	unsigned char diff = 0;
	size_t i;

	if (len != T150_TOKEN_LEN)
		return 0;
	for (i = 0; i < T150_TOKEN_LEN; i++)
		diff |= (unsigned char)(payload[i] ^ (unsigned char)s->token[i]);

	return diff == 0;
}

static void
do_upload(struct t150_session *s, const uint8_t *payload, size_t len,
    struct t150_reply *rep)
{
	struct t150_effect ef;
	struct t150_slot *sl;
	struct t150_wire sent[3];
	uint64_t started_ms, held_ms;
	uint8_t want, was_playing, was_ramp, was_owed, was_said, iterations;
	uint8_t mix_on, replay, let_go;

	if (len < T150_PROTO_EFFECT_LEN ||
	    t150_proto_unpack_effect(payload, len, &ef) != 0) {
		reply_err(rep, T150_ERR_BAD_FRAME);
		return;
	}
	if (ef.slot >= T150_SLOT_MAX) {
		reply_err(rep, T150_ERR_BAD_SLOT);
		return;
	}

	sl = &s->slots[ef.slot];
	want = ef.kind;

	/*
	 * Downgrade rather than refuse. A game that gets DIERR_UNSUPPORTED
	 * back from CreateEffect may turn force feedback off altogether, so
	 * an approximation beats an honest no. Not said again for the
	 * updates of one that plays, or friction alone pushed all the rest out
	 * of the log.
	 */
	ef.kind = t150_effect_downgrade(want);
	if (s->verbose && ef.kind != want &&
	    !(sl->playing && sl->source_kind == want))
		daemon_log("slot %u: effect %u sent as %u\n",
		    ef.slot, want, ef.kind);

	/*
	 * Refused here, where there is a frame to answer with, rather than in
	 * an emission pass.
	 *
	 * proto.c already tells clients to expect this: an unknown kind is not
	 * a frame error, the daemon answers T150_ERR_UNSUPPORTED. Nothing sent
	 * it. The effect was stored instead, and the pass that discovered it
	 * could not be encoded had no frame left, so it set io_err and the
	 * refusal was charged to whichever later upload came next. Worse, that
	 * pass was the one release path in this file that did not go through
	 * slot_stop.
	 */
	if (!t150_effect_encodable(ef.kind)) {
		if (s->verbose)
			daemon_log("slot %u: effect %u is not one "
			    "this wheel can be given\n", ef.slot, want);
		reply_err(rep, T150_ERR_UNSUPPORTED);
		return;
	}

	scale_effect(&ef);

	/*
	 * Re-uploading a slot that is already playing must not forget that it
	 * is. A game updating a running force is the commonest thing there
	 * is, and nothing here stops the effect on the wheel, so clearing the
	 * flag would hide the slot from both the ramp slicer and the
	 * watchdog's stop loop. The wheel would then keep pushing after the
	 * game died, which is the one outcome the watchdog exists to prevent.
	 */
	was_playing = sl->used ? sl->playing : 0;
	/*
	 * Whether this slot already held a ramp, which is a different question
	 * from whether it was playing one and is the one the level below needs.
	 */
	was_ramp = sl->used && sl->source_kind == T150_EFFECT_RAMP;
	started_ms = sl->started_ms;
	iterations = sl->iterations;
	/*
	 * A stop the wheel refused is owed whatever the game does next, so it
	 * survives here too. Re-using a slot does not settle that debt: what
	 * the wheel may still be rendering is the effect that was there
	 * before. Clearing it left nothing anywhere able to stop the wheel,
	 * because the emitter's retry and every safe state both ask whether a
	 * stop is owed before they send one.
	 */
	was_owed = sl->used ? sl->stop_owed : 0;
	/*
	 * And what the log has already said about starting this slot, for the
	 * same reason those survive: a game animating a force re-uploads it
	 * and starts it again on every frame, and losing the record here would
	 * put a started line behind every one of them. A slot being loaded
	 * from empty keeps nothing, which is what lets a start refused after a
	 * reset be said again the next time that window opens.
	 */
	was_said = sl->used ? sl->start_said : 0;
	/*
	 * What the wheel already holds has to survive this, or every upload
	 * would look like the first one and the comparison in flush_slot
	 * would never match. It is the one field here that describes the
	 * wheel rather than the game's wishes.
	 */
	memcpy(sent, sl->sent, sizeof(sent));
	/*
	 * And the play state a host mixer keeps for the wheel, for the same
	 * reason: re-uploading an effect that plays changes its parameters,
	 * not whether the wheel renders it.
	 */
	mix_on = sl->mix_on;
	/* And a start the wheel is still owed, which only playing it pays. */
	replay = sl->replay;
	/* And how long this same force has been asked for: see held_ms. */
	held_ms = s->last_frame_ms;
	let_go = 0;
	if (sl->used && want == T150_EFFECT_CONSTANT &&
	    sl->source_kind == want && sl->ef.direction == ef.direction &&
	    sl->ef.u.constant.magnitude == ef.u.constant.magnitude) {
		held_ms = sl->held_ms;
		let_go = sl->let_go;
	}
	if (s->verbose && was_playing && sl->let_go && !let_go)
		daemon_log("slot %u: the game asks for another force, the "
		    "wheel has it again\n", ef.slot);

	memset(sl, 0, sizeof(*sl));
	sl->playing = was_playing;
	sl->stop_owed = was_owed;
	sl->start_said = was_said;
	sl->started_ms = started_ms;
	sl->iterations = iterations;
	memcpy(sl->sent, sent, sizeof(sl->sent));
	sl->mix_on = mix_on;
	sl->replay = replay;
	sl->held_ms = held_ms;
	sl->let_go = let_go;
	sl->source_kind = want;
	if (want == T150_EFFECT_RAMP) {
		struct t150_effect raw;

		if (t150_proto_unpack_effect(payload, len, &raw) == 0)
			sl->ramp = raw.u.ramp;
		ef.u.constant.magnitude = apply_gain(sl->ramp.start, ef.gain);
	}
	sl->ef = ef;
	sl->used = 1;
	sl->dirty = 1;

	/*
	 * A ramp already running keeps the level it has slid to.
	 *
	 * The wheel has no ramp, so the daemon walks it and this is the only
	 * place the rendered level is set from anything but the slicer.
	 * Rewinding it to the ramp's beginning is right for the upload a
	 * restart carries, and do_start does that now. It is wrong for the
	 * bare SetParameters a game makes on a force it is animating, which
	 * reaches here just the same and cannot be told apart: the slide had
	 * not restarted, so the wheel was thrown back to the start value and
	 * the slicer walked it forward again up to T150_RAMP_TICK_MS later.
	 *
	 * Measured against this file, a ramp releasing from full scale to
	 * nothing with SetParameters at 60 Hz went back UP on twenty four of
	 * its forty nine writes, to full scale every time, while the game
	 * believed it was easing the force off.
	 *
	 * The test is whether the slot already held a ramp rather than whether
	 * it was playing one. Those were the same thing until the tick began
	 * stopping an effect at its end: after that a game still animating a
	 * finished ramp, which the proxy never skips an upload for, found
	 * was_playing false and had the level thrown back to the ramp's
	 * beginning, which for a release is the full force it had spent the
	 * whole slide winding down.
	 */
	if (want == T150_EFFECT_RAMP && was_ramp)
		sl->ef.u.constant.magnitude =
		    apply_gain(ramp_level(sl, s->last_frame_ms), sl->ef.gain);

	/*
	 * What the game is actually asking for, at most once a second so a
	 * game updating at its physics rate does not drown the terminal.
	 *
	 * Nothing has ever recorded this. A wheel that hunts around dead
	 * centre and settles the moment it is touched is a force that changes
	 * sign across zero with nothing to stop it, so the deadband and the
	 * centre are the numbers worth seeing, and neither has been looked at
	 * once in this project's life.
	 */
	/* t150_session_frame stamped last_frame_ms with now on the way in. */
	if (s->verbose &&
	    s->last_frame_ms - s->last_param_log_ms >= 1000) {
		s->last_param_log_ms = s->last_frame_ms;
		switch (ef.kind) {
		case T150_EFFECT_SPRING:
		case T150_EFFECT_DAMPER:
			/*
			 * Which one, and not just "condition". A spring
			 * resists displacement from a centre and a damper
			 * resists velocity, so only one of them can produce a
			 * vibration anchored to a position. The tester
			 * reported exactly that, at dead centre and again at
			 * about 135 degrees, and this line said "condition"
			 * for both kinds and could not tell them apart.
			 *
			 * The kind after any downgrade, which is what the
			 * wheel is actually given. A game asking for friction
			 * or inertia gets a damper and says so on its own
			 * line above.
			 */
			daemon_log("slot %u %s: centre %d, "
			    "coeff %d/%d, saturation %d/%d, deadband %d\n",
			    ef.slot, kind_name(ef.kind),
			    ef.u.condition.center,
			    ef.u.condition.pos_coeff, ef.u.condition.neg_coeff,
			    ef.u.condition.pos_saturation,
			    ef.u.condition.neg_saturation,
			    ef.u.condition.deadband);
			break;
		case T150_EFFECT_CONSTANT:
			daemon_log("slot %u constant: magnitude %d, "
			    "direction %u, gain %u\n", ef.slot,
			    ef.u.constant.magnitude, ef.direction, ef.gain);
			break;
		default:
			daemon_log("slot %u effect kind %u\n",
			    ef.slot, ef.kind);
			break;
		}
	}
	/*
	 * A pass that failed stops shortening the poll timeout so it cannot
	 * spin against an absent wheel; a fresh upload is reason enough to
	 * try again promptly.
	 */
	s->emit_failed = 0;
	s->mix_failed = 0;

	/*
	 * The effect is accepted, and the tick will have it on the wheel
	 * within one emit period. That leaves nowhere for a write error to
	 * be reported except the next upload, which is where it goes: the
	 * state above is stored first, so the frame that carries the bad
	 * news is not also the frame that gets thrown away.
	 *
	 * It is reported here and on nothing else on purpose. The proxy
	 * drops its socket on any error reply to a keepalive, and comes back
	 * as a new client that has to load every effect again, which helps
	 * nobody whose wheel is unplugged.
	 */
	if (s->io_err) {
		s->io_err = 0;
		reply_err(rep, T150_ERR_DEVICE_IO);
		return;
	}

	reply_ok(rep);
}

/*
 * A start the wheel took, said the first time the answer is that one.
 *
 * do_start is a hot path: Assetto Corsa starts an already playing slot on
 * every frame, so a line per call would be several hundred a second, and a
 * wheel that has gone refuses just as many. The latch is what keeps both
 * answers to one line each, and the record moves whether or not anything is
 * being logged, because a slot's state must not depend on a command line
 * option.
 *
 * The tail is for the caller that is saying this on the game's behalf rather
 * than at its request.
 */
static void
start_taken(struct t150_session *s, uint8_t slot, const char *how)
{
	struct t150_slot *sl = &s->slots[slot];

	if (sl->start_said & T150_SAID_STARTED)
		return;
	sl->start_said |= T150_SAID_STARTED;
	if (s->verbose)
		daemon_log("slot %u %s started%s\n", slot,
		    kind_name(sl->ef.kind), how);
}

/*
 * And the other answer, with why on the end of it. Which of the two writes a
 * start takes went wrong, the parameters that have to land before it or the
 * play packet itself, is the backend's line to give: what a reader needs here
 * is that the force the game believes is running is not on the wheel.
 *
 * The reason is a tail rather than a second function because the latch is the
 * whole of the machinery and there is only one of it per slot. A refusal for a
 * slot that holds nothing cannot name a kind, which is why the kind is not in
 * the sentence.
 */
static void
start_refused(struct t150_session *s, uint8_t slot, const char *why)
{
	struct t150_slot *sl = &s->slots[slot];

	if (sl->start_said & T150_SAID_REFUSED)
		return;
	sl->start_said |= T150_SAID_REFUSED;
	if (s->verbose)
		daemon_log("slot %u could not be started: %s\n",
		    slot, why);
}

static void
do_start(struct t150_session *s, const uint8_t *payload, size_t len,
    uint64_t now_ms, struct t150_reply *rep)
{
	struct t150_slot *sl;

	if (len < 2) {
		reply_err(rep, T150_ERR_BAD_FRAME);
		return;
	}
	/*
	 * The two refusals are separated because they are opposite faults and
	 * the log used to show neither. A slot number this daemon does not
	 * have can only come from a client that is not our proxy, which sends
	 * two bytes from both of its doors, and is said once for the session
	 * because a repeat is a broken client saying the same thing again. An
	 * empty slot is the ordinary window a reset or a safe state opens
	 * under a game that does not know about it, and telling that apart
	 * from a game that never asked for a start at all is what a whole
	 * hardware report was spent on.
	 */
	if (payload[0] >= T150_SLOT_MAX) {
		if (!s->bad_slot_said) {
			s->bad_slot_said = 1;
			if (s->verbose)
				daemon_log("a start named slot %u, "
				    "which does not exist\n", payload[0]);
		}
		reply_err(rep, T150_ERR_BAD_SLOT);
		return;
	}

	sl = &s->slots[payload[0]];

	/*
	 * Latched in the slot the start named, and dropped when that slot is
	 * loaded again, because that is when the refusal stops being true. A
	 * game asking on every frame against a slot a reset emptied therefore
	 * costs one line, and the same game after the next reset costs one
	 * more.
	 *
	 * Whether the slot holds an effect, not whether it is marked used. A
	 * slot inherited from a displaced session is used with nothing in it,
	 * and a start on one of those reached flush_slot, which cannot encode
	 * a kind that was never set and returns before writing anything: the
	 * log then said the write failed when no write had been attempted,
	 * about an effect it had to call "nothing".
	 */
	if (!sl->used || sl->ef.kind == T150_EFFECT_NONE) {
		start_refused(s, payload[0], "nothing is uploaded to it");
		reply_err(rep, T150_ERR_BAD_SLOT);
		return;
	}

	/*
	 * Start is an event and goes out now, but it must not overtake the
	 * parameters it starts, so the slot is flushed first. This is also
	 * what keeps the game's own ordering: a game that uploads and starts
	 * in one burst gets both on the wheel before it hears about either.
	 *
	 * Unconditionally, not only when the slot is marked dirty. dirty says
	 * a pass is owed, and a stop clears it deliberately so that nothing
	 * follows an effect that has just stopped; nothing but an upload ever
	 * sets it again. A game that uploads, stops before the pass has run,
	 * and then starts - which is what the proxy sends whenever a game
	 * passes DIES_NODOWNLOAD - therefore had the wheel told to play
	 * parameters it had never been given.
	 *
	 * flush_slot writes nothing when the encoded bytes already match what
	 * the slot last put on the wire, so the common path costs a comparison
	 * rather than three packets.
	 *
	 * The emit deadline is deliberately not pushed here. It is one
	 * deadline for the whole session, and pushing it from a frame starves
	 * every slot the frame did not touch: a game whose physics runs faster
	 * than the emit period moves the deadline further away than its own
	 * next frame, so the pass never runs and every other slot keeps
	 * whatever the wheel was last told. Assetto Corsa at 333 Hz against a
	 * 4 ms period did exactly that, and its damper went half a second
	 * without an update while its constant force was started on every
	 * frame. Only an emission pass moves the deadline.
	 */
	/*
	 * A ramp begins again from its beginning, and this is where that
	 * happens rather than in do_upload.
	 *
	 * The daemon walks the slide, so nothing else can put the level back.
	 * do_upload used to, which served the upload a restart carries and
	 * broke every bare SetParameters on a running ramp; a start is the
	 * event that actually means begin again, and it is the one the proxy
	 * always sends before it expects the ramp from the top. The clock goes
	 * back with the level, before the flush, so the pass below writes the
	 * start value rather than one the slicer has already moved.
	 */
	if (sl->source_kind == T150_EFFECT_RAMP) {
		int32_t level = apply_gain(sl->ramp.start, sl->ef.gain);

		if (sl->ef.u.constant.magnitude != level) {
			sl->ef.u.constant.magnitude = level;
			sl->dirty = 1;
		}
		sl->started_ms = now_ms;
	}

	/* It had stopped or ended, so this is a force it asks for anew. */
	if (!sl->playing) {
		sl->held_ms = now_ms;
		sl->let_go = 0;
	}

	/*
	 * The intent is recorded before the write, not after it, which is the
	 * same rule hid_darwin.c applies to the wheel's input state and for
	 * the same reason. A start refused because the wheel is off the bus
	 * used to be forgotten entirely: the flag stayed clear, the
	 * re-acquire below had nothing to replay, and the game never asked
	 * again because from its side the effect was already running. The
	 * wheel came back with every effect loaded and stopped, and force
	 * feedback was gone for the rest of the session. Test 35's proxy log
	 * is that failure: two refused starts, then a game that carried on
	 * happily and was never told anything was wrong.
	 *
	 * And before the flush, which is a write that can be refused too: a
	 * start turned away there left no intent, and the wheel coming back
	 * had nothing to replay.
	 */
	sl->playing = 1;
	/*
	 * A start also settles any stop still owed on this slot. Both flags say
	 * the same thing, that the wheel may be rendering it, and every release
	 * path acts on either, so nothing is lost by clearing this one. Left
	 * standing it was acted on: the proxy uploads before it starts, so a
	 * game playing an effect again sends stop, upload and start in one
	 * burst, and the next emission pass stopped and released the very
	 * effect the game had just started.
	 */
	sl->stop_owed = 0;
	sl->iterations = payload[1];
	sl->started_ms = now_ms;

	/*
	 * Not on a wheel with a host mixer, where the start below is itself a
	 * pass with the parameters as they stand. A flush first would be a
	 * pass at the old start time, which for a periodic restarted mid
	 * cycle puts the old phase on the wheel for the moment before the
	 * new one.
	 */
	if (!host_mixer(s) && flush_slot(s, sl) < 0) {
		/* What did not go is still owed, and a pass sends it. */
		sl->dirty = 1;
		/* Reported here, so the next upload does not repeat it. */
		s->io_err = 0;
		start_refused(s, payload[0], "the write failed");
		reply_err(rep, T150_ERR_DEVICE_IO);
		return;
	}
	sl->dirty = 0;

	if (control(s, payload[0], 1, payload[1]) != 0) {
		start_refused(s, payload[0], "the write failed");
		reply_err(rep, T150_ERR_DEVICE_IO);
		return;
	}

	/*
	 * Said after the write rather than before it. This printed above, so a
	 * start the wheel never received still put "started" in the log, and
	 * that is the one line a report of this class leans on hardest: what a
	 * reader wants from it is whether a slot was ever started at all,
	 * because an effect uploaded and never started renders nothing and
	 * looks from here exactly like one the wheel ignores. The intent still
	 * goes down before the write, for the reason given above it. Only what
	 * the log claims has moved.
	 */
	sl->replay = 0;
	start_taken(s, payload[0], "");

	reply_ok(rep);
}

static void
do_stop(struct t150_session *s, const uint8_t *payload, size_t len, int destroy,
    struct t150_reply *rep)
{
	struct t150_slot *sl;
	uint8_t was_playing;

	if (len < 1) {
		reply_err(rep, T150_ERR_BAD_FRAME);
		return;
	}
	if (payload[0] >= T150_SLOT_MAX || !s->slots[payload[0]].used) {
		reply_err(rep, T150_ERR_BAD_SLOT);
		return;
	}

	sl = &s->slots[payload[0]];
	was_playing = sl->playing;

	/*
	 * Said after the write and saying which way it went. This announced
	 * the stop first, so a stop the wheel would not take read exactly
	 * like one that landed, and a wheel left holding a force is the worst
	 * thing this daemon can do: that is the one case where the log has to
	 * be right.
	 *
	 * The transition only, for the reason do_start says. A second stop of
	 * the same slot finds it already stopped and says nothing, which is
	 * something games do.
	 */
	if (slot_stop(s, payload[0]) != 0) {
		if (s->verbose && was_playing)
			daemon_log("slot %u %s could not be "
			    "stopped: the write failed\n", payload[0],
			    kind_name(sl->ef.kind));
		reply_err(rep, T150_ERR_DEVICE_IO);
		return;
	}

	if (s->verbose && was_playing)
		daemon_log("slot %u %s stopped\n", payload[0],
		    kind_name(sl->ef.kind));

	if (destroy)
		memset(sl, 0, sizeof(*sl));

	reply_ok(rep);
}

static void
do_setting(struct t150_session *s, uint8_t op, const uint8_t *payload,
    size_t len, struct t150_reply *rep)
{
	const struct t150_wheel *wh = s->be->wheel;
	struct t150_wire seq[T150_SEQ_MAX];
	uint32_t v, was;

	if (len < 4) {
		reply_err(rep, T150_ERR_BAD_FRAME);
		return;
	}

	v = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
	    ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);

	switch (op) {
	case T150_OP_SET_GAIN:
		if (wh->gain != NULL && emit_seq(s, seq, wh->gain(seq,
		    T150_SEQ_MAX, wheel_gain(s, v))) != 0) {
			reply_err(rep, T150_ERR_DEVICE_IO);
			return;
		}
		v = v > (uint32_t)T150_DI_MAX ? (uint32_t)T150_DI_MAX : v;
		was = s->gain;
		/*
		 * A wheel whose gain the host mixer applies hears of it only
		 * through a pass, so this pass is the write. A refused one
		 * leaves the gain as it was, exactly as a refused write on the
		 * wire does above, and the forgotten mixer states every slot
		 * at that gain when the wheel takes writes again.
		 */
		if (wh->gain == NULL && host_mixer(s)) {
			s->gain = v;
			if (mix_pass(s) != 0) {
				s->gain = was;
				reply_err(rep, T150_ERR_DEVICE_IO);
				return;
			}
		}
		/*
		 * Said, because this is the one thing a game can do that
		 * silences every force on the wheel while leaving a log that
		 * looks perfectly healthy. Gain scales everything the wheel
		 * renders, so a game that sets it to zero leaves effects
		 * uploaded, started and answered, and a wheel that does
		 * nothing. A whole hardware report was read without knowing
		 * whether that had happened.
		 *
		 * Only when it moves. A game is free to set the same gain on
		 * every frame, and the value the session already holds is what
		 * says whether this one is news.
		 */
		if (s->verbose && was != v)
			daemon_log("the game set the device gain "
			    "to %u of %u\n", v, (unsigned int)T150_DI_MAX);
		/*
		 * Remembered, because the wheel forgets it and nothing else
		 * can put it back. See session_apply_settings.
		 */
		s->gain = v;
		break;
	case T150_OP_SET_RANGE:
		/*
		 * Refused rather than approximated, which is what
		 * crossover-wheelctl and probe_intr do. -r is refused only for
		 * a number no wheel takes, and session_apply_settings brings
		 * one the wheel attached does not take to the nearest it does,
		 * since it is read before any wheel is known. This door used
		 * to take anything. t150_range_arg clamps the top and not the
		 * bottom, so a zero encoded as 40 11 00 00 and went to the
		 * wheel, and the value is remembered and re-sent on every
		 * re-acquire, so one frame could also silently cancel the -r
		 * the daemon was started with.
		 *
		 * Nothing sends this op today, which is why it went unnoticed
		 * rather than why it is harmless: the port is open to any local
		 * process and the token is not a security boundary.
		 */
		if (v < wh->range_min || v > wh->range_max) {
			if (s->verbose)
				daemon_log("a rotation range of %u "
				    "degrees is outside %u to %u and was "
				    "refused\n", v, wh->range_min,
				    wh->range_max);
			reply_err(rep, T150_ERR_BAD_FRAME);
			return;
		}
		if (emit_seq(s, seq, wh->range(seq, T150_SEQ_MAX,
		    (unsigned int)v)) != 0) {
			reply_err(rep, T150_ERR_DEVICE_IO);
			return;
		}
		/*
		 * Remembered like the two beside it, so a wheel that has been
		 * away comes back at what this client asked for rather than at
		 * whatever -r started the daemon with. Nothing sends this
		 * today, because DirectInput has no property for a rotation
		 * range, but the op exists and dropping what it carried made it
		 * the one device setting a re-acquire did not put back.
		 */
		/* Said when it moves, for the reason the gain above gives. */
		if (s->verbose && s->range_deg != (unsigned int)v)
			daemon_log("the game set the rotation "
			    "range to %u degrees\n", (unsigned int)v);
		s->range_deg = (unsigned int)v;
		break;
	case T150_OP_SET_AUTOCENTER:
		/*
		 * Zero means off, anything else is a strength and an enable.
		 * Off is the force, not the enable flag: clearing 0x04 alone
		 * leaves the wheel gripped, which is PROTOCOL.md's warning
		 * and was measured on hardware.
		 */
		if (emit_seq(s, seq, wh->autocenter(seq, T150_SEQ_MAX,
		    v)) != 0) {
			reply_err(rep, T150_ERR_DEVICE_IO);
			return;
		}
		v = v > (uint32_t)T150_DI_MAX ? (uint32_t)T150_DI_MAX : v;
		/*
		 * Said when it moves, and said the first time whatever it is,
		 * because a game taking the spring over is worth a line even
		 * when it asks for the value the daemon had already left
		 * there.
		 */
		if (s->verbose && (!s->client_set_autocenter ||
		    s->client_autocenter != v)) {
			if (v == 0)
				daemon_log("the game released the "
				    "wheel's centring spring\n");
			else
				daemon_log("the game set the "
				    "wheel's centring spring to %u of %u\n", v,
				    (unsigned int)T150_DI_MAX);
		}
		/* Remembered, so a re-acquired wheel gets it back. */
		s->client_autocenter = v;
		s->client_set_autocenter = 1;
		break;
	default:
		reply_err(rep, T150_ERR_BAD_FRAME);
		return;
	}

	reply_ok(rep);
}

/*
 * The engine's revs, for the rev lights. Answered OK on a wheel with none as
 * well: the wheel can change under a connection, and a proxy told no would
 * stop saying its revs to the one that has them. A write that fails is not
 * the game's error either, since nothing the game does depends on a light,
 * and leds_set leaves the next REVS to try again.
 */
static void
do_revs(struct t150_session *s, const uint8_t *payload, size_t len,
    struct t150_reply *rep)
{
	const struct t150_wheel *wh = s->be->wheel;
	struct t150_revs r;
	unsigned int lit;

	if (t150_proto_unpack_revs(payload, len, &r) != 0) {
		reply_err(rep, T150_ERR_BAD_FRAME);
		return;
	}
	reply_ok(rep);

	/*
	 * Said once for the session, so a report shows whether the game says
	 * its revs at all: this is the only evidence of it the daemon has.
	 */
	if (wh->leds == NULL) {
		if (s->verbose && !(s->leds_said & LEDS_SAID_NONE))
			daemon_log("the game is sending its revs, and this "
			    "wheel has no rev lights\n");
		s->leds_said |= LEDS_SAID_NONE;
		/* A wheel swapped for one without lights has no flash. */
		s->flashing = 0;
		return;
	}
	if (s->verbose && !(s->leds_said & LEDS_SAID_REVS))
		daemon_log("the game is sending its revs, lighting the "
		    "rev lights\n");
	s->leds_said |= LEDS_SAID_REVS;

	lit = t150_revs_lit(&r, wh->leds_count,
	    (enum t150_revs_style)s->leds_style);

	/*
	 * The whole strip at the redline flashes with -f, starting lit. Revs
	 * that keep arriving at the redline leave the flash where it is, and
	 * so do revs that dip below it for less than two flashes, which is an
	 * engine bouncing on its limiter; the tick ends the flash once that
	 * hold is over, with whatever the revs light then.
	 */
	if (s->leds_flash && lit == wh->leds_count && lit > 0) {
		if (!s->flashing) {
			s->flashing = 1;
			s->flash_on = 1;
			s->next_flash_ms = s->clock_ms + T150_LEDS_FLASH_MS;
		}
		s->flash_hold_ms = s->clock_ms + 2 * T150_LEDS_FLASH_MS;
		s->flash_rest = (uint8_t)lit;
		leds_set(s, s->flash_on ? lit : 0);
		return;
	}
	if (s->flashing && s->clock_ms < s->flash_hold_ms) {
		s->flash_rest = (uint8_t)lit;
		return;
	}
	s->flashing = 0;
	leds_set(s, lit);
}

static void
do_reset(struct t150_session *s, struct t150_reply *rep)
{
	unsigned int released = 0;
	size_t i;

	int failed = 0;

	/*
	 * DirectInput's reset stops and releases every effect. It says
	 * nothing about the autocenter, which the game sets separately, so
	 * unlike the watchdog this leaves it alone.
	 *
	 * Every slot is tried before anything is reported, so one refusal does
	 * not leave the rest playing, and a slot whose stop was refused keeps
	 * its record: releasing it here while the wheel still rendered it left
	 * nothing in the daemon able to stop it, and answered OK while doing
	 * so.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		if (slot_stop(s, (uint8_t)i) != 0) {
			failed = 1;
			continue;
		}
		/*
		 * Counted before the memset takes it, and only a slot that
		 * really held an effect: a slot inherited from a displaced
		 * session carries nothing but that session's unpaid stop, and
		 * calling that a released effect would report one that never
		 * existed.
		 */
		if (s->slots[i].used &&
		    s->slots[i].ef.kind != T150_EFFECT_NONE)
			released++;
		memset(&s->slots[i], 0, sizeof(s->slots[i]));
	}

	/*
	 * Said, because a reset is the one thing a game can do that empties
	 * every slot with the connection still up, and it was invisible. It
	 * opens the window in which a later start is answered with a bad slot,
	 * and a log showing neither could not tell that window from a game
	 * that never asked for a start at all.
	 *
	 * Only when it released something, which is also what keeps a game
	 * that resets often off the terminal: the second reset in a row has
	 * nothing left to take.
	 */
	if (s->verbose && released > 0)
		daemon_log("the game reset force feedback, %u "
		    "effect(s) released\n", released);

	if (failed) {
		reply_err(rep, T150_ERR_DEVICE_IO);
		return;
	}

	reply_ok(rep);
}

/*
 * DirectInput draws a line between its two commands and so must we.
 * DISFFC_RESET stops and releases; DISFFC_STOPALL stops and leaves every
 * effect downloaded, so a game that pauses with STOPALL can start the same
 * effects again afterwards. Sending both as a reset destroyed the slots and
 * the game's next Start referred to something that no longer existed.
 */
static void
do_stop_all(struct t150_session *s, struct t150_reply *rep)
{
	unsigned int were_playing = 0;
	size_t i;

	int failed = 0;

	/*
	 * Every slot, then the answer. Returning from inside the loop left
	 * every slot above the one that failed still playing, which is the
	 * opposite of what STOPALL was asked to do.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		uint8_t was_playing;

		if (!s->slots[i].used)
			continue;
		/*
		 * Read before slot_stop clears it, counted after the write is
		 * known to have landed: a stop the wheel refused leaves the
		 * slot owing one and the wheel possibly still pulling, and
		 * saying it was stopped is the lie do_stop was just taught not
		 * to tell.
		 */
		was_playing = s->slots[i].playing;
		if (slot_stop(s, (uint8_t)i) != 0) {
			failed = 1;
			continue;
		}
		were_playing += was_playing;
	}

	/*
	 * Said separately from the reset above, because the two commands are
	 * different and the whole of this function is that difference: the
	 * effects stay downloaded here. This is also what the proxy sends for
	 * a pause and for actuators off, so it is the line that explains a
	 * wheel that went quiet without the game losing anything.
	 *
	 * Only when something was playing, which is what keeps a game sitting
	 * on a paused menu quiet: the second one stops nothing.
	 */
	if (s->verbose && were_playing > 0)
		daemon_log("the game stopped every effect, %u of "
		    "them playing\n", were_playing);

	if (failed) {
		reply_err(rep, T150_ERR_DEVICE_IO);
		return;
	}

	reply_ok(rep);
}

int
t150_session_frame(struct t150_session *s, uint8_t op, const uint8_t *payload,
    size_t len, uint64_t now_ms, struct t150_reply *rep)
{
	struct t150_wire seq[T150_SEQ_MAX];

	s->last_frame_ms = now_ms;
	s->clock_ms = now_ms;

	/*
	 * Before the frame is looked at, so that whatever the game asks for
	 * here wins: a stop, a reset or a stop-everything arriving now is the
	 * game's own intent and goes down over the intent restored below.
	 * Only for a client that has proved its token, because a process that
	 * merely opened the port has no forces to be given back, and not for
	 * one saying goodbye, which would be given its spring only to have the
	 * safe state take it straight back.
	 */
	if (s->hello && op != T150_OP_BYE)
		session_unpark(s, now_ms);

	if (op == T150_OP_HELLO) {
		if (!token_ok(s, payload, len)) {
			if (s->verbose)
				daemon_log("port %u offered the "
				    "wrong token\n", s->peer_port);
			reply_err(rep, T150_ERR_BAD_TOKEN);
			return 0;
		}
		s->hello = 1;
		if (s->verbose)
			daemon_log("port %u said hello, the wheel "
			    "is its own now\n", s->peer_port);
		/*
		 * Open the wheel's input. The firmware renders no effect at
		 * all until something does, which is what cost this project
		 * eleven sessions, and nothing on macOS opens it on our
		 * behalf. RESEARCH.md A28.
		 */
		if (s->be->wheel->input != NULL)
			(void)emit_seq(s, seq, s->be->wheel->input(seq,
			    T150_SEQ_MAX, 1));
		s->input_open = 1;
		if (s->pending)
			s->settings_owed = 1;
		else
			session_apply_settings(s);
		reply_ok(rep);
		return 0;
	}

	if (!s->hello) {
		reply_err(rep, T150_ERR_BAD_TOKEN);
		return 0;
	}

	/*
	 * Nor the revs, which any process in the bottle can read and say: a
	 * launcher holding the wheel while the game publishes them must not
	 * keep the game from taking it. See T150_OP_REVS.
	 */
	if (op != T150_OP_KEEPALIVE && op != T150_OP_BYE &&
	    op != T150_OP_REVS) {
		s->used = 1;
		s->last_use_ms = now_ms;
	}

	switch (op) {
	case T150_OP_BYE:
		t150_session_panic(s, "client said goodbye");
		s->hello = 0;
		reply_ok(rep);
		return -1;
	case T150_OP_EFFECT_UPLOAD:
		do_upload(s, payload, len, rep);
		break;
	case T150_OP_EFFECT_START:
		do_start(s, payload, len, now_ms, rep);
		break;
	case T150_OP_EFFECT_STOP:
		do_stop(s, payload, len, 0, rep);
		break;
	case T150_OP_EFFECT_DESTROY:
		do_stop(s, payload, len, 1, rep);
		break;
	case T150_OP_SET_GAIN:
	case T150_OP_SET_AUTOCENTER:
	case T150_OP_SET_RANGE:
		do_setting(s, op, payload, len, rep);
		break;
	case T150_OP_RESET:
		do_reset(s, rep);
		break;
	case T150_OP_STOP_ALL:
		do_stop_all(s, rep);
		break;
	case T150_OP_KEEPALIVE:
		reply_ok(rep);
		break;
	case T150_OP_REVS:
		do_revs(s, payload, len, rep);
		break;
	default:
		reply_err(rep, T150_ERR_UNSUPPORTED);
		break;
	}

	return 0;
}

int
t150_session_in_use(const struct t150_session *s, uint64_t now_ms)
{
	return s->hello && s->used &&
	    now_ms - s->last_use_ms < T150_IN_USE_MS;
}

void
t150_session_refuse(struct t150_session *s, unsigned holder_port,
    struct t150_reply *rep)
{
	if (s->verbose)
		daemon_log("port %u asked for the wheel while port "
		    "%u is using it, turned away\n", s->peer_port,
		    holder_port);
	reply_err(rep, T150_ERR_DEVICE_SEIZED);
}

/*
 * Where a ramp is on its slide right now. Held at the start value before it
 * begins and at the end value after, so a ramp that outlives its duration
 * does not wrap round to the beginning.
 */
static int32_t
ramp_level(const struct t150_slot *sl, uint64_t now_ms)
{
	uint64_t elapsed, total;
	int64_t span;

	if (sl->ef.duration == T150_DURATION_INFINITE || sl->ef.duration == 0)
		return sl->ramp.start;

	total = sl->ef.duration / 1000;
	if (total == 0)
		return sl->ramp.end;

	/*
	 * Inside the window slot_expired describes: the slide begins when the
	 * start delay is over, and every iteration is a slide of its own.
	 */
	elapsed = now_ms - sl->started_ms;
	if (elapsed < sl->ef.start_delay / 1000)
		return sl->ramp.start;
	elapsed -= sl->ef.start_delay / 1000;
	if (slot_expired(sl, now_ms))
		return sl->ramp.end;
	elapsed %= total;

	span = (int64_t)sl->ramp.end - sl->ramp.start;

	return (int32_t)(sl->ramp.start + (span * (int64_t)elapsed) / (int64_t)total);
}

/*
 * Whether a slot's own duration has already run out.
 *
 * Three things ask. The tick stops an effect whose time is up: one too long
 * for the length field of a commit is sent as endless, so nothing else ends
 * that. session_unpark puts back no force that would have ended by now. And
 * the re-play in the emitter: a play packet restarts the wheel's own countdown, and a ramp is slid by the daemon right up to its end, so the last
 * recompute lands at or just after the moment the wheel was going to stop.
 * Re-playing there held the force for another whole duration.
 */
static int
slot_expired(const struct t150_slot *sl, uint64_t now_ms)
{
	/*
	 * Everything the wheel was told, not the duration alone.
	 *
	 * The commit carries a start delay and the play packet carries an
	 * iteration count, so the window the wheel renders in begins at
	 * started_ms + start_delay and lasts iterations durations. This
	 * measured one duration from the start, which cost nothing while the
	 * only reader was the re-play guard: being early there merely skipped
	 * a re-play. It stopped being free when the tick began stopping a slot
	 * on this answer. A game asking for a three second delay had its
	 * effect stopped two seconds before the wheel would have begun it, and
	 * one asking for three iterations had two of them cut off.
	 */
	return now_ms - sl->started_ms >=
	    t150_effect_span_ms(&sl->ef, sl->iterations);
}

/*
 * Whether the T150 is about to run out of passes of an effect that repeats
 * until it is stopped. Its play packet counts T150_FF_LOOP_MAX of them and
 * has no value for endless, so such an effect fell silent after those.
 *
 * Asked for in time for a client whose only frames are its keepalives, but not
 * before half of the passes are through, or an effect of a millisecond or two
 * would be played again on every tick.
 */
static int
passes_run_out(const struct t150_session *s, const struct t150_slot *sl,
    uint64_t now_ms)
{
	uint64_t el = now_ms - sl->started_ms;
	uint64_t delay = sl->ef.start_delay / 1000;
	uint64_t all = (uint64_t)T150_FF_LOOP_MAX * (sl->ef.duration / 1000);

	/* None to run out of: a duration of 0, or one that is over at once. */
	if (host_mixer(s) || sl->iterations != T150_ITERATIONS_INFINITE ||
	    sl->ef.duration == T150_DURATION_INFINITE || all == 0)
		return 0;

	return el >= delay + all / 2 && el + T150_REPEAT_EARLY_MS >=
	    delay + all;
}

/* Forget what the wheel was believed to hold, and mean to teach it again. */
static void
session_forget_wheel(struct t150_session *s)
{
	size_t i;

	/*
	 * A host mixer's record goes too, and so does the play state it keeps,
	 * because the scrub stopped every slot on the wheel: what the T150
	 * forgets in its firmware this forgets here, and the replay puts back
	 * what the game had playing, in the pass that states every slot again;
	 * only a condition goes in a pass later, once its slot is known to be
	 * stopped. Only for a client that is here, or a stop still owed: once
	 * the client has gone the session has nothing left to say, and the
	 * scrub has already left the wheel quiet.
	 */
	if (host_mixer(s)) {
		t150_mix_forget(&s->mix);
		for (i = 0; i < T150_SLOT_MAX; i++)
			s->slots[i].mix_on = 0;
		if (s->hello || stops_owed(s))
			s->mix_owed = 1;
	}

	/* What a wheel that has been away shows is not known. */
	s->leds_known = 0;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		memset(s->slots[i].sent, 0, sizeof(s->slots[i].sent));
		/*
		 * And what the log has said about starting the slot, because
		 * it was said about a wheel that is no longer there. The
		 * replay has to be able to say the force came back.
		 */
		s->slots[i].start_said = 0;
		/*
		 * Only a slot that holds something to teach. A slot inherited
		 * from a displaced session carries nothing but that session's
		 * unpaid stop, and marking it dirty is read by session_emit as
		 * "the game has put a new effect here", which is what keeps it
		 * from releasing the slot once the stop is paid. The pass then
		 * cannot encode a kind that was never set, and the write error
		 * that follows is answered to the next EFFECT_UPLOAD, which had
		 * succeeded.
		 *
		 * And not one the watchdog parked either. That slot is stopped
		 * as far as the wheel is concerned, and slot_stop says why a
		 * pass must not write parameters to a stopped slot: no wheel
		 * has ever been given one, and a wheel re-acquired while nobody
		 * is driving is exactly where that question would be asked with
		 * somebody holding it. session_unpark dirties it instead, so
		 * the teaching happens when the game is there to want it.
		 */
		if (s->slots[i].used && !s->slots[i].restart_owed &&
		    s->slots[i].ef.kind != T150_EFFECT_NONE)
			s->slots[i].dirty = 1;
	}
}

/*
 * A packet the backend took and then dropped means the wheel is not holding
 * what this session believes, for some slot it cannot name.
 *
 * Not the same as a re-acquire, and it took a review to see the difference.
 * A re-acquire scrubs the wheel, so every loaded slot has to be taught again;
 * a dropped packet leaves the wheel exactly as it was minus one write. Sending
 * it through session_forget_wheel therefore re-dirtied slots a stop had
 * deliberately un-dirtied, and the next pass wrote effect parameters to a slot
 * that had just been stopped - which slot_stop's own comment rules out, since
 * no wheel has ever been given one and a pass firing just after a stop asks
 * that question of a wheel somebody is holding.
 *
 * So only the record of what the wheel holds goes. A slot that is playing is
 * marked for teaching again, because nothing else will; one that is not is
 * left alone, and do_start flushes it unconditionally when the game plays it.
 */
static void
session_forget_wire(struct t150_session *s)
{
	size_t i;

	/* The mixer states every slot again; nothing was scrubbed. */
	if (host_mixer(s)) {
		t150_mix_forget(&s->mix);
		if (s->hello || stops_owed(s))
			s->mix_owed = 1;
	}

	for (i = 0; i < T150_SLOT_MAX; i++) {
		memset(s->slots[i].sent, 0, sizeof(s->slots[i].sent));
		if (s->slots[i].used && s->slots[i].playing &&
		    s->slots[i].ef.kind != T150_EFFECT_NONE)
			s->slots[i].dirty = 1;
	}
}

/*
 * Every effect the game has playing is owed its start again, and why. A start
 * the wheel is already playing costs one packet.
 */
static void
owe_replay(struct t150_session *s, const char *why)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		if (s->slots[i].used && s->slots[i].playing)
			s->slots[i].replay = 1;
	}
	s->replay_why = why;
}

/*
 * A packet the backend dropped. Nothing here can say which, so what this can
 * do is stop believing the wheel holds what it was told, and owe the error to
 * the next upload the way a synchronous refusal does.
 */
static void
session_notice_lost(struct t150_session *s)
{
	if (s->lost == atomic_load(&s->be->lost))
		return;

	s->lost = atomic_load(&s->be->lost);
	session_forget_wire(s);
	/* A stop may have been it: see owe_lost_stops. */
	s->stops_lost = s->stops_unsure != 0;
	/* And the device settings, below the watchdog. */
	s->settings_lost = LOST_SPRING | LOST_REST;
	/*
	 * And the starts, because the packet that went missing may have been
	 * one: a play is answered 0 at queue time like any other, so the game
	 * believes its effect is running and will never ask again. Re-teaching
	 * the parameters alone would leave the wheel loaded and silent. A
	 * start it is already playing costs one packet, which is what every
	 * re-acquire and the emitter's own re-play both already spend.
	 */
	owe_replay(s, ", a packet went missing");
	s->io_err = 1;
}

/*
 * Put back what the game asked for, after the wheel has been away.
 *
 * The parameters are re-taught by the pass, because forgetting the wire
 * state marks every used slot dirty. A start is not a parameter and no pass
 * will send one, so this does, for exactly the slots the game had asked to
 * play. It deliberately did not, once, on the reasoning that a wheel which
 * begins pushing by itself after a replug is not an improvement. That
 * reasoning was wrong in the case that actually happens: the game believes
 * its effect is still running, so it never starts it again, and the choice
 * is not between a quiet wheel and a pushing one but between force feedback
 * that comes back and force feedback that is gone until the game restarts.
 *
 * The order matters. The parameters have to be on the wheel before it is
 * told to play them, so this runs right after the emission pass rather than
 * with the invalidation above, and takes the slots that pass left clean. A
 * slot whose emission failed stays dirty and is skipped, so a wheel that is
 * still going away is not told to play anything.
 *
 * What is owed is only cleared once the wheel has taken the start. It carries
 * the one piece of knowledge nothing else holds, that the game believes an
 * effect is running which the wheel no longer has, and clearing it before the
 * write threw that away on the first refusal.
 */
static void
session_replay_starts(struct t150_session *s)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		struct t150_slot *sl = &s->slots[i];

		if (!sl->used || !sl->replay || sl->dirty)
			continue;
		/*
		 * Said after the write, like do_start's own line and for the
		 * same reason: this announced the start and then threw the
		 * answer away, so a replay the wheel refused was reported as
		 * a force that had come back. It is also the one line here
		 * whose repeat rate is set by the tick rather than by the
		 * game, because what brings us here is cleared only once the
		 * wheel has taken the start, so it goes through the same
		 * latch as the rest.
		 */
		if (control(s, (uint8_t)i, 1, sl->iterations) != 0) {
			start_refused(s, (uint8_t)i, "the write failed");
			continue;
		}
		sl->replay = 0;
		start_taken(s, (uint8_t)i,
		    s->replay_why != NULL ? s->replay_why : "");
	}
}

/*
 * Whether a pass may run ahead of its deadline.
 *
 * T150_EMIT_MS is a floor on how often the wheel is written to, and it was
 * put there when every write was a synchronous IOKit call on the thread the
 * game was waiting for: pacing the daemon was the only thing keeping a game's
 * frame out of a burst of USB transfers. A backend with a writer thread paces
 * itself instead, and says so by answering this, so the floor buys nothing
 * while that thread has no backlog and costs up to a whole period of
 * latency on a force the wheel could take right now.
 *
 * It reasserts itself the moment the writer falls behind, which is the case
 * the floor was really for: a queue with anything in it is a wheel already
 * taking packets as fast as it can, and a pass built now would only be
 * coalesced into one already waiting.
 *
 * A pass that failed is never brought forward. The deadline is what stops a
 * wheel that has gone turning the retry into a spin, and emit_failed is how
 * session_emit says that happened.
 *
 * Off unless -E asks for it. It was the default from 0.2.2 to 0.2.5 and
 * is not now: it is the only change to how this daemon drives the wheel in
 * about thirty releases, and force feedback began stopping mid session in the
 * release that introduced it, with the wheel found back at its boot identity.
 * Nothing proves the two are connected, and nobody has ever felt this help
 * either, so the suspicion is not worth carrying by default. RESEARCH.md A51.
 */
static int
emit_now(const struct t150_session *s)
{
	return s->early_pass && !s->emit_failed && s->be->idle != NULL &&
	    s->be->idle(s->be->priv);
}

static int
slots_dirty(const struct t150_session *s)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++) {
		if (s->slots[i].used && s->slots[i].dirty)
			return 1;
	}

	return 0;
}

/*
 * Write out what changed, newest slot state only, at most T150_EMIT_SLOTS
 * slots and not before the deadline, which is T150_EMIT_MS after the last
 * pass and which emit_now above may bring forward. Resumes where the previous
 * pass stopped so a storm on the low slots cannot starve the high ones.
 */
static void
session_emit(struct t150_session *s, uint64_t now_ms)
{
	size_t i, done = 0;

	s->emit_failed = 0;

	/*
	 * A stop the wheel would not take comes first, and on the emitter's
	 * cadence rather than every tick, so a wheel that has gone does not
	 * turn this into a spin. Nothing else retries one: the watchdog only
	 * fires when the client has gone quiet, and a game that carries on
	 * talking would keep it silent for as long as it ran.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		struct t150_slot *owing = &s->slots[i];
		int reloaded;

		if (!owing->used || !owing->stop_owed)
			continue;
		/*
		 * Whether the game has put a new effect in this slot since the
		 * stop was refused. The stop still has to go, because it is the
		 * effect before it that the wheel may be rendering, but
		 * slot_stop clears the flag that says the new parameters are
		 * owed to the wheel, and they still are.
		 */
		reloaded = owing->dirty;
		if (slot_stop(s, (uint8_t)i) != 0) {
			s->emit_failed = 1;
			continue;
		}
		/*
		 * The slot is left exactly as a stop that landed at once would
		 * have left it, which for a plain stop means loaded and ready
		 * to be started again. Releasing it here made a refused write
		 * the difference between a stop and a destroy: the game's next
		 * start, if it trusted the effect to still be downloaded, was
		 * answered with a slot that no longer existed. Whoever wanted
		 * the slot gone releases it on its own path, and a safe state
		 * clears anything left behind.
		 *
		 * Except a slot that holds no effect, which is what a debt
		 * inherited from a displaced session is: there is nothing in it
		 * to keep once the stop it existed for has gone. Left behind,
		 * the next re-acquire marks it dirty like any other used slot,
		 * the pass cannot encode a kind that was never set, and the
		 * write error that follows is answered to the next upload,
		 * which had succeeded.
		 */
		if (reloaded)
			owing->dirty = 1;
		else if (owing->ef.kind == T150_EFFECT_NONE)
			memset(owing, 0, sizeof(*owing));
	}

	for (i = 0; i < T150_SLOT_MAX && done < T150_EMIT_SLOTS; i++) {
		size_t k = (s->next_slot + i) % T150_SLOT_MAX;
		struct t150_slot *sl = &s->slots[k];
		int r;

		if (!sl->used || !sl->dirty)
			continue;

		done++;
		if ((r = flush_slot(s, sl)) >= 0) {
			sl->dirty = 0;
			/*
			 * A constant force whose level has just moved is
			 * played again, because that is what the wheel is
			 * given by the driver that works. Thrustmaster's
			 * DirectInput capture,
			 * tmp/oldffb/directX_constforce.pcapng, pairs 24 of
			 * its 25 bare updates with 41 xx 41 01 immediately
			 * after, and the tester felt the difference when this
			 * daemon sent the update alone: the force was there
			 * and worse. Its control panel captures for a spring
			 * and a sine pair none at all, so this is deliberately
			 * limited to the constant, which is also the only
			 * shape any capture here shows being modulated.
			 *
			 * Only after a bare update. A full upload ends in its
			 * own commit and the game's own start follows it.
			 */
			if (r == 1 && sl->playing &&
			    sl->ef.kind == T150_EFFECT_CONSTANT &&
			    !slot_expired(sl, now_ms))
				(void)control(s, (uint8_t)k, 1,
				    sl->iterations > 0 ? sl->iterations : 1);
			continue;
		}

		s->io_err = 1;
		if (r == -1) {
			/*
			 * A write that failed may succeed next time, so the
			 * slot stays dirty. What must not happen is a retry
			 * every four milliseconds against a wheel that is not
			 * there, so this stops the deadline shortening the
			 * poll timeout: the retry rides on the next frame or
			 * the next watchdog wake instead, and the client's
			 * keepalive makes that at most 150 ms away.
			 */
			s->emit_failed = 1;
			continue;
		}

		/*
		 * An effect this build cannot encode will not encode next
		 * time either, so the slot goes rather than being retried for
		 * the life of the session. If it was playing then something
		 * on the wheel is still running and only the stop ends it.
		 *
		 * Through slot_stop, like every other release in this file.
		 * Open-coding it threw away the one answer that matters: a
		 * refused stop left the slot forgotten while the wheel went on
		 * rendering it, which is the failure slot_stop exists to
		 * prevent. A refusal keeps the debt now, and clearing the kind
		 * is what lets the retry loop release the slot once the stop
		 * lands, since nothing here is worth keeping.
		 *
		 * do_upload refuses an unencodable kind at the door, so this
		 * is defence rather than a path anything reaches today.
		 */
		if (slot_stop(s, (uint8_t)k) == 0) {
			memset(sl, 0, sizeof(*sl));
		} else {
			sl->ef.kind = T150_EFFECT_NONE;
			sl->source_kind = T150_EFFECT_NONE;
		}
	}

	s->next_slot = (uint8_t)((s->next_slot + i) % T150_SLOT_MAX);
	s->next_emit_ms = now_ms + T150_EMIT_MS;
}

/* Whether a constant has been at full strength for as long as it may be. */
static int
stuck_at_full(const struct t150_slot *sl, uint64_t now_ms)
{
	int32_t m = sl->ef.u.constant.magnitude;

	return sl->source_kind == T150_EFFECT_CONSTANT && !sl->let_go &&
	    (m >= T150_DI_MAX || m <= -T150_DI_MAX) &&
	    now_ms - sl->held_ms >= T150_FULL_FORCE_MS;
}

unsigned int
t150_session_tick(struct t150_session *s, uint64_t now_ms)
{
	unsigned int next = T150_WATCHDOG_MS;
	uint64_t quiet;
	size_t i;
	uint64_t at;
	int sliding = 0, stated = 0, reacquired = 0;

	s->clock_ms = now_ms;

	/*
	 * The backend re-acquires the wheel on its own account, and acquiring
	 * scrubs every slot, so from that moment what this session believes
	 * the wheel holds is a lie. Forget it and let the pass below teach
	 * the wheel again, and then replay the starts: see
	 * session_replay_starts for why a wheel that begins pushing again
	 * after a replug is the outcome to want rather than the one to avoid.
	 */
	if (s->epoch != s->be->epoch || s->wheel != s->be->wheel) {
		s->epoch = s->be->epoch;
		s->wheel = s->be->wheel;
		session_forget_wheel(s);
		owe_replay(s, ", the wheel had been away");
		/*
		 * A wheel that has been away has forgotten its gain and its
		 * rotation range as well as its effects, and only a session
		 * that said hello is owed them back.
		 */
		if (s->hello)
			session_apply_settings(s);
		reacquired = 1;
	}

	session_notice_lost(s);
	if (s->stops_lost && now_ms >= s->next_stops_ms)
		owe_lost_stops(s);

	/*
	 * A lights packet the backend dropped, which is only that: what the
	 * strip shows is no longer known, and nothing else is touched. A
	 * client that has lit the strip itself puts it right with its revs,
	 * which an off owed and written on its behalf does not count as. Any
	 * other session owes an off, and so does that one when dark is the
	 * last it was told: that may be the watchdog's, and a client gone
	 * quiet sends no revs: with no client the off may be what was
	 * lost, and a client that has lit nothing may be seeing the refusal
	 * of the off the session before it sent on the way out, which lands
	 * after the handover that would have carried it.
	 */
	if (s->leds_lost != atomic_load(&s->be->leds_lost)) {
		s->leds_lost = atomic_load(&s->be->leds_lost);
		s->leds_known = 0;
		s->leds_retry_ms = now_ms + T150_LEDS_RETRY_MS;
		if (!(s->hello && s->leds_lit_here) || s->leds_lit == 0) {
			s->leds_used = 1;
			s->leds_off_owed = 1;
		}
		if (s->verbose && !(s->leds_said & LEDS_SAID_REFUSED))
			daemon_log("the wheel refused its rev lights\n");
		s->leds_said |= LEDS_SAID_REFUSED;
	}
	if (s->leds_off_owed)
		leds_set(s, 0);

	/*
	 * The flash's next half, for a client still there on a wheel with
	 * lights, or its end once the revs have been below the redline for
	 * the whole hold.
	 */
	if (s->flashing && (!s->hello || s->be->wheel->leds == NULL))
		s->flashing = 0;
	if (s->flashing && s->flash_rest != s->be->wheel->leds_count &&
	    now_ms >= s->flash_hold_ms) {
		s->flashing = 0;
		leds_set(s, s->flash_rest);
	} else if (s->flashing && now_ms >= s->next_flash_ms) {
		s->flash_on = !s->flash_on;
		s->next_flash_ms = now_ms + T150_LEDS_FLASH_MS;
		leds_set(s, s->flash_on ? s->be->wheel->leds_count : 0);
	}

	/*
	 * What a displacing client's hello could not say yet: it proved its
	 * token before the incumbent had been made safe, so its settings
	 * waited for the caller to do that.
	 */
	if (s->settings_owed) {
		s->settings_owed = 0;
		session_apply_settings(s);
		stated = 1;
	}
	/*
	 * What was just stated needs no restating for an earlier loss. A
	 * re-acquire covers the spring too, since the backend writes -a when
	 * it takes the wheel; the owed settings do not, since they never
	 * state -a.
	 */
	if (reacquired)
		s->settings_lost = 0;
	else if (stated)
		s->settings_lost &= ~LOST_REST;

	/*
	 * The watchdog is evaluated before any writing this call does, which
	 * is the honest order: the client's silence is measured against the
	 * last frame, not against however long the wheel took afterwards.
	 */
	if (s->hello && s->armed) {
		quiet = now_ms - s->last_frame_ms;
		if (quiet >= T150_WATCHDOG_MS) {
			char why[48];

			/*
			 * With the silence it measured in it. Nothing in this
			 * log is timestamped, so this is the only duration
			 * anywhere in it, and it was computed and thrown
			 * away: a game that hitched for half a second and a
			 * game that stopped dead for five printed the same
			 * line. The first is a frame that ran long and the
			 * second is a client or a socket that went, and a
			 * report cannot tell them apart without this.
			 */
			(void)snprintf(why, sizeof(why),
			    "no frame for %llu ms",
			    (unsigned long long)quiet);
			session_watchdog(s, why);
			return T150_WATCHDOG_MS;
		}
		if (next > T150_WATCHDOG_MS - (unsigned int)quiet)
			next = T150_WATCHDOG_MS - (unsigned int)quiet;
	}

	/*
	 * The device settings, when the writer dropped a packet that may have
	 * been one: the gain, the range or a spring, each answered 0 at queue
	 * time and none with a record to compare or a pass to send it again,
	 * so a gain the wheel refused stayed wrong for the rest of the
	 * session. The spring is -a whenever no client's own is in force,
	 * which repairs a refused -a as well; a parked one is
	 * session_unpark's.
	 *
	 * The gain and the range wait while a client is quiet, because the
	 * gain would arm the watchdog over the safe state it has just left;
	 * the client's next frame brings them round. The spring does not
	 * wait, since it arms nothing, and a quiet client whose spring the
	 * watchdog parked is owed -a: otherwise a refused -a left the game's
	 * spring on a wheel nobody was driving. At most once a watchdog
	 * period, so a wheel refusing everything is not sent the settings,
	 * and the log not told of them, on every frame.
	 */
	if (s->settings_lost) {
		int idle = s->hello &&
		    now_ms - s->last_frame_ms >= T150_WATCHDOG_MS;

		if ((s->settings_lost & LOST_REST) && !idle &&
		    now_ms >= s->next_restate_ms) {
			s->settings_lost &= ~LOST_REST;
			if (s->hello) {
				session_apply_settings(s);
				s->next_restate_ms = now_ms + T150_WATCHDOG_MS;
			}
		}
		if ((s->settings_lost & LOST_SPRING) &&
		    now_ms >= s->next_spring_ms) {
			s->settings_lost &= ~LOST_SPRING;
			if (!s->hello || !s->client_set_autocenter ||
			    (idle && s->spring_parked)) {
				(void)emit_autocenter(s, s->autocenter);
				s->next_spring_ms = now_ms + T150_WATCHDOG_MS;
			}
		}
	}

	/*
	 * An effect whose own duration has run out is stopped here rather than
	 * left to the wheel.
	 *
	 * The wheel is given a length in its commit and does end the effect
	 * by itself, unless it is longer than the 65.535 seconds that fit
	 * there: it is sent as endless then, and has no other end than this.
	 * What makes this a job for the others too is the re-play in the
	 * emitter below: a play packet is understood to restart that
	 * countdown, so an effect re-played while its level moved ends one
	 * whole duration after the last re-play rather than after its own
	 * start. Measured against this file, a one second ramp had its last
	 * re-play at 980 ms, carrying full scale, which would hold the wheel
	 * there until 1980.
	 *
	 * Ending it when the game asked is right whether or not a play restarts
	 * anything. If it does, this is what stops the force on time. If it does
	 * not, the wheel stopped by itself already and this is a stop for a slot
	 * that is no longer playing, which costs one packet and changes nothing.
	 * RESEARCH.md has never measured which of the two is true, and this is
	 * the answer that does not need it.
	 *
	 * Stopped rather than released, like every other stop: the effect stays
	 * downloaded and the game may start it again.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		struct t150_slot *sl = &s->slots[i];

		if (!sl->used || !sl->playing)
			continue;
		if (passes_run_out(s, sl, now_ms) &&
		    control(s, (uint8_t)i, 1, sl->iterations) == 0)
			sl->started_ms = now_ms;
		/*
		 * It goes on playing, with no strength, so the force the game
		 * asks for next is felt at once.
		 */
		if (stuck_at_full(sl, now_ms)) {
			sl->let_go = 1;
			sl->dirty = 1;
			if (s->verbose)
				daemon_log("slot %u constant: full force for "
				    "%u seconds without a change, letting go "
				    "of the wheel until the game asks for "
				    "another\n", (unsigned)i,
				    T150_FULL_FORCE_MS / 1000);
		}
		if (!slot_expired(sl, now_ms))
			continue;
		if (s->verbose)
			daemon_log("slot %u %s reached the end of "
			    "its duration\n", (unsigned)i, kind_name(sl->ef.kind));
		(void)slot_stop(s, (uint8_t)i);
	}

	/*
	 * A ramp is not a wheel effect, so the daemon walks it: recompute
	 * where it has slid to and leave that in the slot. Whether it is
	 * worth a packet is the emitter's question, and its answer is better
	 * than the one this used to give itself, which compared DirectInput
	 * magnitudes and so re-sent levels that encode to the same byte.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		struct t150_slot *sl = &s->slots[i];
		int32_t level;

		/* A host mixer renders the slide itself. */
		if (!sl->used || !sl->playing ||
		    sl->source_kind != T150_EFFECT_RAMP || host_mixer(s))
			continue;

		sliding = 1;
		if (now_ms < s->next_ramp_ms)
			continue;

		level = apply_gain(ramp_level(sl, now_ms), sl->ef.gain);
		if (level != sl->ef.u.constant.magnitude) {
			sl->ef.u.constant.magnitude = level;
			sl->dirty = 1;
		}
	}
	if (sliding && now_ms >= s->next_ramp_ms)
		s->next_ramp_ms = now_ms + T150_RAMP_TICK_MS;

	if ((slots_dirty(s) || stops_owed(s)) &&
	    (now_ms >= s->next_emit_ms || emit_now(s)))
		session_emit(s, now_ms);

	session_replay_starts(s);

	/*
	 * A host mixer passes again when what it last rendered goes stale, or
	 * when a pass is owed, such as for a gain, a forgotten wheel or work
	 * the last pass left, and never sooner than T150_MIX_PERIOD_MS after
	 * the one before. A pass that failed is retried when the
	 * session next wakes for any other reason, never sooner, for the
	 * reason emit_failed gives: a wheel that is not there must not turn
	 * this into a spin. Its error goes to the next upload like the
	 * emitter's.
	 */
	if (host_mixer(s) && (s->mix_owed || now_ms >= s->mix_due_ms) &&
	    now_ms >= s->next_mix_ms && mix_pass(s) != 0)
		s->io_err = 1;

	/*
	 * The timeout is the soonest thing that has to happen. Work that is
	 * only pending does not shorten it, which is what keeps an idle
	 * daemon sleeping until the watchdog rather than waking to find
	 * nothing to do.
	 */
	if (sliding && s->next_ramp_ms > now_ms &&
	    next > (unsigned int)(s->next_ramp_ms - now_ms))
		next = (unsigned int)(s->next_ramp_ms - now_ms);
	if ((slots_dirty(s) || stops_owed(s)) && !s->emit_failed &&
	    s->next_emit_ms > now_ms &&
	    next > (unsigned int)(s->next_emit_ms - now_ms))
		next = (unsigned int)(s->next_emit_ms - now_ms);
	/*
	 * An effect of a stated length is stopped above, so its end is a
	 * deadline as well. Without it a stop waited for whatever woke the
	 * daemon next, which for a game that had gone quiet was its proxy's
	 * keepalive, and the last level was held that much longer.
	 */
	for (i = 0; i < T150_SLOT_MAX; i++) {
		const struct t150_slot *sl = &s->slots[i];

		if (!sl->used || !sl->playing)
			continue;
		at = t150_effect_span_ms(&sl->ef, sl->iterations);
		if (at == UINT64_MAX)
			continue;
		at += sl->started_ms;
		if (at > now_ms && next > at - now_ms)
			next = (unsigned int)(at - now_ms);
	}
	if (s->stops_lost && s->next_stops_ms > now_ms &&
	    next > (unsigned int)(s->next_stops_ms - now_ms))
		next = (unsigned int)(s->next_stops_ms - now_ms);
	if (s->flashing && s->next_flash_ms > now_ms &&
	    next > (unsigned int)(s->next_flash_ms - now_ms))
		next = (unsigned int)(s->next_flash_ms - now_ms);
	/* An owed off is tried again when its wait is over. */
	if (s->leds_off_owed && s->leds_retry_ms > now_ms &&
	    next > (unsigned int)(s->leds_retry_ms - now_ms))
		next = (unsigned int)(s->leds_retry_ms - now_ms);
	/*
	 * The mixer's next change, but never before its period is up, and not
	 * at all after a failed pass.
	 */
	at = s->mix_owed ? s->next_mix_ms : s->mix_due_ms;
	if (host_mixer(s) && at != UINT64_MAX && !s->mix_failed) {
		if (at < s->next_mix_ms)
			at = s->next_mix_ms;
		if (at > now_ms && next > at - now_ms)
			next = (unsigned int)(at - now_ms);
	}

	return next;
}
