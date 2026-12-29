/*
 * crossover-wheeld - the macOS side of the force feedback bridge.
 *
 * Listens on loopback for the proxy DLL running inside CrossOver, turns the
 * effects it sends into wheel packets, and writes them out through a
 * backend: on macOS the one in hid_darwin.c, which drives the wheel, and with
 * -n or anywhere else the one in backend_fake.c, which only logs them.
 *
 * One client at a time. A second connection displaces the first, but only
 * after it has proved the token, never while the first is driving the wheel
 * (T150_IN_USE_MS), and only after the first has been put back into a safe
 * state, because the common case for a second connection is a game that
 * crashed and was restarted. Requiring the token first matters:
 * anything that can reach loopback can connect, and displacing on the
 * connection alone let any local process kill a game's force feedback at
 * will.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>

#include <netinet/in.h>
#include <netinet/tcp.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "t150/proto.h"
#include "t150/t150.h"
#include "t150d.h"

#define RXBUF	1024
#define ENDPOINT_REL	"/Library/Application Support/t150ffb/endpoint"

/*
 * How long a newcomer has to prove the token before it is dropped. It only
 * has to send one frame, so this is generous. A process that connects and
 * says nothing holds the pending slot only until the next connection, which
 * takes it.
 */
#define PEND_MS	2000

/*
 * How long to leave the listening socket out of the poll set after an accept
 * failed for want of a resource. Long enough that a descriptor shortage does
 * not become a busy loop, short enough that a game waiting to connect does
 * not notice.
 */
#define ACCEPT_COOL_MS	200

static volatile sig_atomic_t quit;
/* SIGUSR1: read -c's settings file again. */
static volatile sig_atomic_t reload;
/*
 * A pipe each signal handler writes a byte into, which the loop polls, so a
 * signal wakes it at once. Without it a signal taken by the writer thread, or
 * one landing between the loop's look at the flags and its poll, waited for
 * the next wake, which can be the watchdog's half second.
 */
static int wake[2] = { -1, -1 };

static void
wake_loop(void)
{
	int e = errno;

	/*
	 * Nothing to do about a failure: a full pipe already holds a wake.
	 * Kept in a variable rather than cast to void, which does not quiet
	 * glibc's warn_unused_result under _FORTIFY_SOURCE.
	 */
	if (wake[1] != -1) {
		ssize_t n = write(wake[1], "", 1);

		(void)n;
	}
	errno = e;
}

/*
 * The wheels this daemon drives, in order of preference: the backend takes
 * the first of them it finds on the bus. One place, so a wheel is added here
 * and nowhere else. The logging backend has no bus and logs the first.
 */
static const struct t150_wheel *const wheels[] = {
	&t150_wheel_t150,
	&t150_wheel_g923,
	&t150_wheel_g29,
};
#define NWHEELS		(sizeof(wheels) / sizeof(wheels[0]))

/*
 * The rotation ranges -r may name: any one of the wheels takes it. Which
 * wheel is attached is not known when the option is read, so the session
 * brings a range the wheel it finds does not take to the nearest it does,
 * and says so.
 */
static unsigned int
range_lowest(void)
{
	unsigned int v = wheels[0]->range_min;
	size_t i;

	for (i = 1; i < NWHEELS; i++)
		if (wheels[i]->range_min < v)
			v = wheels[i]->range_min;

	return v;
}

static unsigned int
range_highest(void)
{
	unsigned int v = wheels[0]->range_max;
	size_t i;

	for (i = 1; i < NWHEELS; i++)
		if (wheels[i]->range_max > v)
			v = wheels[i]->range_max;

	return v;
}

static void
on_signal(int sig)
{
	(void)sig;
	quit = 1;
	wake_loop();
}

static void
on_reload(int sig)
{
	(void)sig;
	reload = 1;
	wake_loop();
}

static uint64_t
now_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;

	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

/* 16 random bytes as 32 hex characters, which is the token on the wire. */
static int
make_token(char *out, size_t outlen)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char raw[T150_TOKEN_LEN / 2];
	ssize_t n;
	size_t i;
	int fd;

	if (outlen < T150_TOKEN_LEN + 1)
		return -1;
	if ((fd = open("/dev/urandom", O_RDONLY)) == -1)
		return -1;

	n = read(fd, raw, sizeof(raw));
	(void)close(fd);
	if (n != (ssize_t)sizeof(raw))
		return -1;

	for (i = 0; i < sizeof(raw); i++) {
		out[i * 2] = hex[raw[i] >> 4];
		out[i * 2 + 1] = hex[raw[i] & 0x0f];
	}
	out[T150_TOKEN_LEN] = '\0';

	return 0;
}

/* mkdir -p for the directory holding path, ignoring components that exist. */
static int
mkpath(const char *path)
{
	char buf[PATH_MAX];
	char *p;

	if (strlen(path) >= sizeof(buf))
		return -1;
	(void)strncpy(buf, path, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';

	if ((p = strrchr(buf, '/')) == NULL)
		return 0;
	*p = '\0';

	for (p = buf + 1; *p != '\0'; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (mkdir(buf, 0700) == -1 && errno != EEXIST)
			return -1;
		*p = '/';
	}

	if (mkdir(buf, 0700) == -1 && errno != EEXIST)
		return -1;

	return 0;
}

/*
 * Publish the port and token where the DLL can read them through Wine's Z:
 * mapping. Written to a temporary and renamed, so a client never reads half
 * a file, and 0600 because anything that can read it can drive the motors.
 *
 * A third line, "reload", when -c gave a settings file, which is how the menu
 * bar application learns that this daemon takes a change without a restart.
 * Every reader of the port and token stops after the second line. Rewritten
 * at every start, so unlike a line in the log it is about this daemon and no
 * other, and nothing that trims a log can take it away.
 *
 * And last the release this daemon is from, which is how the application finds
 * one that an update has left running.
 */
static int
write_endpoint(const char *path, unsigned short port, const char *token,
    int reloads, struct stat *st)
{
	char tmp[PATH_MAX];
	FILE *fp;
	int fd;

	if ((size_t)snprintf(tmp, sizeof(tmp), "%s.new", path) >= sizeof(tmp))
		return -1;
	if (mkpath(path) != 0)
		return -1;
	if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600)) == -1)
		return -1;
	if ((fp = fdopen(fd, "w")) == NULL) {
		(void)close(fd);
		return -1;
	}
	if (fprintf(fp, "%u\n%s\n%sversion %s\n", port, token,
	    reloads ? "reload\n" : "", T150_RELEASE) < 0 ||
	    fclose(fp) != 0) {
		(void)unlink(tmp);
		return -1;
	}
	if (rename(tmp, path) == -1) {
		(void)unlink(tmp);
		return -1;
	}
	if (st != NULL && stat(path, st) == -1)
		return -1;

	return 0;
}

