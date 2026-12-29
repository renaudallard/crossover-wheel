/*
 * t150d.h - internals of the force feedback daemon.
 *
 * The session is deliberately free of sockets and of clocks: it is handed a
 * frame and the current time, and it hands back a reply. That is what lets
 * tests/daemon_check.c drive every rule in it, including the watchdog,
 * without a socket, without a wheel and without waiting for real time to
 * pass.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150D_H
#define T150D_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "t150/effect.h"
#include "t150/proto.h"

#include "mixer.h"
#include "wire.h"

struct t150_wheel;

/*
 * Where the packets go. The daemon owns one of these; on macOS it writes to
 * the wheel, and with -n or anywhere else to a log, so the whole stack can be
 * exercised without hardware.
 */
struct t150_backend {
	const char	*name;
	/*
	 * What the packets mean: the wheel this backend drives, see struct
	 * t150_wheel below. Set by every constructor, and the session reads
	 * its setup packets from here, so a backend and its session can never
	 * disagree about which wheel is on the other end.
	 */
	const struct t150_wheel *wheel;
	int		(*write)(void *priv, const uint8_t *buf, size_t len);
	void		(*close)(void *priv);
	void		 *priv;
	/*
	 * Bumped every time the backend re-acquires the wheel. Acquiring
	 * scrubs every slot and the session has no other way to learn that,
	 * so this is what tells it to forget what it believes the wheel
	 * holds. Without it a wheel unplugged and replugged mid-race stays
	 * empty for the rest of the session, silently, because the session
	 * would go on suppressing an upload it thinks the wheel already has.
	 *
	 * Atomic because with -w the writer thread bumps it while the poll
	 * thread reads it.
	 */
	atomic_uint	 epoch;
	/*
	 * How many packets the backend took and then could not put on the
	 * wheel. Monotonic, and read the way epoch is: the session keeps its
	 * own copy and reconciles when the two differ.
	 *
	 * A backend that writes on the caller's thread never moves this,
	 * because it answers about the packet it was given and there is
	 * nothing to carry. One with a writer answers before the wheel has
	 * the packet, so a refusal it meets afterwards belongs to a packet
	 * already reported as taken, and this is the only honest way to say
	 * so: a count nobody can consume, rather than a flag whose first
	 * reader takes it from every other.
	 */
	atomic_uint	 lost;
	/*
	 * The same count for the rev lights alone, which a refusal moves in
	 * place of lost. A light is not a force: counted in lost, a strip the
	 * wheel refused had the session re-teach every slot, replay every
	 * start and answer the game's next upload with an error, while the
	 * revs asked for it again fifty times a second.
	 */
	atomic_uint	 leds_lost;
	/*
	 * What to leave the wheel's own centring spring at on every acquire,
	 * -a, 0 to 10000. Zero, the default, releases it, which is what a game
	 * wants: its own forces do the centring and the firmware's spring only
	 * fights them. A game that sends no forces at all wants the opposite,
	 * and has no way to ask for it, so a person does. Atomic because -c's
	 * reload changes it on the daemon's thread while the writer acquires.
	 */
	atomic_uint	 autocenter;
	/*
	 * Called from the daemon's loop whether or not anything is being
	 * written, so a backend that has lost its device can look for it
	 * again on its own clock. Without it the only thing that ever
	 * triggered a rescan was a write, and after a safe state there are no
	 * writes: the session has cleared every slot, so nothing is dirty and
	 * the tick emits nothing. A wheel replugged into that silence would
	 * never be found however long it sat there. Optional; the logging
	 * backend has nothing to look for.
	 */
	void		(*tick)(void *priv, uint64_t now_ms);
	/*
	 * Whether the backend has a backlog: whether a packet handed over now
	 * would go behind others still waiting rather than out next.
	 *
	 * Not whether the wheel is idle, which is a different question and not
	 * the useful one. The writer takes a packet off its queue before it
	 * writes it, so a transfer in flight leaves the queue empty and this
	 * answers yes, and that is right: the pass that answer allows builds
	 * the next packet while the wheel takes the current one, and it lands
	 * at the front of an empty queue rather than behind anything.
	 *
	 * Only a backend with a writer thread can answer at all, because it is
	 * the only one that takes a packet and returns before the wheel has
	 * it, and so the only one with a queue of its own to be empty. One
	 * that writes on the calling thread leaves this NULL, so that a NULL
	 * hook is the whole test: an early pass there would put a game's frame
	 * behind a USB transfer, which is the cost the writer exists to
	 * remove.
	 */
	int		(*idle)(void *priv);
	/*
	 * Wait until everything handed over has been tried on the wheel.
	 * Returns 0 when the queue emptied, -1 when it did not.
	 *
	 * Only that. Whether any of it was refused is the lost count above,
	 * which the caller brackets its own writes with: a hook that answered
	 * both questions had to consume something to answer the second, and
	 * anything it consumed was taken from somebody else.
	 *
	 * This exists because a backend with a writer thread answers a write
	 * the moment the bytes are copied, so a 0 from it means queued and not
	 * delivered. Every rule in session.c is written against the other
	 * meaning: slot_stop records a refused stop from the answer it gets,
	 * and the safe state forgets a slot only when its stop returned 0. A
	 * stop that was merely queued and then refused therefore let the safe
	 * state erase a slot the wheel was still rendering, with armed cleared
	 * so the watchdog would never look at it again.
	 *
	 * Only the safe state calls this. It is off the hot path, it is the one
	 * place where knowing beats being quick, and it is the path whose
	 * failure leaves a force on somebody's hands. A backend that writes on
	 * the caller's thread already tells the truth and leaves this NULL.
	 */
	int		(*drain)(void *priv);
};

