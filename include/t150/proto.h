/*
 * proto.h - wire protocol between the in-bottle proxy DLL and the daemon.
 *
 * The DLL runs inside CrossOver, the daemon runs on macOS, so the transport
 * is TCP on 127.0.0.1. The daemon binds an ephemeral port and writes the
 * port plus a per-run token to
 *
 *   ~/Library/Application Support/t150ffb/endpoint
 *
 * which the DLL reads through Wine's Z: mapping. The token is there so that
 * any other local process cannot drive the motors just by guessing a port;
 * it is not a security boundary against a process running as the same user,
 * and the daemon's watchdog is what actually bounds the damage.
 *
 * Framing is one fixed header followed by a payload. Every field is
 * little-endian and every struct in this header is an in-memory form only:
 * structs are never written to a socket directly, because their padding is
 * implementation defined. t150_proto_pack_* and t150_proto_unpack_* own the
 * byte layout.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_PROTO_H
#define T150_PROTO_H

#include <stddef.h>
#include <stdint.h>

#include "t150/effect.h"
#include "t150/revs.h"

#define T150_PROTO_MAGIC	0x54313530u	/* "T150" */
#define T150_PROTO_VERSION	1u

/* Header is magic:4 version:1 op:1 length:2, all little-endian. */
#define T150_PROTO_HDR_LEN	8u
#define T150_PROTO_MAX_PAYLOAD	256u

#define T150_TOKEN_LEN		32u

/*
 * Operations, with the exact payload each one carries. The version travels
 * in the header, so HELLO does not repeat it.
 *
 *   HELLO           32   the token, as ASCII hex
 *   BYE              0
 *   EFFECT_UPLOAD   59   see the effect layout below
 *   EFFECT_START     2   slot, iterations (T150_ITERATIONS_INFINITE)
 *   EFFECT_STOP      1   slot
 *   EFFECT_DESTROY   1   slot
 *   SET_GAIN         4   uint32
 *   SET_AUTOCENTER   4   uint32
 *   SET_RANGE        4   uint32 degrees
 *   RESET            0
 *   KEEPALIVE        0
 *   STOP_ALL         0
 *   REVS            12   uint32 rpm, first light rpm, redline
 *   OK               0
 *   ERROR            2   uint16 t150_proto_err
 *
 * STATE is reserved and is sent by nothing. It is written down because the
 * question it would answer keeps coming up: the daemon only ever replies to a
 * frame, so nothing on this wire ever tells a proxy that the wheel went away
 * or that the slots were released, and the proxy's own device status has to
 * answer from the connection instead. Where that mattered most, a game losing
 * its forces to the watchdog, the daemon repairs it on its own side rather
 * than by growing this. See RESEARCH.md A53.
 *
 *   STATE            4   present, firmware mode, uint16 slot bitmap
 */
enum t150_proto_op {
	/* client to daemon */
	T150_OP_HELLO = 1,	/* token */
	T150_OP_BYE,
	T150_OP_EFFECT_UPLOAD,	/* struct t150_effect */
	T150_OP_EFFECT_START,	/* slot, iterations */
	T150_OP_EFFECT_STOP,	/* slot */
	T150_OP_EFFECT_DESTROY,	/* slot */
	T150_OP_SET_GAIN,	/* device gain, 0 .. 10000 */
	T150_OP_SET_AUTOCENTER,	/* 0 .. 10000, 0 disables */
	T150_OP_SET_RANGE,	/* degrees */
	T150_OP_RESET,		/* stop everything, release every slot */
	T150_OP_KEEPALIVE,	/* feeds the watchdog, see below */
	T150_OP_STOP_ALL,	/* stop everything, keep every slot loaded */
	T150_OP_REVS,		/* struct t150_revs, for the rev lights */

	/* daemon to client */
	T150_OP_OK = 128,
	T150_OP_ERROR,		/* uint16 t150_proto_err */
	T150_OP_STATE		/* wheel present, firmware mode, slot map */
};

/*
 * An effect on the wire is fixed length, because a variable one would buy
 * twenty bytes and cost a parser that has to be right about six shapes.
 *
 *    0  kind                    u8
 *    1  slot                    u8
 *    2  duration                u32
 *    6  start_delay             u32
 *   10  gain                    u32
 *   14  direction               u32
 *   18  envelope.attack_time    u32
 *   22  envelope.attack_level   i32
 *   26  envelope.fade_time      u32
 *   30  envelope.fade_level     i32
 *   34  envelope.present        u8
 *   35  six i32 parameters, read according to kind
 *
 * The six parameter slots carry, in order:
 *
 *   constant   magnitude
 *   ramp       start, end
 *   periodic   magnitude, offset, phase, period
 *   condition  center, pos_coeff, neg_coeff, pos_saturation,
 *              neg_saturation, deadband
 */
#define T150_PROTO_EFFECT_LEN	59u