/*
 * One daemon per endpoint, held for the life of the process.
 *
 * Two daemons on one wheel is not a configuration that degrades: the second
 * one acquires it, which scrubs every slot and closes and reopens the input,
 * so a game already being driven by the first loses its effects. The second
 * also publishes its own port over the first's, and unlinks it again on the
 * way out, leaving the first running perfectly well with nothing able to find
 * it. There are two first class ways to get here, the login agent and the
 * menu bar item's own child, and neither could see the other.
 *
 * A lock on a file beside the endpoint rather than a check of the endpoint
 * itself, because the question is whether a process is alive and only the
 * kernel can answer that without a race. It is released when the process ends,
 * however it ends. Running two daemons on purpose still works: the lock is per
 * endpoint, so -e gives each its own.
 *
 * Taken before the wheel is opened, which is the whole point of it. Asking
 * afterwards still refused the second daemon, but only once it had already
 * acquired the wheel and scrubbed it.
 *
 * Returns the descriptor, which must stay open, or -1.
 *
 * *held says which kind of -1 it is: another process holds the lock, or this
 * one could not get as far as asking. Four different failures used to arrive
 * as one sentence naming the first, so an endpoint under a directory this user
 * cannot write was reported as a daemon that is already running, and the
 * person was sent looking for a process that does not exist. Each of the
 * others says what it was on its own way out.
 */
static int
lock_endpoint(const char *path, int *held)
{
	char lockpath[PATH_MAX];
	struct flock fl;
	int fd;

	*held = 0;

	if ((size_t)snprintf(lockpath, sizeof(lockpath), "%s.lock", path) >=
	    sizeof(lockpath)) {
		warnx("%s is too long to put a lock file beside", path);
		return -1;
	}
	if (mkpath(lockpath) != 0) {
		warn("cannot make the directory for %s", lockpath);
		return -1;
	}
	if ((fd = open(lockpath, O_WRONLY | O_CREAT, 0600)) == -1) {
		warn("cannot open %s", lockpath);
		return -1;
	}

	memset(&fl, 0, sizeof(fl));
	fl.l_type = F_WRLCK;
	fl.l_whence = SEEK_SET;
	if (fcntl(fd, F_SETLK, &fl) == -1) {
		/* The two errnos that mean somebody else has it. */
		*held = errno == EACCES || errno == EAGAIN;
		if (!*held)
			warn("cannot lock %s", lockpath);
		(void)close(fd);
		return -1;
	}

	return fd;
}

/*
 * Remove the endpoint file, but only while it is still the one this process
 * published. A second daemon overwrites it with its own port and token, and
 * unlinking unconditionally on the way out would delete the newcomer's, so
 * every game would then fail to find a daemon that is running perfectly
 * well.
 */
static void
unlink_endpoint(const char *path, const struct stat *mine)
{
	struct stat now;

	if (stat(path, &now) == -1)
		return;
	if (now.st_dev != mine->st_dev || now.st_ino != mine->st_ino)
		return;

	(void)unlink(path);
}

static int
listen_loopback(unsigned short *port)
{
	struct sockaddr_in sa;
	socklen_t salen = sizeof(sa);
	int fd, on = 1;

	if ((fd = socket(AF_INET, SOCK_STREAM, 0)) == -1)
		return -1;
	(void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

	/*
	 * Non-blocking, for accept's sake rather than for anything this does
	 * itself.
	 *
	 * poll reports a connection waiting, and a peer that aborts it between
	 * the two takes it back out of the queue, so a blocking accept then
	 * waits for the next connection to arrive. That is inside the single
	 * loop which also runs the watchdog, with a force possibly on the
	 * wheel, and any local process can produce it. The accept below
	 * already has EAGAIN in the list of returns that carry nothing to wait
	 * for.
	 */
	if ((on = fcntl(fd, F_GETFL, 0)) != -1)
		(void)fcntl(fd, F_SETFL, on | O_NONBLOCK);

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = 0;

	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == -1 ||
	    listen(fd, 1) == -1 ||
	    getsockname(fd, (struct sockaddr *)&sa, &salen) == -1) {
		(void)close(fd);
		return -1;
	}

	*port = ntohs(sa.sin_port);

	return fd;
}

/*
 * A reply is at most a header and eight bytes, so a peer whose receive
 * window has not opened within a second is not reading at all. Without this
 * the write below blocks forever, and it blocks the single loop that also
 * runs the watchdog, so any local process that connected and then stopped
 * reading could leave the wheel holding a force indefinitely.
 */