/*
 * The logging backend, which drives nothing and records every packet the
 * given wheel would have been sent.
 */
int	t150_backend_fake(struct t150_backend *be,
	    const struct t150_wheel *wheel, FILE *fp);

#ifdef __APPLE__
/*
 * The real one. Writes to the wheel with IOHIDDeviceSetReport and a
 * non-seizing open, so CrossOver keeps reading it throughout. gap_ms
 * optionally pauses between packets, see hid_darwin.c for why that is off by
 * default. Succeeds even when no wheel is attached yet, and picks one up
 * when it appears: the first of wheels, in that order, found on the bus,
 * and a different one if the wheel is swapped. be->wheel follows it, and
 * the re-acquire that a swap is tells the session to start again.
 */
int	t150_backend_hid(struct t150_backend *be,
	    const struct t150_wheel *const *wheels, size_t nwheels,
	    unsigned int gap_ms, int verbose, int threaded,
	    uint32_t autocenter);
#endif

/*
 * A ramp is not in the wheel's protocol, so it is sent as a constant that
 * the daemon re-computes as it slides. This is how often it does that, and
 * it is a recompute rather than a write: what the recompute changes is the
 * slot's desired state, and the emitter below decides whether that is worth
 * a packet.
 */
#define T150_RAMP_TICK_MS	20u

/*
 * The shortest gap between two emission passes, measured from the end of the
 * last one. This is a floor on the interval and not a timer: a tick with
 * nothing to send arms nothing and sleeps until the watchdog, so an idle
 * daemon still wakes twice a second rather than 250 times.
 *
 * A game updating one effect faster than this has its updates coalesced to
 * the newest, which is what it would have wanted: the wheel holds one value
 * per slot, so an intermediate value was superseded before it could have
 * been felt. Assetto Corsa's physics runs at 333 Hz, one update every three
 * milliseconds, so while this floor is the interval about every other update
 * is superseded and the wheel sees roughly 250 Hz of a signal whose own
 * bandwidth is lower again. With a writer that is keeping up it is not the
 * interval and nothing is superseded, which is the paragraph at the end.
 *
 * Four milliseconds rather than the two a 500 Hz emitter would use, because
 * nothing here has ever measured what packet rate this wheel sustains and
 * every hardware run on record was paced slower. Raise it when a measurement
 * says it can be raised, and expect the argument for raising it to be a
 * driver who can feel the difference rather than a number that looks better.
 *
 * A backend with a writer thread paces itself, so a pass can run ahead of this
 * whenever that thread has no backlog: see the idle callback above and
 * emit_now in session.c. That is off unless -E asks for it, and it was the
 * default for four releases, 0.2.2 to 0.2.5.
 *
 * It went back to being off because it is the only change to how this daemon
 * drives the wheel in about thirty releases, and force feedback started
 * stopping mid session in the release that introduced it, with the wheel found
 * back at its boot identity. That is what a device does when it resets itself.
 * Nothing proves the two are connected and the measurement to settle it has
 * not been made, but the early pass has never been shown to help anybody
 * either, so it is not worth carrying that suspicion by default. RESEARCH.md
 * A51.
 */