/*
 * REVS is the engine's revs as the game gave them, for a wheel with rev
 * lights, sent by the proxy on a thread of its own and never on the game's.
 * The daemon decides what they light, and answers OK on a wheel with no
 * lights as well, since the wheel may change under a connection. It is not
 * use of the wheel in the T150_IN_USE_MS sense: the shared memory it may come
 * from is readable by any process in the bottle, and a launcher holding the
 * wheel while the game publishes its revs must not turn the game away. A
 * daemon older than this op answers T150_ERR_UNSUPPORTED, and the proxy then
 * says no more of it on that connection.
 *
 *    0  rpm       u32
 *    4  first     u32
 *    8  redline   u32
 */
#define T150_PROTO_REVS_LEN	12u

enum t150_proto_err {
	T150_ERR_NONE = 0,
	T150_ERR_BAD_FRAME,	/* also a value outside what the wheel takes */
	T150_ERR_BAD_VERSION,
	T150_ERR_BAD_TOKEN,
	/*
	 * Reserved and sent by nothing, and it keeps its number because this
	 * is a wire enum: the backend answers a write with one failure, so a
	 * wheel that has gone and a wheel that refused arrive as
	 * T150_ERR_DEVICE_IO and cannot be told apart from here.
	 */
	T150_ERR_NO_DEVICE,	/* reserved: wheel absent, or at the boot PID */
	T150_ERR_BAD_SLOT,
	T150_ERR_UNSUPPORTED,	/* effect kind the wheel cannot render */
	T150_ERR_DEVICE_IO,	/* IOHIDDeviceSetReport failed */
	/*
	 * A HELLO while another client is using the wheel, see
	 * T150_IN_USE_MS. Not the IOKit seize its name suggests: that one
	 * reaches the daemon's log and never the protocol.
	 */
	T150_ERR_DEVICE_SEIZED
};

/*
 * How recently a client must have sent something other than a keepalive, a
 * goodbye or its revs for the wheel to count as in use. A HELLO arriving while it is in use is
 * answered T150_ERR_DEVICE_SEIZED rather than displacing the client.
 *
 * Displacing is for a game that crashed and was restarted, and a dead game
 * sends nothing. Anything else that creates the wheel's device in a bottle
 * says HELLO too: a launcher, CrossOver's game controller panel, SDL reading
 * the wheel's name. Each of those used to take the wheel from a game in the
 * middle of a race. A game that is driving sends effect updates every frame,
 * so two seconds without one is a game that is not; it is not measured, and
 * it only decides who waits. A proxy refused while asking for the wheel back
 * asks again on its next call and gets it once the other has gone quiet. One
 * refused when the game creates the wheel's device leaves that device without
 * force feedback, which is the price of a game started while another program
 * is driving the wheel.
 */
#define T150_IN_USE_MS	2000u

/*
 * Watchdog.
 *
 * Nothing in this stack learns that a game has exited. Wine's hidclass
 * consumes IRP_MJ_CLOSE at the PDO and never tells anything below it, and
 * DirectInput only sends its reset on a graceful Unacquire, so a crashed or
 * force-quit game leaves the last commanded force latched on a wheel that
 * pulls hard enough to hurt. The daemon therefore treats silence as a fault:
 * if no frame arrives for this long it stops every effect and releases the
 * autocenter, whether or not the socket is still open, which leaves the
 * wheel limp rather than latched or fighting.
 *
 * What this protects against is a process that has gone, not one that has
 * hung, and the distinction is worth stating because it is not obvious.
 * KEEPALIVE feeds the watchdog and the proxy's keepalive thread sends it on a
 * timer of its own, knowing nothing about whether the game is still running
 * its frame loop. A game whose logic thread deadlocks therefore keeps the
 * watchdog fed for as long as the process is scheduled, and whatever force it
 * had commanded stays on the wheel.
 *
 * That is a trade rather than an oversight. The keepalive exists because a
 * game holding one steady force and calling nothing otherwise lost it after
 * half a second, and at this layer a game holding a force deliberately and a
 * game hung while holding one are the same silence. Gating the keepalive on
 * recent DirectInput activity would tell them apart for most games and
 * reintroduce that regression for the rest, and nothing has measured which
 * games are which. Until something does, the honest summary is: pulling the
 * plug on a hung game is what a person still has to do.
 */
#define T150_WATCHDOG_MS	500u

struct t150_proto_hdr {
	uint32_t	magic;
	uint8_t		version;
	uint8_t		op;
	uint16_t	length;		/* payload bytes, excludes the header */
};

/* The codec. src/lib/proto.c owns every byte, tests/proto_check.c checks it. */
size_t	t150_proto_pack_hdr(uint8_t *buf, size_t buflen,
	    const struct t150_proto_hdr *hdr);
int	t150_proto_unpack_hdr(const uint8_t *buf, size_t buflen,
	    struct t150_proto_hdr *hdr);
size_t	t150_proto_pack_effect(uint8_t *buf, size_t buflen,
	    const struct t150_effect *ef);
int	t150_proto_unpack_effect(const uint8_t *buf, size_t buflen,
	    struct t150_effect *ef);
size_t	t150_proto_pack_revs(uint8_t *buf, size_t buflen,
	    const struct t150_revs *r);
int	t150_proto_unpack_revs(const uint8_t *buf, size_t buflen,
	    struct t150_revs *r);

#endif /* T150_PROTO_H */