static void
set_send_timeout(int fd)
{
	struct timeval tv;

	tv.tv_sec = 1;
	tv.tv_usec = 0;
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

/*
 * Nagle has nothing to hold back while the protocol stays a strict ping pong,
 * because one frame is outstanding at a time and the reply carries the
 * acknowledgement. It has something the moment a reply does not leave in one
 * segment, and then the tail waits for a delayed acknowledgement rather than
 * for the wheel. That is a stall measured in tens of milliseconds on a path
 * whose whole budget is four, so the option goes on and the case cannot
 * arise.
 */
static void
set_nodelay(int fd)
{
	int on = 1;

	(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

/*
 * The accepted socket is read and written as a blocking one.
 *
 * POSIX says accept does not hand on the listener's file status flags and BSD
 * says it does, so with the listener now non-blocking this has to be stated
 * rather than assumed. On the platform that inherits, an EAGAIN from read is
 * treated here as the client going away, and one from write as the send
 * timeout expiring: a game would be hung up on for being momentarily
 * unreadable.
 */
static void
set_blocking(int fd)
{
	int fl = fcntl(fd, F_GETFL, 0);

	if (fl != -1)
		(void)fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
}

static int
send_reply(int fd, const struct t150_reply *rep)
{
	uint8_t buf[T150_PROTO_HDR_LEN + sizeof(rep->payload)];
	struct t150_proto_hdr hdr;
	size_t n, off = 0;

	hdr.magic = T150_PROTO_MAGIC;
	hdr.version = T150_PROTO_VERSION;
	hdr.op = rep->op;
	hdr.length = (uint16_t)rep->len;

	if ((n = t150_proto_pack_hdr(buf, sizeof(buf), &hdr)) == 0)
		return -1;
	memcpy(buf + n, rep->payload, rep->len);
	n += rep->len;

	while (off < n) {
		ssize_t w = write(fd, buf + off, n - off);

		if (w == -1) {
			if (errno == EINTR)
				continue;
			/* EAGAIN here is the send timeout above expiring. */
			return -1;
		}
		off += (size_t)w;
	}

	return 0;
}

/*
 * A pending client may send exactly one kind of frame: HELLO with the token.
 * Returns 1 when it has proved itself, 0 when the frame has not fully
 * arrived, and -1 when it should be dropped.
 *
 * The only thing this reaches the wheel with is the input open, which the
 * promoted session needs held from the moment it takes over. Its device
 * settings wait for the caller to make the incumbent safe first: see the
 * pending flag in struct t150_session. A wrong token is answered and dropped
 * having written nothing at all.
 */
static int
pend_hello(struct t150_session *ps, const struct t150_session *holder, int fd,
    uint8_t *buf, size_t *have)
{
	struct t150_proto_hdr hdr;
	struct t150_reply rep;
	size_t total;

	if (*have < T150_PROTO_HDR_LEN)
		return 0;
	if (t150_proto_unpack_hdr(buf, *have, &hdr) != 0)
		return -1;
	if (hdr.version != T150_PROTO_VERSION || hdr.op != T150_OP_HELLO)
		return -1;

	total = T150_PROTO_HDR_LEN + hdr.length;
	if (total > T150_PROTO_HDR_LEN + T150_PROTO_MAX_PAYLOAD)
		return -1;
	if (*have < total)
		return 0;

	memset(&rep, 0, sizeof(rep));

	/*
	 * Not over a client that is using the wheel, token or no token: see
	 * T150_IN_USE_MS. Refused before the frame is looked at, so a
	 * newcomer turned away has not opened the wheel's input either.
	 */
	if (holder != NULL && t150_session_in_use(holder, now_ms())) {
		t150_session_refuse(ps, holder->peer_port, &rep);
		(void)send_reply(fd, &rep);
		return -1;
	}

	(void)t150_session_frame(ps, hdr.op, buf + T150_PROTO_HDR_LEN,
	    hdr.length, now_ms(), &rep);
	(void)send_reply(fd, &rep);

	if (!ps->hello)
		return -1;

	/* Anything sent after the HELLO waits for the promoted session. */
	*have -= total;
	memmove(buf, buf + total, *have);

	return 1;
}

/*
 * Consume whole frames from the read buffer. Returns the number of bytes
 * used, or -1 when the connection has to go: a desynchronised stream cannot
 * be recovered by guessing where the next header starts.
 */
static ssize_t
consume(struct t150_session *s, int fd, uint8_t *buf, size_t have, int *done)
{
	size_t off = 0;

	while (have - off >= T150_PROTO_HDR_LEN) {
		struct t150_proto_hdr hdr;
		struct t150_reply rep;
		size_t total;

		if (t150_proto_unpack_hdr(buf + off, have - off, &hdr) != 0) {
			rep.op = T150_OP_ERROR;
			rep.payload[0] = T150_ERR_BAD_FRAME;
			rep.payload[1] = 0;
			rep.len = 2;
			(void)send_reply(fd, &rep);
			return -1;
		}

		total = T150_PROTO_HDR_LEN + hdr.length;
		if (have - off < total)
			break;

		if (hdr.version != T150_PROTO_VERSION) {
			rep.op = T150_OP_ERROR;
			rep.payload[0] = T150_ERR_BAD_VERSION;
			rep.payload[1] = 0;
			rep.len = 2;
			(void)send_reply(fd, &rep);
			return -1;
		}

		if (t150_session_frame(s, hdr.op, buf + off + T150_PROTO_HDR_LEN,
		    hdr.length, now_ms(), &rep) != 0)
			*done = 1;

		if (send_reply(fd, &rep) != 0)
			return -1;

		off += total;
		if (*done)
			break;
	}

	return (ssize_t)off;
}

/*
 * Degrees lock to lock, refusing anything none of the wheels will take. The
 * session brings it to the nearest the wheel it finds takes.
 */
static int
parse_range(const char *s, unsigned int *out)
{
	char *end;
	unsigned long v;

	errno = 0;
	v = strtoul(s, &end, 10);
	if (errno != 0 || end == s || *end != '\0' ||
	    v < range_lowest() || v > range_highest())
		return -1;
	*out = (unsigned int)v;

	return 0;
}

/*
 * The wheel's own centring spring, in the same 0 to 10000 a game would use
 * for a force. Zero releases it, which is the default and what a game wants.
 */
static int
parse_level(const char *s, unsigned int *out)
{
	char *end;
	unsigned long v;

	errno = 0;
	v = strtoul(s, &end, 10);
	if (errno != 0 || end == s || *end != '\0' || v > T150_DI_MAX)
		return -1;
	*out = (unsigned int)v;

	return 0;
}

/*
 * Milliseconds, refusing anything that is not a number or is absurd.
 *
 * The ceiling is the pause this exists to be able to restore. probe_setreport
 * has always left 20 ms between its writes, and hid_darwin.c says -g is here
 * to put that back if a real wheel asks for it, so a ceiling below 20 would
 * leave the option unable to answer its own question.
 *
 * It came down from 50 because a client's round trip cannot absorb that. The
 * proxy waits half the watchdog, 250 ms, before it gives up on a reply and
 * drops the connection, and everything written while a frame is in hand counts
 * against that: the emission pass runs before the socket is read, and the
 * frame itself may be a reset stopping every loaded slot. At 50 the budget is
 * five packets, which a game stopping five effects at once spends outright; at
 * 20 it is twelve. Beyond that the proxy hangs up on a daemon that is working
 * and reconnects into a displacement, so this is a setting to measure with
 * rather than one to leave on.
 */
#define GAP_MAX	20u

static int
parse_ms(const char *s, unsigned int *out)
{
	char *end;
	unsigned long v;

	errno = 0;
	v = strtoul(s, &end, 10);
	if (errno != 0 || end == s || *end != '\0' || v > GAP_MAX)
		return -1;
	*out = (unsigned int)v;

	return 0;
}

/*
 * -F: four strengths, constant, periodic, spring and damper, each 0 to
 * T150_DI_MAX, separated by commas and nothing else.
 */
static int
parse_fx(const char *s, unsigned int out[T150_FX_FAMILIES])
{
	unsigned int v[T150_FX_FAMILIES];
	unsigned long n;
	char *end;
	size_t i;

	for (i = 0; i < T150_FX_FAMILIES; i++) {
		if (*s < '0' || *s > '9')
			return -1;
		errno = 0;
		n = strtoul(s, &end, 10);
		if (errno != 0 || n > T150_DI_MAX)
			return -1;
		v[i] = (unsigned int)n;
		if (i + 1 < T150_FX_FAMILIES) {
			if (*end != ',')
				return -1;
			s = end + 1;
		} else if (*end != '\0') {
			return -1;
		}
	}
	memcpy(out, v, sizeof(v));

	return 0;
}

/* -l: how the rev lights fill. */
static int
parse_style(const char *s, uint8_t *out)
{
	if (strcmp(s, "bar") == 0)
		*out = T150_REVS_BAR;
	else if (strcmp(s, "shift") == 0)
		*out = T150_REVS_SHIFT;
	else
		return -1;

	return 0;
}

/*
 * What every session is given from the command line, in one place, since a
 * session is made in three: the first, the one replacing a client, and the
 * one waiting for a newcomer's hello.
 */
struct session_opts {
	unsigned int	range_deg, autocenter, strength;
	unsigned int	fx[T150_FX_FAMILIES];
	int		always_triple, early_pass, verbose;
	uint8_t		leds_style, leds_flash;
};

static void
configure(struct t150_session *s, const struct session_opts *o)
{
	size_t i;

	s->verbose = o->verbose;
	s->range_deg = o->range_deg;
	s->autocenter = o->autocenter;
	s->strength = o->strength;
	for (i = 0; i < T150_FX_FAMILIES; i++)
		s->fx_strength[i] = o->fx[i];
	s->leds_style = o->leds_style;
	s->leds_flash = o->leds_flash;
	s->always_triple = o->always_triple;
	s->early_pass = o->early_pass;
}

/*
 * -c: settings kept in a file, one option to a line as on the command line,
 * of -r, -a, -s, -F, -l and -f, with blank lines and lines starting with #
 * left alone. Read at the start and again on SIGUSR1, which is how the menu
 * bar application changes them while a game drives without restarting the
 * daemon. What the file names wins over the command line, what it leaves out
 * is the command line's, and a file that does not parse is left out whole,
 * keeping what was in force: half a settings file is worse than the last
 * one. A file that is not there is no settings, which is not a failure.
 * Returns NULL, or what is wrong with the file.
 */
#define SETTINGS_MAX	4096

static const char *
load_settings(const char *path, const struct session_opts *base,
    struct session_opts *out)
{
	struct session_opts o = *base;
	char line[128];
	FILE *fp;
	size_t total = 0;
	int bad = 0, e = 0;

	if ((fp = fopen(path, "r")) == NULL) {
		if (errno != ENOENT)
			return strerror(errno);
		*out = *base;
		return NULL;
	}
	while (!bad && fgets(line, sizeof(line), fp) != NULL) {
		const char *arg;
		size_t len = strlen(line);

		total += len;
		if (total > SETTINGS_MAX ||
		    (len > 0 && line[len - 1] != '\n' && !feof(fp))) {
			bad = 1;
			break;
		}
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '\0' || line[0] == '#')
			continue;
		if (line[0] != '-' || line[1] == '\0' ||
		    (line[2] != '\0' && line[2] != ' ')) {
			bad = 1;
			break;
		}
		arg = line[2] == ' ' ? line + 3 : NULL;
		switch (line[1]) {
		case 'r':
			bad = arg == NULL || parse_range(arg, &o.range_deg) != 0;
			break;
		case 'a':
			bad = arg == NULL || parse_level(arg, &o.autocenter) != 0;
			break;
		case 's':
			bad = arg == NULL || parse_level(arg, &o.strength) != 0;
			break;
		case 'F':
			bad = arg == NULL || parse_fx(arg, o.fx) != 0;
			break;
		case 'l':
			bad = arg == NULL || parse_style(arg, &o.leds_style) != 0;
			break;
		case 'f':
			bad = arg != NULL;
			o.leds_flash = 1;
			break;
		default:
			bad = 1;
			break;
		}
	}
	if (ferror(fp))
		e = errno;
	(void)fclose(fp);
	if (e != 0)
		return strerror(e);
	if (bad)
		return "does not parse";
	*out = o;

	return NULL;
}

static void
usage(void)
{
	fprintf(stderr,
	    "usage: crossover-wheeld [-Efntvw] [-a force] [-c file]\n"
	    "                        [-e endpoint]\n"
	    "                        [-F c,p,s,d] [-g ms] [-l bar | shift]\n"
	    "                        [-r degrees] [-s strength]\n"
	    "\n"
	    "  -a force     leave the wheel's own centring spring at this, 0 to\n"
	    "               %u, on every acquire. 0 releases it and is the\n"
	    "               default: a game's own forces do the centring and\n"
	    "               the firmware's spring only fights them. For a game\n"
	    "               that sends no forces at all, which cannot ask for\n"
	    "               this itself, a person can\n"
	    "  -c file      settings, one option to a line, of -r, -a, -s,\n"
	    "               -F, -l and -f, over those on the command line,\n"
	    "               read again on SIGUSR1 and applied at once\n"
	    "  -e endpoint  where to publish the port and token\n"
	    "               (default $HOME%s)\n"
	    "  -f           flash a G923's or a G29's rev lights at the\n"
	    "               redline\n"
	    "  -F c,p,s,d   the strength of each family of effect, 0 to %u\n"
	    "               each: constant and ramp, periodic, spring, and\n"
	    "               damper with friction and inertia. Full by default\n"
	    "  -g ms        pause this long after each packet, 0 to %u. Off\n"
	    "               by default, see hid_darwin.c. A safe state is up\n"
	    "               to eighteen packets, so this delays it, and the\n"
	    "               ceiling is what a client's round trip can absorb\n"
	    "  -l style     how a G923's or a G29's rev lights fill: bar, the\n"
	    "               default, from half the redline, or shift, from\n"
	    "               the game's own first light or 85%% of the redline\n"
	    "  -n           drive nothing, log the packets instead\n"
	    "  -E           let an emission pass run ahead of its four\n"
	    "               millisecond floor when the writer has no backlog.\n"
	    "               Off: it was the default for four releases and\n"
	    "               went back to off when force feedback started\n"
	    "               stopping mid session. Worth up to a whole period,\n"
	    "               and never measured to be worth anything\n"
	    "  -r degrees   lock to lock, %u to %u, set whenever a client takes\n"
	    "               the wheel, or the nearest that wheel takes. No game\n"
	    "               can ask for this: DirectInput has no property for\n"
	    "               it. Unset leaves the wheel's own range alone\n"
	    "  -s strength  the overall strength, 0 to %u, which scales the\n"
	    "               gain a game asks for. Full by default\n"
	    "  -t           re-send an effect's three packets whenever any of\n"
	    "               them changes, as builds before this one did. The\n"
	    "               default sends only the packet that moved, which is\n"
	    "               what the vendor's own driver does and is a third of\n"
	    "               the writes. Here to compare the two by feel\n"
	    "  -v           log effects, downgrades and safe states\n"
	    "  -w           write to the wheel from a thread of its own, so a\n"
	    "               game is never waiting for a USB transfer. macOS\n"
	    "               only, and how the menu bar app runs it\n",
	    T150_DI_MAX, ENDPOINT_REL, T150_DI_MAX, GAP_MAX, range_lowest(),
	    range_highest(), T150_DI_MAX);
	exit(2);
}

int
main(int argc, char *argv[])
{
	char endpoint[PATH_MAX], token[T150_TOKEN_LEN + 1];
	struct stat epstat;
	/*
	 * Static, since a writer the wheel holds up can outlast main. It is
	 * zeroed too, so a hook a backend does not set is NULL.
	 */
	static struct t150_backend be;
	struct t150_session sess, psess, fresh;
	struct pollfd pfd[4];
	const char *epopt = NULL, *home, *settings = NULL, *bad;
	uint8_t rx[RXBUF], prx[RXBUF];
	uint64_t pend_deadline = 0, accept_cool_ms = 0;
	size_t have = 0, phave = 0;
	unsigned short port;
	struct session_opts base, o = { .strength = T150_DI_MAX,
	    .fx = { T150_DI_MAX, T150_DI_MAX, T150_DI_MAX, T150_DI_MAX },
	    .leds_style = T150_REVS_BAR };
	unsigned int gap_ms = 0;
	int writer = 0;
	int ch, lfd, cfd = -1, pfd_pend = -1, fake = 0;
	int rc = 0, lock_held = 0;
	/*
	 * Held for as long as the wheel is, which is the whole of the single
	 * instance rule. Named and closed at the bottom rather than discarded:
	 * the kernel drops it when the process ends however it ends, so the
	 * close is only there to say who owns it, and a call whose descriptor
	 * went nowhere reads as a leak.
	 */
	int lockfd;

	while ((ch = getopt(argc, argv, "EF:a:c:e:fg:l:nr:s:tvw")) != -1) {
		switch (ch) {
		case 'a':
			if (parse_level(optarg, &o.autocenter) != 0)
				usage();
			break;
		case 'c':
			settings = optarg;
			break;
		case 'e':
			epopt = optarg;
			break;
		case 'f':
			o.leds_flash = 1;
			break;
		case 'g':
			if (parse_ms(optarg, &gap_ms) != 0)
				usage();
			break;
		case 'E':
			o.early_pass = 1;
			break;
		case 'F':
			if (parse_fx(optarg, o.fx) != 0)
				usage();
			break;
		case 'l':
			if (parse_style(optarg, &o.leds_style) != 0)
				usage();
			break;
		case 'n':
			fake = 1;
			break;
		case 'r':
			if (parse_range(optarg, &o.range_deg) != 0)
				usage();
			break;
		case 's':
			if (parse_level(optarg, &o.strength) != 0)
				usage();
			break;
		case 't':
			o.always_triple = 1;
			break;
		case 'v':
			o.verbose = 1;
			break;
		case 'w':
			writer = 1;
			break;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();

	/*
	 * The wake pipe, before any handler that writes into it. Both ends
	 * do not block: a handler must never wait, and a full pipe already
	 * says what one more byte would.
	 */
	if (pipe(wake) == -1 ||
	    fcntl(wake[0], F_SETFL, O_NONBLOCK) == -1 ||
	    fcntl(wake[1], F_SETFL, O_NONBLOCK) == -1 ||
	    fcntl(wake[0], F_SETFD, FD_CLOEXEC) == -1 ||
	    fcntl(wake[1], F_SETFD, FD_CLOEXEC) == -1)
		err(1, "cannot make the wake pipe");

	/*
	 * First of all, before the backend's first acquire, since a reload
	 * the menu sends a daemon that has only just started would otherwise
	 * meet the default action and end it with the wheel half acquired.
	 * With sigaction, because this one comes again: signal() under a
	 * strict -std=c11 build is the one-shot System V kind on glibc, which
	 * put the default action back after the first and let the second
	 * reload kill the daemon with the wheel's input open.
	 */
	{
		struct sigaction sa;

		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = on_reload;
		(void)sigemptyset(&sa.sa_mask);
		(void)sigaction(SIGUSR1, &sa, NULL);
	}

	/*
	 * Every signal that would otherwise kill the process outright, so the
	 * loop can exit through the safe state at the bottom. Dying without
	 * it leaves the wheel holding whatever force it was last given, with
	 * its input still open so it does not even fall back to its own
	 * autocenter. SIGHUP matters most: the documented way to run this is
	 * in a terminal, and closing that terminal sends one. Here too rather
	 * than once the wheel is taken, which is when its input is open and
	 * half of what it needs has been said.
	 */
	(void)signal(SIGPIPE, SIG_IGN);
	(void)signal(SIGINT, on_signal);
	(void)signal(SIGTERM, on_signal);
	(void)signal(SIGHUP, on_signal);
	(void)signal(SIGQUIT, on_signal);
	/*
	 * And the two that would halt it where it stands: Ctrl-Z, and writing
	 * to a terminal it is in the background of. Nothing here can let go
	 * of the wheel then, the watchdog included.
	 */
	(void)signal(SIGTSTP, SIG_IGN);
	(void)signal(SIGTTOU, SIG_IGN);

	/*
	 * The command line is what a settings file builds on, at the start
	 * and at every reload, so a line taken out of the file goes back to
	 * the command line's value rather than to the last file's.
	 */
	base = o;
	if (settings != NULL &&
	    (bad = load_settings(settings, &base, &o)) != NULL)
		warnx("%s: %s, using the command line", settings, bad);

	if (epopt != NULL) {
		if ((size_t)snprintf(endpoint, sizeof(endpoint), "%s", epopt) >=
		    sizeof(endpoint))
			errx(1, "endpoint path is too long");
	} else {
		if ((home = getenv("HOME")) == NULL)
			errx(1, "HOME is not set, use -e");
		if ((size_t)snprintf(endpoint, sizeof(endpoint), "%s%s", home,
		    ENDPOINT_REL) >= sizeof(endpoint))
			errx(1, "endpoint path is too long");
	}

	/*
	 * Before the backend, because opening the wheel is what does the
	 * damage this refusal exists to prevent: acquiring it scrubs every
	 * slot and closes and reopens its input, so a second daemon took a
	 * running game's force feedback away and only then discovered it was
	 * not wanted. The first daemon has no way to learn its slots were
	 * emptied, so the game was left with none for the rest of its run.
	 */
	if ((lockfd = lock_endpoint(endpoint, &lock_held)) == -1) {
		if (lock_held)
			errx(1, "another crossover-wheeld already has %s. Stop "
			    "it first, or give this one its own with -e",
			    endpoint);
		errx(1, "cannot take the lock beside %s", endpoint);
	}

	if (make_token(token, sizeof(token)) != 0)
		err(1, "cannot generate a token");
#ifdef __APPLE__
	if (!fake) {
		if (t150_backend_hid(&be, wheels, NWHEELS, gap_ms, o.verbose,
		    writer, o.autocenter) != 0)
			errx(1, "cannot open the wheel backend");
	} else if (t150_backend_fake(&be, wheels[0], stdout) != 0) {
		errx(1, "cannot open the logging backend");
	}
#else
	/* Nowhere else has a wheel backend, so -n is the only behaviour. */
	if (!fake)
		daemon_log("this build drives no wheel, "
		    "logging instead\n");
	if (t150_backend_fake(&be, wheels[0], stdout) != 0)
		errx(1, "cannot open the logging backend");
	(void)gap_ms;
	(void)writer;
#endif
	if ((lfd = listen_loopback(&port)) == -1)
		err(1, "cannot listen on loopback");
	if (write_endpoint(endpoint, port, token, settings != NULL,
	    &epstat) != 0)
		err(1, "cannot write %s", endpoint);

	t150_session_init(&sess, &be, token);
	configure(&sess, &o);

	printf(T150_DAEMON_NAME ": listening on 127.0.0.1:%u, endpoint %s\n",
	    port, endpoint);
	printf(T150_DAEMON_NAME ": backend %s\n", be.name);
	(void)fflush(stdout);
	/*
	 * Said whatever -v says. The menu bar application learns that this
	 * daemon takes its settings without a restart from the endpoint
	 * file's third line, and from this line for a 0.4.5 daemon, which
	 * wrote no third line: rewording it breaks a newer menu's reading of
	 * an older daemon.
	 */
	if (settings != NULL)
		daemon_log("settings from %s, read again on SIGUSR1\n",
		    settings);

	while (!quit) {
		unsigned int wait_ms;

		/*
		 * Settings changed under a running game: into every session
		 * there is and the backend's spring, then onto the wheel.
		 */
		if (reload) {
			reload = 0;
			if (settings == NULL) {
				daemon_log("SIGUSR1 with no settings file, "
				    "see -c\n");
			} else if ((bad = load_settings(settings, &base,
			    &o)) != NULL) {
				daemon_log("%s: %s, the settings stay as they "
				    "were\n", settings, bad);
			} else {
				configure(&sess, &o);
				if (pfd_pend != -1)
					configure(&psess, &o);
				atomic_store(&be.autocenter, o.autocenter);
				t150_session_restate(&sess);
				if (o.verbose)
					daemon_log("settings read again from "
					    "%s\n", settings);
			}
		}

		/*
		 * Before the session, because a backend that has just found
		 * the wheel again should be able to take this round's writes.
		 */
		if (be.tick != NULL)
			be.tick(be.priv, now_ms());

		wait_ms = t150_session_tick(&sess, now_ms());
		int nfd = 0, n, ilisten, iclient = -1, ipend = -1, iwake;

		iwake = nfd;
		pfd[nfd].fd = wake[0];
		pfd[nfd].events = POLLIN;
		nfd++;
		ilisten = -1;
		if (now_ms() >= accept_cool_ms) {
			ilisten = nfd;
			pfd[nfd].fd = lfd;
			pfd[nfd].events = POLLIN;
			nfd++;
		} else if (wait_ms > ACCEPT_COOL_MS) {
			wait_ms = ACCEPT_COOL_MS;
		}
		if (cfd != -1) {
			iclient = nfd;
			pfd[nfd].fd = cfd;
			pfd[nfd].events = POLLIN;
			nfd++;
		}
		if (pfd_pend != -1) {
			uint64_t left;

			ipend = nfd;
			pfd[nfd].fd = pfd_pend;
			pfd[nfd].events = POLLIN;
			nfd++;
			/* Do not sleep past a pending client's deadline. */
			left = pend_deadline > now_ms() ?
			    pend_deadline - now_ms() : 0;
			if ((uint64_t)wait_ms > left)
				wait_ms = (unsigned int)left;
		}

		n = poll(pfd, (nfds_t)nfd, (int)wait_ms);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			/*
			 * Out through the bottom of the loop, not through
			 * err(3).
			 *
			 * This was the one exit from here that skipped
			 * t150_session_shutdown, which is the only thing that
			 * takes a force off the wheel on the way out, and
			 * there is no atexit handler behind it. macOS
			 * documents EAGAIN from poll as an allocation failure
			 * a later call may well survive, so the daemon can
			 * lose this on an ordinary busy machine while a game
			 * holds a force.
			 */
			warn("poll");
			rc = 1;
			break;
		}

		/* Emptied; the flags it woke us for are read at the top. */
		if (n > 0 && (pfd[iwake].revents & POLLIN)) {
			char drain[64];

			while (read(wake[0], drain, sizeof(drain)) > 0)
				;
			continue;
		}

		/* A newcomer that never proves the token does not linger. */
		if (pfd_pend != -1 && now_ms() >= pend_deadline) {
			(void)close(pfd_pend);
			pfd_pend = -1;
			phave = 0;
		}
		if (n == 0)
			continue;

		if (iclient != -1 &&
		    (pfd[iclient].revents & (POLLIN | POLLHUP | POLLERR))) {
			ssize_t r = read(cfd, rx + have, sizeof(rx) - have);
			int done = 0;

			if (r > 0) {
				ssize_t used;

				have += (size_t)r;
				used = consume(&sess, cfd, rx, have, &done);
				if (used < 0) {
					done = 1;
				} else {
					have -= (size_t)used;
					memmove(rx, rx + used, have);
					if (have == sizeof(rx))
						done = 1;
				}
			} else if (r == 0 || (r == -1 && errno != EINTR)) {
				done = 1;
			}

			if (done) {
				t150_session_end(&sess, "client went away");
				(void)close(cfd);
				cfd = -1;
				have = 0;
			}
		}

		/*
		 * A pending client is allowed exactly one thing: prove the
		 * token. Anything else and it is dropped, so it can neither
		 * reach the wheel nor displace whoever holds it.
		 */
		if (ipend != -1 && pfd_pend != -1 &&
		    (pfd[ipend].revents & (POLLIN | POLLHUP | POLLERR))) {
			ssize_t r = read(pfd_pend, prx + phave,
			    sizeof(prx) - phave);
			int drop = 1, hi = -1;

			if (r > 0) {
				phave += (size_t)r;
				hi = pend_hello(&psess, cfd != -1 ? &sess :
				    NULL, pfd_pend, prx, &phave);
				/* 0 means the frame is still arriving, and
				 * only a full buffer ends that patience. */
				if (hi == 0 && phave < sizeof(prx))
					drop = 0;
			}

			if (hi > 0) {
				if (o.verbose)
					daemon_log("a new client "
					    "proved the token, displacing the "
					    "old one\n");
				/*
				 * Only if there is still somebody to displace.
				 * The client read above runs first in the same
				 * poll round, so an incumbent that hung up at
				 * the same moment has already been released
				 * and its descriptor closed: this made the
				 * wheel safe a second time, which is two
				 * autocentre writes on its account, and closed
				 * a descriptor of -1.
				 *
				 * Panic, not end. The newcomer has already
				 * opened the wheel's input as part of
				 * proving its token, so closing it here
				 * would undo that and hand the replacement
				 * a wheel that renders nothing. This is a
				 * handover: the input stays open, only the
				 * effects go.
				 */
				if (cfd != -1) {
					t150_session_panic(&sess,
					    "displaced by a new client");
					(void)close(cfd);
				}
				/*
				 * Anything the outgoing session could not get
				 * the wheel to stop is still owed, and so is a
				 * spring it could not restate; once it is
				 * overwritten only the session taking over can
				 * go on trying.
				 */
				t150_session_inherit_debts(&psess, &sess);
				sess = psess;
				cfd = pfd_pend;
				/* Carry anything it sent after the HELLO. */
				memcpy(rx, prx, phave);
				have = phave;
				pfd_pend = -1;
				phave = 0;
				drop = 0;

				/*
				 * Act on it now. Waiting for the next read
				 * would stall a client that sent its whole
				 * opening burst at once and then listened.
				 */
				if (have > 0) {
					int done = 0;
					ssize_t used = consume(&sess, cfd, rx,
					    have, &done);

					if (used < 0 || done) {
						t150_session_end(&sess,
						    "client went away");
						(void)close(cfd);
						cfd = -1;
						have = 0;
					} else {
						have -= (size_t)used;
						memmove(rx, rx + used, have);
					}
				}
			}

			if (drop && pfd_pend != -1) {
				(void)close(pfd_pend);
				pfd_pend = -1;
				phave = 0;
			}
		}

		if (ilisten != -1 && (pfd[ilisten].revents & POLLIN)) {
			struct sockaddr_in peer;
			socklen_t plen = sizeof(peer);
			int nfd2 = accept(lfd, (struct sockaddr *)&peer, &plen);
			unsigned peer_port;

			/*
			 * poll is level triggered on the listening socket, so
			 * a failure that leaves the connection in the backlog
			 * comes straight back: running out of descriptors used
			 * to free-run this loop at full tilt for as long as the
			 * shortage lasted. ECONNABORTED dequeues and is
			 * harmless; EINTR and EAGAIN carry nothing to wait for.
			 * The rest are resource exhaustion, and the only thing
			 * to do about those is stop asking for a moment.
			 */
			if (nfd2 == -1) {
				switch (errno) {
				case EINTR:
				case EAGAIN:
				case ECONNABORTED:
					break;
				default:
					accept_cool_ms = now_ms() + ACCEPT_COOL_MS;
					if (o.verbose)
						warn("accept");
					break;
				}
				continue;
			}
			set_blocking(nfd2);
			set_send_timeout(nfd2);
			set_nodelay(nfd2);

			/*
			 * The port is what tells two connections apart in the
			 * log. Test 27 came back with two connect and
			 * disconnect pairs for one run of one program, and
			 * nothing in the log could say whether that was the
			 * program twice or something else once.
			 */
			peer_port = plen >= sizeof(peer) ?
			    (unsigned)ntohs(peer.sin_port) : 0;

			if (cfd == -1) {
				/*
				 * Nobody to displace, so it takes the slot
				 * straight away. It still has to say HELLO
				 * before the session will do anything.
				 */
				/*
				 * A stop the wheel would not take is still
				 * owed once the client that asked for it has
				 * gone, and the session holding that debt is
				 * about to be overwritten. The displacement
				 * path carries it across for exactly this
				 * reason; this one threw it away, so the one
				 * thing that knew the wheel might still be
				 * pulling went at the moment the next game
				 * connected. The wheel being present but
				 * refusing is the case that matters, since a
				 * wheel that went away is scrubbed by the
				 * re-acquire instead. A spring the outgoing
				 * session owed travels the same way.
				 */
				t150_session_init(&fresh, &be, token);
				t150_session_inherit_debts(&fresh, &sess);
				sess = fresh;
				configure(&sess, &o);
				sess.peer_port = peer_port;
				cfd = nfd2;
				have = 0;
				if (o.verbose)
					daemon_log("client "
					    "connected from port %u\n", peer_port);
			} else {
				/*
				 * A connection still waiting here has not
				 * proved the token, so it has no claim on the
				 * slot. It used to keep it for up to PEND_MS
				 * and turn the next one away, and the proxy
				 * asks once, when the game creates the wheel,
				 * so a game turned away then had no force
				 * feedback for the whole session.
				 */
				if (pfd_pend != -1) {
					if (o.verbose)
						daemon_log("port %u "
						    "had not said hello, it "
						    "gives way to port %u\n",
						    psess.peer_port, peer_port);
					(void)close(pfd_pend);
				}
				pfd_pend = nfd2;
				phave = 0;
				pend_deadline = now_ms() + PEND_MS;
				t150_session_init(&psess, &be, token);
				psess.pending = 1;
				configure(&psess, &o);
				psess.peer_port = peer_port;
				if (o.verbose)
					daemon_log("second client "
					    "from port %u, waiting for the "
					    "first to go\n", peer_port);
			}
		}
	}


	t150_session_shutdown(&sess, "shutting down");
	if (cfd != -1)
		(void)close(cfd);
	if (pfd_pend != -1)
		(void)close(pfd_pend);
	(void)close(lfd);
	unlink_endpoint(endpoint, &epstat);
	if (be.close != NULL)
		be.close(be.priv);
	/*
	 * Last, and after the backend has let the wheel go. The lock is what
	 * stops a second daemon starting, and a second daemon starting while
	 * this one still holds the wheel is exactly what it exists to prevent,
	 * so it outlives everything else here.
	 */
	(void)close(lockfd);

	return rc;
}