#define T150_EMIT_MS		4u

/*
 * The most slots one pass will write. Sixteen dirty slots at three packets
 * each is a burst long enough to matter, and the pass resumes where it left
 * off, so this bounds a pass without starving anything.
 */
#define T150_EMIT_SLOTS		4u

/*
 * What the -v log has already said about starting a slot. Two bits rather than
 * one flag, because a start has two answers and each is worth exactly one
 * line: a wheel that has gone says it could not start, the wheel that comes
 * back says it did, and a wheel alternating between the two at frame rate says
 * each of them once and then nothing at all.
 */
#define T150_SAID_STARTED	0x01u
#define T150_SAID_REFUSED	0x02u

/*
 * The longest sequence a wheel operation below returns, which is the T150's
 * scrub: one stop for each of its sixteen slots.
 */
#define T150_SEQ_MAX		16u

/*
 * What the daemon knows about a wheel outside the effect path: who it is on
 * the bus, how it leaves boot mode, and the packets for everything it is told
 * that is not an effect.
 *
 * The effect path is not here, and that is deliberate rather than unfinished.
 * flush_slot's three packet upload, the ramp slicer and the write queue's
 * merge rule are all the T150's own: it is given an effect once, into a slot
 * the daemon chose, and renders it itself. Neither Logitech G923 edition
 * works that way. One renders only a constant and three conditions and needs
 * the host to compute every other force every two milliseconds, and the
 * other picks the slot itself and says which in a reply this daemon has
 * never read. An interface written around the T150's upload would fit
 * neither, so a second wheel brings its own effect path. RESEARCH.md G3
 * and G4. What is here is which of the two paths the session takes.
 *
 * Every operation fills out with the packets to write, in order, and returns
 * how many. 0 means it could not, because max was too small or a packet would
 * not encode, and nothing in out is to be sent. A caller that needs the
 * packets treats 0 as a failed write, which is what an encoder returning 0
 * meant before this existed.
 *
 * input and gain may be NULL, for a wheel that has no such packet at all:
 * then there is nothing to send, which is not a failure.
 */
struct t150_wheel {
	uint16_t	 vid;
	uint16_t	 pid;		/* the identity that is driven */
	/*
	 * Where it comes up, and how it is switched out. A boot_pid of 0 means
	 * the wheel comes up ready and nothing is switched. Otherwise, with a
	 * boot_report_len of 0, the switch is the Thrustmaster vendor request
	 * t150_boot_switch sends, carrying boot_switch; with one, it is
	 * boot_report_count output reports of boot_report_len bytes each, one
	 * after the other in boot_report, numbered boot_report_id or 0 for
	 * unnumbered, sent through IOHID.
	 */
	uint16_t	 boot_pid;
	uint16_t	 boot_switch;
	uint8_t		 boot_report_id;
	uint8_t		 boot_report_len;
	uint8_t		 boot_report_count;
	uint8_t		 boot_report[T150_PKT_MAX - 1];
	/*
	 * Whether a device at boot_pid is this wheel, from its release number,
	 * for a boot id other wheels share. NULL takes any device there.
	 */
	int		(*boot_ident)(unsigned int release);
	/*
	 * The report id every packet goes out under, 0 for unnumbered. The
	 * T150 is 0 although its descriptor declares 0x0A, because 0 is what
	 * it was measured to take (RESEARCH.md A19). A numbered report goes
	 * out with the id at the front of the buffer as well.
	 */
	uint8_t		 out_report_id;
	/*
	 * The length a shorter packet is padded to with zeros, 0 for none,
	 * at most T150_PKT_MAX. The T150 is sent its packets unpadded, as it
	 * was measured to take them. A wheel whose output report is longer
	 * than its commands is sent the whole report, as the Linux HID layer
	 * sends it.
	 */
	uint8_t		 out_report_len;
	/*
	 * The rotation range it takes, lock to lock in degrees. Everything that
	 * sets one refuses a number outside these rather than clamping it.
	 */
	unsigned int	 range_min;
	unsigned int	 range_max;
	/*
	 * Whether the wheel renders only a constant and three conditions, so
	 * that the session keeps each slot's play state itself and has
	 * mixer.c put the sum on the wheel, rather than uploading effects for
	 * the wheel to render the way the T150 is given them. The writer
	 * thread's queue merges such a wheel's packets by a rule of their
	 * own: see t150_wq_push.
	 */
	uint8_t		 host_mixer;
	/* Stop everything an inherited wheel may still be rendering. */
	size_t		(*scrub)(struct t150_wire *out, size_t max);
	/* The centring spring, 0 to 10000, where 0 releases it. */
	size_t		(*autocenter)(struct t150_wire *out, size_t max,
			    uint32_t force);
	/* Open or close the wheel's input, see t150_enc_input_open. NULL ok. */
	size_t		(*input)(struct t150_wire *out, size_t max,
			    int open);
	/* The device gain, 0 to 10000. NULL for one the host applies. */
	size_t		(*gain)(struct t150_wire *out, size_t max,
			    uint32_t gain);
	/* The rotation range, already checked against the two bounds above. */
	size_t		(*range)(struct t150_wire *out, size_t max,
			    unsigned int degrees);
	/*
	 * The rev lights: how many there are, and the packets that light the
	 * first lit of them and leave the rest dark. NULL and 0 for a wheel
	 * with none. RESEARCH.md G16.
	 */
	unsigned int	 leds_count;
	size_t		(*leds)(struct t150_wire *out, size_t max,
			    unsigned int lit);
};

/*
 * The families of effect -F sets a strength for, as Thrustmaster's control
 * panel groups them: a ramp is a constant, every periodic shape one, and
 * friction and inertia go with the damper, which is what both wheels render
 * for them.
 */
enum t150_fx_family {
	T150_FX_CONSTANT = 0,
	T150_FX_PERIODIC,
	T150_FX_SPRING,
	T150_FX_DAMPER,
	T150_FX_FAMILIES
};

/* The daemon's name, which it signs every line it logs with. */
#define T150_DAEMON_NAME	"crossover-wheeld"

/* A line to standard error, after the daemon's name. log.c. */
void	daemon_log(const char *fmt, ...)
	    __attribute__((format(printf, 1, 2)));

/* The wheels there are. main.c lists them for the backend to choose from. */
extern const struct t150_wheel t150_wheel_t150;
extern const struct t150_wheel t150_wheel_g923;
extern const struct t150_wheel t150_wheel_g29;

/* The classic Logitech wheels' scrub, centring spring, range and lights. */
size_t	t150_classic_scrub(struct t150_wire *out, size_t max);
size_t	t150_classic_autocenter(struct t150_wire *out, size_t max,
	    uint32_t force);
size_t	t150_classic_range(struct t150_wire *out, size_t max,
	    unsigned int degrees);
size_t	t150_classic_leds(struct t150_wire *out, size_t max, unsigned int lit);

/* The classic wheels' rev lights, five of them. */
#define T150_CLASSIC_LEDS	5u

/*
 * Their command, an extended one. The write queue merges it and the writer
 * counts its refusals apart, so both have to know it when they see it.
 */
#define T150_CLASSIC_EXT	0xf8u
#define T150_CLASSIC_EXT_LEDS	0x12u

static inline int
t150_classic_is_leds(const uint8_t *buf, size_t len)
{
	return len >= 2 && buf[0] == T150_CLASSIC_EXT &&
	    buf[1] == T150_CLASSIC_EXT_LEDS;
}

/*
 * After the wheel refuses its rev lights, how long before they are written
 * again, so a wheel that refuses them all is not asked at the rate of the
 * revs.
 */
#define T150_LEDS_RETRY_MS	1000u

/*
 * How long before a T150 has played all the passes one play packet asks for
 * an endless effect is played again. Longer than the proxy's keepalive.
 */
#define T150_REPEAT_EARLY_MS	200u

/*
 * How far apart the stops a wheel may have refused are sent again, so a wheel
 * that refuses every packet is not sent sixteen of them on every tick.
 */
#define T150_STOP_RETRY_MS	100u

/*
 * How long a constant force may stay at full strength without a change before
 * the wheel is let go of. A game can get stuck asking for one, and nothing else
 * ends it while the game runs: see RESEARCH.md A53. In a log of some five and a
 * half hours of driving a full force that was not stuck lasted 6 seconds at
 * most.
 */
#define T150_FULL_FORCE_MS	15000u

/*
 * With -f, how long the full strip stays on and then off while the revs are
 * at the redline: five flashes a second, a choice made here.
 */
#define T150_LEDS_FLASH_MS	100u

struct t150_slot {
	uint8_t			used;
	/*
	 * What the game wants, and only that. It is cleared by a stop whether
	 * or not the stop reached the wheel, because a refused stop is still a
	 * stop the game asked for: leaving it set had the re-acquire replay
	 * start the very force the game had asked to be rid of.
	 */
	uint8_t			playing;
	/*
	 * And what the wheel may still be doing about it. A stop the wheel
	 * refused leaves this behind so the slot survives to be stopped again,
	 * rather than being forgotten by a memset while the wheel pulls.
	 */
	uint8_t			stop_owed;
	/*
	 * And the other direction: the watchdog stopped this while the game
	 * still wanted it playing.
	 *
	 * A stop the game asked for clears playing, because that is the game's
	 * own intent going down. The watchdog's stop is not the game's. It is
	 * the daemon guessing that the game has gone, and a frame arriving
	 * afterwards proves the guess wrong, so the intent is kept here rather
	 * than erased and the next frame from that client puts it back.
	 *
	 * Kept here rather than in playing, which the ramp slicer and the
	 * emitter's re-play both read. Left there, a parked ramp would go on
	 * sliding, dirty itself, and be re-played with no client anywhere,
	 * which is the force the watchdog had just taken off the wheel.
	 */
	uint8_t			restart_owed;
	/*
	 * The game has this playing and the wheel has to be told so again,
	 * once it holds the parameters. By slot, because a game that updates
	 * many effects always has some slot waiting for a pass, and starts
	 * that waited for the last of them went out late or never.
	 */
	uint8_t			replay;
	uint8_t			source_kind;	/* what the game asked for */
	uint8_t			iterations;
	uint8_t			dirty;		/* desired state is not on the wheel */
	/*
	 * Which of the two answers above the log has already given for this
	 * slot. It cannot be read off playing, which is what it used to be:
	 * playing is what the game wants and do_start records it before the
	 * write on purpose, so a start the wheel refused left it standing and
	 * the start that finally landed said nothing at all.
	 *
	 * A stop reopens it, and so does a slot being loaded from empty,
	 * because either makes the next start a new event. A re-upload of a
	 * slot that is already loaded does not, because a game animating a
	 * force re-uploads it and starts it again on every frame and losing it
	 * there would put three hundred lines a second into a report. The
	 * wheel going away reopens it too, since what was said was said about
	 * a wheel that is no longer there.
	 */
	uint8_t			start_said;
	/*
	 * Since when a constant has asked for the force it asks for now, and
	 * whether the wheel was let go of because that was full strength for
	 * T150_FULL_FORCE_MS. Any other force begins again, and so does a start
	 * once the game has stopped it or its own duration has: a jolt played
	 * for each crash is not one long force. An upload or a start that
	 * repeats it while it plays does not, since a game that is stuck goes
	 * on sending both, and neither does a replug or a stall the watchdog
	 * stopped it for.
	 */
	uint8_t			let_go;
	uint64_t		held_ms;
	uint64_t		started_ms;
	struct t150_ramp	ramp;		/* kept for the slicing */
	struct t150_effect	ef;		/* downgraded, as desired */
	struct t150_wire	sent[3];	/* first, update and commit as sent */
	/*
	 * On a wheel with a host mixer, whether the mixer renders this slot:
	 * its play state, which the T150 keeps in its firmware and such a
	 * wheel does not have. control() moves it for every stop and start,
	 * so each means the same on both wheels, and a re-acquire clears it
	 * the way the scrub clears the T150's. Like sent[], it describes the
	 * wheel rather than the game.
	 */
	uint8_t			mix_on;
};

struct t150_session {
	struct t150_backend	*be;
	struct t150_slot	 slots[T150_SLOT_MAX];
	uint64_t		 last_frame_ms;
	uint64_t		 next_emit_ms;	/* no emission pass before this */
	uint64_t		 next_ramp_ms;	/* no ramp recompute before this */
	uint64_t		 last_param_log_ms;	/* -v effect parameters, rate limited */
	unsigned int		 epoch;		/* the backend epoch we believe */
	/*
	 * And the wheel this session last built its packets for. A wheel
	 * that changes is a wheel that has been away, whether or not the
	 * epoch has moved with it yet.
	 */
	const struct t150_wheel	*wheel;
	unsigned int		 lost;		/* and its dropped packet count */
	int			 hello;
	/*
	 * A connection that is only proving its token, because someone else
	 * holds the wheel. Such a session states its device settings on the
	 * tick after it is promoted rather than inside the hello itself: the
	 * newcomer proves the token before the incumbent has been made safe,
	 * so writing them there told the wheel to render at the newcomer's
	 * strength while the outgoing client's forces were still playing. The
	 * input open stays in the hello, deliberately, because the promoted
	 * session needs the wheel listening from the moment it takes over.
	 */
	uint8_t			 pending;
	uint8_t			 settings_owed;
	/*
	 * A packet the writer dropped may have been a device setting, which
	 * has no record to compare and no pass to send it again, so they are
	 * stated again, in two parts: the spring at once, the gain and range
	 * not while a client is quiet, when the gain would arm the watchdog
	 * over its own safe state. Each part no more often than once a
	 * watchdog period, against a wheel that refuses everything, and
	 * each on its own clock, so a spring said while the client was quiet
	 * does not hold back the gain when it speaks again.
	 */
	uint8_t			 settings_lost;
	uint64_t		 next_restate_ms;
	uint64_t		 next_spring_ms;
	int			 armed;		/* the wheel may be holding a force */
	int			 input_open;	/* the wheel's input is open on our account */
	int			 verbose;
	unsigned int		 range_deg;	/* 0 leaves the wheel's own */
	/*
	 * The device gain the client last asked for, in DirectInput's 0 to
	 * 10000. Full until it says otherwise, which is DirectInput's own
	 * default and the honest starting point. Remembered because the wheel
	 * forgets it and this is the only thing that can put it back while
	 * the client stays connected: the proxy says DIPROP_FFGAIN again only
	 * after a reconnect.
	 */
	uint32_t		 gain;
	/*
	 * And -s, the person's own strength over it, in the same 0 to 10000:
	 * what the wheel is given is the game's gain scaled by this, so a
	 * game that sets its own strength keeps it in proportion. Full by
	 * default, which leaves the game's gain as it is.
	 */
	uint32_t		 strength;
	/*
	 * -F, a strength per family of effect, in the same 0 to 10000, folded
	 * into each effect's own gain when it is uploaded.
	 */
	uint32_t		 fx_strength[T150_FX_FAMILIES];
	/* -l, how the rev lights fill: a bar or shift lights. */
	uint8_t			 leds_style;
	/*
	 * -f, flash the full strip at the redline, and whether it is flashing
	 * now, which half of the flash it is in and when that half ends. The
	 * tick drives it, since the revs only come when they change.
	 */
	uint8_t			 leds_flash;
	uint8_t			 flashing;
	uint8_t			 flash_on;
	uint64_t		 next_flash_ms;
	/*
	 * And how long it goes on flashing through revs below the redline,
	 * with what it shows once it stops: an engine on its limiter dips
	 * below the redline and back faster than a flash, and stopping on
	 * every dip restarted the flash lit each time, so it never went dark.
	 */
	uint64_t		 flash_hold_ms;
	uint8_t			 flash_rest;
	/*
	 * The centring spring, in the same 0 to 10000.
	 *
	 * These are two different questions and so they are two fields.
	 * autocenter is what -a asked for: what a person wants the wheel to
	 * feel like when no game is driving it, which is where every safe
	 * state leaves it. Zero is limp, is the default, and is what a game
	 * sending its own forces wants.
	 *
	 * client_autocenter is what the game asked for while it drives, and is
	 * what a re-acquired wheel is given back, because the wheel forgets it
	 * and the client has no reason to say it twice.
	 *
	 * spring_parked says the watchdog put -a over a spring the client had
	 * set, which a client that turns out to be there is given back. See
	 * session_unpark.
	 */
	uint32_t		 autocenter;
	uint32_t		 client_autocenter;
	int			 client_set_autocenter;
	int			 spring_parked;
	int			 always_triple;	/* -t: re-send the set on any change */
	int			 early_pass;	/* -E: may emit ahead of the floor */
	uint8_t			 next_slot;	/* where the next pass resumes */
	uint8_t			 io_err;	/* a write failed, owed to the next upload */
	/*
	 * Which slots were last stopped by a packet a writer has taken and the
	 * wheel may still refuse, a bit each. A stop like that is answered 0
	 * when it is queued, so a slot owes nothing for it, and the count that
	 * says a packet was refused does not say which. Kept beside the slots
	 * rather than in them, because the game may destroy the effect before
	 * the wheel has answered. A start clears its slot's bit, and a safe
	 * state whose stops all landed clears every one.
	 *
	 * stops_lost says a packet was refused since, so all of those stops
	 * are owed again, though no sooner than next_stops_ms, against a wheel
	 * that refuses everything.
	 */
	uint16_t		 stops_unsure;
	uint8_t			 stops_lost;
	uint64_t		 next_stops_ms;
	/*
	 * Why a slot's replay is owed, as the tail of the line it prints. Three
	 * different things ask for one and the log said "the wheel had been
	 * away" for all of them, which is true of exactly one: a dropped
	 * packet leaves the wheel where it was, and a client coming back after
	 * the watchdog has not lost a wheel at all.
	 */
	const char		*replay_why;
	uint8_t			 emit_failed;	/* last pass failed, do not spin on it */
	/*
	 * The host mixer, on a wheel that has one: what it believes the
	 * wheel's four slots hold, when it may next run, when what it last
	 * rendered next changes by itself, whether a pass is owed whatever
	 * plays, and whether the last one failed, which like emit_failed
	 * stops the tick waking early to retry against a wheel that is not
	 * there.
	 */
	struct t150_mix		 mix;
	uint64_t		 next_mix_ms;
	uint64_t		 mix_due_ms;	/* the last pass goes stale */
	uint8_t			 mix_owed;
	uint8_t			 mix_failed;
	/*
	 * The latest time the session has been handed, by a frame or a tick.
	 * The mixer needs one wherever a stop or a start is written, and
	 * control() is reached from paths that have no time of their own.
	 */
	uint64_t		 clock_ms;
	/*
	 * A start frame that named a slot this daemon does not have, said once
	 * for the session. Our own proxy cannot send one, so a second is a
	 * broken client repeating itself rather than news.
	 */
	uint8_t			 bad_slot_said;
	/*
	 * When the client last sent something other than a keepalive, a
	 * goodbye or its revs, which is what decides whether a newcomer may take the wheel from it. See
	 * T150_IN_USE_MS.
	 */
	uint8_t			 used;
	uint64_t		 last_use_ms;
	/*
	 * The rev lights: how many the wheel was last told to show, whether
	 * that is still what it shows, whether this session ever lit one, and
	 * what the log has said about them. Like a slot's sent[], leds_known
	 * describes the wheel, so a re-acquire or a dropped lights packet
	 * clears it and the next REVS is written whatever it says. leds_used
	 * is what the safe state turns them off for: a session that never lit
	 * one owes the wheel nothing. An off that has not landed is owed, and
	 * the tick tries it again, since no client is left to send revs; a
	 * refusal holds every write of them back until leds_retry_ms.
	 * leds_lost is the backend's count of refused lights, as lost is of
	 * everything else.
	 */
	uint8_t			 leds_lit;
	uint8_t			 leds_known;
	uint8_t			 leds_used;
	uint8_t			 leds_lit_here;	/* this client lit the strip */
	uint8_t			 leds_said;
	uint8_t			 leds_off_owed;
	unsigned int		 leds_lost;
	uint64_t		 leds_retry_ms;
	unsigned		 peer_port;	/* which connection this is, for the log */
	char			 token[T150_TOKEN_LEN + 1];
};

struct t150_reply {
	uint8_t	op;
	uint8_t	payload[8];
	size_t	len;
};

void	t150_session_init(struct t150_session *s, struct t150_backend *be,
	    const char *token);

/*
 * Handle one frame. Always produces a reply, because an error a game can
 * read is better than a hangup it cannot. Returns -1 only when the session
 * should be torn down afterwards, which today means BYE.
 */
int	t150_session_frame(struct t150_session *s, uint8_t op,
	    const uint8_t *payload, size_t len, uint64_t now_ms,
	    struct t150_reply *rep);

/*
 * Reconcile against the backend, fire the watchdog if the client has gone
 * quiet, slide any running ramp into its slot's desired state, and put on the
 * wheel whatever changed since the last pass. This is the only place effect
 * parameters reach the wheel: a frame sets what is wanted and this decides
 * when it goes.
 *
 * Returns how many milliseconds may pass before it needs calling again, which
 * is the watchdog remainder whenever there is nothing to send.
 */
unsigned int t150_session_tick(struct t150_session *s, uint64_t now_ms);

/*
 * Stop every effect and set the centring spring to what -a asked for, limp
 * without one. For a client that says goodbye and one that is displaced: the
 * watchdog, a client gone and the way out have entry points of their own.
 */
void	t150_session_panic(struct t150_session *s, const char *why);

/*
 * The settings the session was configured with have changed under it, by
 * -c's reload: put them on the wheel now rather than at the next hello. The
 * gain and the range for a client that is there, the spring the wheel holds
 * when no client's own is in force, every playing effect at its family's new
 * strength, and the rev lights at their new style.
 */
void	t150_session_restate(struct t150_session *s);

/*
 * Carry the stops a displaced session could not get to the wheel, and a
 * spring and a dark strip it owed, over to the session replacing it, so the one thing that
 * knows the wheel may still be pulling does not go with the connection that
 * learned it.
 */
void	t150_session_inherit_debts(struct t150_session *to,
	    const struct t150_session *from);

/*
 * Whether a client is using the wheel: it has proved its token and sent
 * something other than a keepalive, a goodbye or its revs within
 * T150_IN_USE_MS.
 */
int	t150_session_in_use(const struct t150_session *s, uint64_t now_ms);

/*
 * Answer a newcomer's HELLO with T150_ERR_DEVICE_SEIZED, because the client
 * on holder_port is using the wheel. Writes nothing to the wheel.
 */
void	t150_session_refuse(struct t150_session *s, unsigned holder_port,
	    struct t150_reply *rep);

/*
 * The client has gone for good rather than gone quiet: make the wheel safe
 * and let the session go. The wheel's input stays open, because the daemon
 * still holds the wheel and the firmware rests both pedals at maximum while
 * no input is open, which would leave the next game calibrating them pressed.
 *
 * Both of these do nothing for a session that never reached the wheel, which
 * is any connection that did not get past hello. Undoing what such a client
 * did means sending nothing, and any local process can open the port.
 */
void	t150_session_end(struct t150_session *s, const char *why);

/*
 * The same release, for the daemon on its way out rather than for a client.
 * Unconditional: the backend opens the wheel's input on its own account too,
 * so leaving is the one moment to say the safe state outright.
 */
void	t150_session_shutdown(struct t150_session *s, const char *why);

#endif /* T150D_H */
