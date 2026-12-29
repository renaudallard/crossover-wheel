/*
 * socket_check - drive the real daemon over a real socket.
 *
 * daemon_check proves the session picks the right packets. This proves the
 * rest of the daemon: that it publishes an endpoint the way the DLL will
 * read it, that framing survives a socket, and above all that a client which
 * goes quiet gets the wheel released without having to say so.
 *
 * It runs build/bin/crossover-wheeld as a child with its output on a pipe, so
 * it needs to be started from the top of the tree, which is where make runs it.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <netinet/in.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "t150/proto.h"

#define DAEMON		"build/bin/crossover-wheeld"
#define ENDPOINT_DIR	"tmp"

/*
 * One per run, because crossover-wheeld now refuses to start while another
 * holds the same endpoint. A run killed part way through leaves its daemon
 * behind, and with a fixed path that daemon blocked every later run until
 * somebody found and killed it.
 */
static char endpoint[64];

#define STARTUP_MS	5000
#define OUTPUT_MS	4000
#define LOGMAX		8192

static int failures;
static char logbuf[LOGMAX];
static size_t loghave;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

static uint64_t
now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);

	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

/*
 * Wait for the daemon to publish its endpoint. It is written to a temporary
 * and renamed, so anything readable here is complete.
 */
static int
read_endpoint(const char *path, unsigned short *port, char *token,
    size_t tokenlen)
{
	uint64_t deadline = now_ms() + STARTUP_MS;

	while (now_ms() < deadline) {
		struct timespec nap = { 0, 10 * 1000 * 1000 };
		char line[64];
		unsigned long p;
		FILE *fp;

		if ((fp = fopen(path, "r")) != NULL) {
			int ok = 0;

			/*
			 * Read by line rather than with a scanf width, which
			 * would have to repeat T150_TOKEN_LEN as a literal
			 * and silently truncate if the two ever disagreed.
			 */
			if (fgets(line, sizeof(line), fp) != NULL) {
				p = strtoul(line, NULL, 10);
				if (p > 0 && p <= 0xffff &&
				    fgets(token, (int)tokenlen, fp) != NULL) {
					token[strcspn(token, "\r\n")] = '\0';
					if (strlen(token) == T150_TOKEN_LEN) {
						*port = (unsigned short)p;
						ok = 1;
					}
				}
			}
			(void)fclose(fp);
			if (ok)
				return 0;
		}
		(void)nanosleep(&nap, NULL);
	}

	return -1;
}

static int
connect_to(unsigned short port)
{
	struct sockaddr_in sa;
	int fd;

	if ((fd = socket(AF_INET, SOCK_STREAM, 0)) == -1)
		return -1;

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = htons(port);

	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == -1) {
		(void)close(fd);
		return -1;
	}

	return fd;
}

static int
send_frame(int fd, uint8_t op, const uint8_t *payload, size_t len)
{
	uint8_t buf[T150_PROTO_HDR_LEN + T150_PROTO_MAX_PAYLOAD];
	struct t150_proto_hdr hdr;
	size_t n;

	hdr.magic = T150_PROTO_MAGIC;
	hdr.version = T150_PROTO_VERSION;
	hdr.op = op;
	hdr.length = (uint16_t)len;

	if ((n = t150_proto_pack_hdr(buf, sizeof(buf), &hdr)) == 0)
		return -1;
	if (len > 0)
		memcpy(buf + n, payload, len);

	return write(fd, buf, n + len) == (ssize_t)(n + len) ? 0 : -1;
}

/*
 * The same, delivered a byte at a time with a pause between, so consume() in
 * the daemon meets a header split across reads and a payload split from its
 * header. Every other frame here arrives whole in one write, which is the one
 * shape consume() never has to work for.
 */
static int
send_frame_dribbled(int fd, uint8_t op, const uint8_t *payload, size_t len)
{
	uint8_t buf[T150_PROTO_HDR_LEN + T150_PROTO_MAX_PAYLOAD];
	struct t150_proto_hdr hdr;
	size_t n, i;

	hdr.magic = T150_PROTO_MAGIC;
	hdr.version = T150_PROTO_VERSION;
	hdr.op = op;
	hdr.length = (uint16_t)len;

	if ((n = t150_proto_pack_hdr(buf, sizeof(buf), &hdr)) == 0)
		return -1;
	if (len > 0)
		memcpy(buf + n, payload, len);
	n += len;

	for (i = 0; i < n; i++) {
		struct timespec ts = { 0, 2 * 1000 * 1000 };

		if (write(fd, buf + i, 1) != 1)
			return -1;
		(void)nanosleep(&ts, NULL);
	}

	return 0;
}

/* Two whole frames in one write, which is the other half consume() must do. */
static int
send_two_frames(int fd, uint8_t a_op, const uint8_t *a, size_t alen,
    uint8_t b_op, const uint8_t *b, size_t blen)
{
	uint8_t buf[2 * (T150_PROTO_HDR_LEN + T150_PROTO_MAX_PAYLOAD)];
	struct t150_proto_hdr hdr;
	size_t n = 0, k;

	hdr.magic = T150_PROTO_MAGIC;
	hdr.version = T150_PROTO_VERSION;
	hdr.op = a_op;
	hdr.length = (uint16_t)alen;
	if ((k = t150_proto_pack_hdr(buf, sizeof(buf), &hdr)) == 0)
		return -1;
	n = k;
	if (alen > 0)
		memcpy(buf + n, a, alen);
	n += alen;

	hdr.op = b_op;
	hdr.length = (uint16_t)blen;
	if ((k = t150_proto_pack_hdr(buf + n, sizeof(buf) - n, &hdr)) == 0)
		return -1;
	n += k;
	if (blen > 0)
		memcpy(buf + n, b, blen);
	n += blen;

	return write(fd, buf, n) == (ssize_t)n ? 0 : -1;
}

/* Read one reply and check it is the OK the daemon owes us. */
static void
expect_ok(int fd, const char *what)
{
	uint8_t buf[T150_PROTO_HDR_LEN];
	struct t150_proto_hdr hdr;
	struct pollfd pfd;
	ssize_t r;

	pfd.fd = fd;
	pfd.events = POLLIN;
	if (poll(&pfd, 1, OUTPUT_MS) != 1) {
		fail(what);
		return;
	}
	if ((r = read(fd, buf, sizeof(buf))) != (ssize_t)sizeof(buf)) {
		fail(what);
		return;
	}
	if (t150_proto_unpack_hdr(buf, (size_t)r, &hdr) != 0 ||
	    hdr.op != T150_OP_OK)
		fail(what);
}

/* Read one reply and check it is the error code the daemon owes us. */
static void
expect_err(int fd, enum t150_proto_err want, const char *what)
{
	uint8_t buf[T150_PROTO_HDR_LEN + 2];
	struct t150_proto_hdr hdr;
	struct pollfd pfd;
	size_t have = 0;
	ssize_t r;

	pfd.fd = fd;
	pfd.events = POLLIN;
	while (have < sizeof(buf)) {
		if (poll(&pfd, 1, OUTPUT_MS) != 1 ||
		    (r = read(fd, buf + have, sizeof(buf) - have)) <= 0) {
			fail(what);
			return;
		}
		have += (size_t)r;
	}
	if (t150_proto_unpack_hdr(buf, have, &hdr) != 0 ||
	    hdr.op != T150_OP_ERROR || hdr.length != 2 ||
	    (buf[T150_PROTO_HDR_LEN] | buf[T150_PROTO_HDR_LEN + 1] << 8) !=
	    (int)want)
		fail(what);
}

/*
 * Collect the daemon's output until it contains want, or until the deadline.
 * Everything read stays in the buffer, so the caller can go on looking for
 * the next thing without losing what already arrived.
 */
static int
wait_for_after(int fd, const char *want, size_t from)
{
	uint64_t deadline = now_ms() + OUTPUT_MS;

	for (;;) {
		struct pollfd pfd;
		uint64_t left;
		ssize_t r;

		/*
		 * From an offset, because the daemon repeats itself: waiting
		 * for a packet the log already contains from an earlier step
		 * returns at once without reading anything, and a test built
		 * on that measures nothing.
		 */
		if (from <= loghave && strstr(logbuf + from, want) != NULL)
			return 0;
		if (loghave + 1 >= sizeof(logbuf))
			return -1;

		left = now_ms() < deadline ? deadline - now_ms() : 0;
		if (left == 0)
			return -1;

		pfd.fd = fd;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, (int)left) != 1)
			return -1;

		r = read(fd, logbuf + loghave, sizeof(logbuf) - loghave - 1);
		if (r <= 0)
			return -1;
		loghave += (size_t)r;
		logbuf[loghave] = '\0';
	}
}

static int
wait_for(int fd, const char *want)
{
	return wait_for_after(fd, want, 0);
}

/*
 * Pull everything the daemon has already written into logbuf, so that a
 * position taken afterwards really does separate the past from the future.
 * Without this an offset means nothing: unread bytes from an earlier step
 * land after it and are indistinguishable from what comes next.
 */
static void
drain(int fd)
{
	for (;;) {
		struct pollfd pfd;
		ssize_t r;

		if (loghave + 1 >= sizeof(logbuf))
			return;
		pfd.fd = fd;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, 100) != 1)
			return;
		if ((r = read(fd, logbuf + loghave, sizeof(logbuf) - loghave - 1)) <= 0)
			return;
		loghave += (size_t)r;
		logbuf[loghave] = '\0';
	}
}

static void
put_u32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v & 0xff);
	b[1] = (uint8_t)((v >> 8) & 0xff);
	b[2] = (uint8_t)((v >> 16) & 0xff);
	b[3] = (uint8_t)((v >> 24) & 0xff);
}

/*
 * What a daemon's endpoint file says after the port and the token, once it has
 * one: the lines the menu reads to know whether the daemon reloads and which
 * release it is from. The proxy stops at the second.
 */
static int
endpoint_rest(const char *path, char *rest, size_t len)
{
	uint64_t deadline = now_ms() + STARTUP_MS;
	char line[80];
	size_t got;
	FILE *fp;

	while (now_ms() < deadline) {
		struct timespec nap = { 0, 10 * 1000 * 1000 };

		if ((fp = fopen(path, "r")) != NULL) {
			int two = fgets(line, sizeof(line), fp) != NULL &&
			    fgets(line, sizeof(line), fp) != NULL;

			got = fread(rest, 1, len - 1, fp);
			rest[got] = '\0';
			(void)fclose(fp);
			if (two)
				return 0;
		}
		(void)nanosleep(&nap, NULL);
	}

	return -1;
}

/* Whether that is one line that names a release, and nothing after it. */
static int
is_version(const char *s)
{
	return strncmp(s, "version ", 8) == 0 && s[8] != '\n' &&
	    strchr(s, '\n') == s + strlen(s) - 1;
}

/* What a daemon of a test's own needs, beside the one main() starts. */
struct own {
	char	 path[64];		/* its endpoint */
	char	 lock[80];
	char	 settings[80];		/* for its -c */
	int	 group;			/* a process group of its own */
	pid_t	 pid;
	int	 out;			/* what it prints */
};

static void
own_paths(struct own *d, const char *name)
{
	d->group = 0;
	(void)snprintf(d->path, sizeof(d->path), ENDPOINT_DIR
	    "/socket_check.%ld.%s", (long)getpid(), name);
	(void)snprintf(d->lock, sizeof(d->lock), "%s.lock", d->path);
	(void)snprintf(d->settings, sizeof(d->settings), "%s.settings",
	    d->path);
	(void)unlink(d->path);
}

/* Starts it with its output on out, and empties the log for it. */
static int
own_exec(struct own *d, int out)
{
	loghave = 0;
	logbuf[0] = '\0';
	if ((d->pid = fork()) == -1) {
		fail("cannot fork a daemon");
		return -1;
	}
	if (d->pid == 0) {
		if (d->group)
			(void)setpgid(0, 0);
		(void)dup2(out, STDOUT_FILENO);
		(void)dup2(out, STDERR_FILENO);
		execl(DAEMON, "crossover-wheeld", "-n", "-c", d->settings,
		    "-e", d->path, (char *)NULL);
		_exit(127);
	}

	return 0;
}

static int
own_start(struct own *d)
{
	int p[2], r;

	if (pipe(p) == -1) {
		fail("cannot make a pipe for a daemon");
		return -1;
	}
	(void)fcntl(p[0], F_SETFD, FD_CLOEXEC);
	r = own_exec(d, p[1]);
	(void)close(p[1]);
	if (r != 0)
		(void)close(p[0]);
	d->out = p[0];

	return r;
}

static void
own_stop(struct own *d)
{
	int status;

	(void)kill(d->pid, SIGTERM);
	(void)waitpid(d->pid, &status, 0);
	(void)close(d->out);
	(void)unlink(d->path);
	(void)unlink(d->lock);
	(void)unlink(d->settings);
	loghave = 0;
	logbuf[0] = '\0';
}

static void
settings_are(const struct own *d, const char *text)
{
	FILE *fp = fopen(d->settings, "w");

	if (fp == NULL || fputs(text, fp) == EOF || fclose(fp) != 0)
		fail("cannot write a settings file");
}

/* A client of its own that has said hello, or -1. */
static int
own_client(const struct own *d)
{
	char token[T150_TOKEN_LEN + 1];
	unsigned short port;
	int fd;

	if (read_endpoint(d->path, &port, token, sizeof(token)) != 0 ||
	    (fd = connect_to(port)) == -1) {
		fail("cannot connect to a daemon of its own");
		return -1;
	}
	(void)send_frame(fd, T150_OP_HELLO, (const uint8_t *)token,
	    T150_TOKEN_LEN);
	expect_ok(fd, "a daemon of its own did not take the token");

	return fd;
}

static void
test_reload_line(void)
{
	struct own d;
	char rest[80];

	own_paths(&d, "c");
	if (own_start(&d) != 0)
		return;
	if (endpoint_rest(d.path, rest, sizeof(rest)) != 0 ||
	    strncmp(rest, "reload\n", 7) != 0)
		fail("a daemon with -c did not say it reloads in its endpoint");
	else if (!is_version(rest + 7))
		fail("a daemon with -c did not say its release after that");
	own_stop(&d);
}

/*
 * Ctrl-Z must not halt the daemon, which would leave the wheel with the force
 * it has and nothing to end it. In a process group of its own, whose parent is
 * in this one: the system stops nobody in a group that has no such parent, and
 * the tests may be running in one.
 */
static void
test_ctrl_z(void)
{
	struct timespec nap = { 0, 100000000 };
	struct own d;
	char rest[80];
	int status;

	own_paths(&d, "z");
	d.group = 1;
	if (own_start(&d) != 0)
		return;
	if (endpoint_rest(d.path, rest, sizeof(rest)) != 0)
		fail("a daemon to be halted did not start");
	(void)kill(d.pid, SIGTSTP);
	(void)kill(d.pid, SIGTTOU);
	(void)nanosleep(&nap, NULL);
	if (waitpid(d.pid, &status, WNOHANG | WUNTRACED) != 0)
		fail("Ctrl-Z halted the daemon");
	(void)kill(d.pid, SIGCONT);
	own_stop(&d);
}

/* The settings file is read again on every SIGUSR1, not only on the first. */
static void
test_a_reload(void)
{
	static const struct {
		const char *text, *packet;
	} steps[] = {
		{ "-s 5000\n", "write 2: 43 40\n" },
		{ "-s 2500\n", "write 2: 43 20\n" },
		{ "", "write 2: 43 80\n" }
	};
	struct own d;
	size_t i, mark;
	int fd;

	own_paths(&d, "r");
	settings_are(&d, "-s 10000\n");
	if (own_start(&d) != 0)
		return;
	if ((fd = own_client(&d)) != -1) {
		for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
			drain(d.out);
			mark = loghave;
			settings_are(&d, steps[i].text);
			(void)kill(d.pid, SIGUSR1);
			(void)send_frame(fd, T150_OP_KEEPALIVE, NULL, 0);
			expect_ok(fd, "a daemon that reloads went away");
			if (wait_for_after(d.out, steps[i].packet, mark) != 0)
				fail("a reload did not reach the wheel");
		}
		(void)close(fd);
	}
	own_stop(&d);
}

/*
 * One daemon to an endpoint, whose file nobody else can read, whatever the
 * umask, and which goes with the daemon.
 */
static void
test_the_endpoint_file(void)
{
	struct own d, second;
	struct stat before, after;
	mode_t was = umask(0);
	int status = 0, r;

	own_paths(&d, "e");
	r = own_start(&d);
	(void)umask(was);
	if (r != 0)
		return;
	if (endpoint_rest(d.path, second.path, sizeof(second.path)) != 0 ||
	    stat(d.path, &before) != 0)
		fail("a daemon did not publish its endpoint");
	else if ((before.st_mode & 0777) != 0600)
		fail("others can read the endpoint file");

	second = d;
	if (own_start(&second) == 0) {
		if (wait_for_after(second.out, "another crossover-wheeld "
		    "already has", 0) != 0) {
			fail("a second daemon took the endpoint of a first");
			(void)kill(second.pid, SIGKILL);
		}
		(void)waitpid(second.pid, &status, 0);
		(void)close(second.out);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 1)
			fail("a second daemon did not say it failed");
	}
	if (stat(d.path, &after) != 0 || after.st_ino != before.st_ino)
		fail("a second daemon touched the endpoint of a first");

	(void)kill(d.pid, SIGTERM);
	(void)waitpid(d.pid, &status, 0);
	if (stat(d.path, &after) == 0)
		fail("the endpoint file was left behind");
	own_stop(&d);
}

/* A second connection that never says hello is let go of after a while. */
static void
test_a_silent_second_client(void)
{
	struct own d;
	char token[T150_TOKEN_LEN + 1], c;
	unsigned short port;
	struct pollfd pfd;
	int fd, quiet = -1;

	own_paths(&d, "q");
	if (own_start(&d) != 0)
		return;
	if ((fd = own_client(&d)) != -1 && read_endpoint(d.path, &port, token,
	    sizeof(token)) == 0 && (quiet = connect_to(port)) != -1) {
		pfd.fd = quiet;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, OUTPUT_MS) != 1 || read(quiet, &c, 1) != 0)
			fail("a silent second client was kept");
		(void)close(quiet);
		(void)send_frame(fd, T150_OP_KEEPALIVE, NULL, 0);
		expect_ok(fd, "and the first one went with it");
	}
	if (fd != -1)
		(void)close(fd);
	own_stop(&d);
}

/*
 * A stop the wheel refused is still owed when another client comes, after the
 * one that left it or in place of it. The wheel here is the daemon's output,
 * and it refuses while nobody has the other end of the fifo open.
 */
static void
test_a_stop_still_owed(int displaced)
{
	struct timespec nap = { 0, 300 * 1000 * 1000 };
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	struct own d;
	char fifo[96];
	int fd, w, next = -1;

	own_paths(&d, displaced ? "o" : "p");
	(void)snprintf(fifo, sizeof(fifo), "%s.fifo", d.path);
	(void)unlink(fifo);
	if (mkfifo(fifo, 0600) == -1 ||
	    (d.out = open(fifo, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) == -1 ||
	    (w = open(fifo, O_WRONLY)) == -1) {
		fail("cannot make a fifo");
		return;
	}
	if (own_exec(&d, w) != 0)
		return;
	(void)close(w);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;
	if ((fd = own_client(&d)) != -1) {
		(void)send_frame(fd, T150_OP_EFFECT_UPLOAD, buf,
		    t150_proto_pack_effect(buf, sizeof(buf), &ef));
		expect_ok(fd, "a daemon with a fifo refused an upload");
		buf[0] = 0;
		buf[1] = 1;
		(void)send_frame(fd, T150_OP_EFFECT_START, buf, 2);
		expect_ok(fd, "a daemon with a fifo refused a start");
		if (wait_for(d.out, "write 4: 41 00 41 01\n") != 0)
			fail("the force did not start");
		drain(d.out);

		(void)close(d.out);
		if (displaced) {
			/* It gives way once it has been quiet for a while. */
			nap.tv_sec = T150_IN_USE_MS / 1000;
			(void)nanosleep(&nap, NULL);
			next = own_client(&d);
		}
		(void)close(fd);
		if (!displaced) {
			nap.tv_sec = 0;
			(void)nanosleep(&nap, NULL);
			next = own_client(&d);
		}
		d.out = open(fifo, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		loghave = 0;
		logbuf[0] = '\0';
		if (wait_for(d.out, "write 4: 41 00 00 01\n") != 0)
			fail(displaced ? "a stop was forgotten when a client "
			    "took the place of another" : "a stop was "
			    "forgotten when the next client came");
		if (next != -1)
			(void)close(next);
	}
	own_stop(&d);
	(void)unlink(fifo);
}

/*
 * One client taking the wheel from another that has a force on it. The options
 * hold for both, a wrong token takes nothing, and the one with the right token
 * finds the force stopped and its own gain on the wheel, not the 0 the first
 * had asked for.
 */
static void
test_a_handover(void)
{
	static const char *const options[] = {
		"write 2: 43 40\n",		/* half strength */
		"write 4: 40 11 ff 7f\n",	/* 540 degrees */
		"write 4: 40 03 19 00\n"	/* the spring, 25 of 100 */
	};
	struct timespec nap = { 0, 100 * 1000 * 1000 };
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	struct own d;
	char token[T150_TOKEN_LEN + 1];
	unsigned short port;
	uint64_t until;
	size_t i, mark;
	int fd, bad, next;

	own_paths(&d, "h");
	settings_are(&d, "-s 5000\n-r 540\n-a 2500\n");
	if (own_start(&d) != 0)
		return;
	if ((fd = own_client(&d)) == -1) {
		own_stop(&d);
		return;
	}
	for (i = 0; i < 2; i++)
		if (wait_for(d.out, options[i]) != 0)
			fail("an option did not reach the wheel");

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;
	(void)send_frame(fd, T150_OP_EFFECT_UPLOAD, buf,
	    t150_proto_pack_effect(buf, sizeof(buf), &ef));
	expect_ok(fd, "a daemon with options refused an upload");
	buf[0] = 0;
	buf[1] = 1;
	(void)send_frame(fd, T150_OP_EFFECT_START, buf, 2);
	expect_ok(fd, "a daemon with options refused a start");
	put_u32(buf, 0);
	(void)send_frame(fd, T150_OP_SET_GAIN, buf, 4);
	expect_ok(fd, "a daemon with options refused a gain");
	if (wait_for(d.out, "write 2: 43 00\n") != 0)
		fail("the first client's gain did not reach the wheel");

	/* There, and not using the wheel for long enough to give way. */
	until = now_ms() + T150_IN_USE_MS + 200;
	while (now_ms() < until) {
		(void)nanosleep(&nap, NULL);
		(void)send_frame(fd, T150_OP_KEEPALIVE, NULL, 0);
		expect_ok(fd, "a daemon with options went away");
	}

	if (read_endpoint(d.path, &port, token, sizeof(token)) == 0 &&
	    (bad = connect_to(port)) != -1) {
		token[0] = token[0] == '0' ? '1' : '0';
		(void)send_frame(bad, T150_OP_HELLO, (const uint8_t *)token,
		    T150_TOKEN_LEN);
		expect_err(bad, T150_ERR_BAD_TOKEN, "a wrong token was taken");
		(void)nanosleep(&nap, NULL);
		(void)send_frame(fd, T150_OP_KEEPALIVE, NULL, 0);
		expect_ok(fd, "a wrong token took the wheel");
		(void)close(bad);
	}

	drain(d.out);
	mark = loghave;
	if ((next = own_client(&d)) != -1) {
		if (wait_for_after(d.out, "write 4: 41 00 00 01\n", mark) != 0)
			fail("the force of a displaced client was left on");
		for (i = 0; i < sizeof(options) / sizeof(options[0]); i++)
			if (wait_for_after(d.out, options[i], mark) != 0)
				fail("a newcomer did not get its own settings");
		(void)close(next);
	}
	(void)close(fd);
	own_stop(&d);
}

/*
 * A settings file that cannot be read is said to be that, at the start and at
 * a reload, and the daemon goes on without it. The one here is a folder, since
 * a file nobody may read is read all the same by root.
 */
static void
test_settings_that_cannot_be_read(void)
{
	struct own d;

	own_paths(&d, "u");
	if (mkdir(d.settings, 0700) == -1) {
		fail("cannot make a folder for -c");
		return;
	}
	if (own_start(&d) == 0) {
		if (wait_for(d.out, "Is a directory, using the command "
		    "line") != 0 || wait_for(d.out, "read again on "
		    "SIGUSR1") != 0)
			fail("a settings file that cannot be read was not "
			    "said to be");
		(void)kill(d.pid, SIGUSR1);
		if (wait_for(d.out, "Is a directory, the settings stay") != 0)
			fail("nor at a reload");
		(void)rmdir(d.settings);
		own_stop(&d);
	}
}

int
main(void)
{
	char token[T150_TOKEN_LEN + 1];
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	unsigned short port;
	int pipefd[2], fd, status;
	pid_t pid;

	(void)snprintf(endpoint, sizeof(endpoint),
	    ENDPOINT_DIR "/socket_check.%ld.endpoint", (long)getpid());

	(void)mkdir(ENDPOINT_DIR, 0700);
	(void)unlink(endpoint);

	if (pipe(pipefd) == -1) {
		perror("pipe");
		return 1;
	}

	if ((pid = fork()) == -1) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		(void)close(pipefd[0]);
		if (dup2(pipefd[1], STDOUT_FILENO) == -1)
			_exit(127);
		(void)close(pipefd[1]);
		/*
		 * -n, because this test reads the packets out of the daemon's
		 * log. On macOS the daemon defaults to driving a real wheel
		 * and prints nothing, so without this every expectation below
		 * fails on a Mac and passes everywhere else.
		 */
		execl(DAEMON, "crossover-wheeld", "-n", "-e", endpoint,
		    (char *)NULL);
		_exit(127);
	}
	(void)close(pipefd[1]);

	if (read_endpoint(endpoint, &port, token, sizeof(token)) != 0) {
		fail("the daemon did not publish an endpoint");
		goto out;
	}
	{
		char rest[80];

		if (endpoint_rest(endpoint, rest, sizeof(rest)) != 0)
			fail("the daemon's endpoint file could not be read");
		else if (!is_version(rest))
			fail("a daemon without -c did not say its release, or "
			    "said more");
	}
	test_reload_line();
	test_settings_that_cannot_be_read();
	test_ctrl_z();
	test_a_reload();
	test_the_endpoint_file();
	test_a_silent_second_client();
	test_a_stop_still_owed(0);
	test_a_stop_still_owed(1);
	test_a_handover();
	/*
	 * The version gate, before anything else takes the client slot.
	 *
	 * consume() answers T150_ERR_BAD_VERSION and drops the connection
	 * rather than parsing a frame under a layout it does not speak, and
	 * that is the whole of what protects an older proxy left in a bottle
	 * if the wire format ever changes. Nothing reached it: every frame in
	 * this file carries T150_PROTO_VERSION.
	 *
	 * On a connection of its own and first, because the answer is followed
	 * by a hangup, and because only the established client reaches
	 * consume() at all: a second connection is pending and pend_hello
	 * drops a wrong version without a word, which is its own rule.
	 */
	{
		uint8_t bad[T150_PROTO_HDR_LEN + 4];
		uint8_t rb[T150_PROTO_HDR_LEN + 2];
		struct t150_proto_hdr h;
		struct pollfd pfd;
		int vfd;

		if ((vfd = connect_to(port)) == -1) {
			fail("cannot open a connection for the version gate");
		} else {
			h.magic = T150_PROTO_MAGIC;
			h.version = T150_PROTO_VERSION + 1;
			h.op = T150_OP_SET_GAIN;
			h.length = 4;
			(void)t150_proto_pack_hdr(bad, sizeof(bad), &h);
			memset(bad + T150_PROTO_HDR_LEN, 0, 4);
			if (write(vfd, bad, sizeof(bad)) != (ssize_t)sizeof(bad))
				fail("cannot send a wrong version");

			pfd.fd = vfd;
			pfd.events = POLLIN;
			if (poll(&pfd, 1, OUTPUT_MS) != 1 ||
			    read(vfd, rb, sizeof(rb)) != (ssize_t)sizeof(rb) ||
			    t150_proto_unpack_hdr(rb, sizeof(rb), &h) != 0 ||
			    h.op != T150_OP_ERROR ||
			    rb[T150_PROTO_HDR_LEN] != T150_ERR_BAD_VERSION)
				fail("a frame with the wrong version was not "
				    "refused with BAD_VERSION");
			(void)close(vfd);
			/* Let the daemon see the close before the real client. */
			{
				struct timespec ts = { 0, 300 * 1000 * 1000 };

				(void)nanosleep(&ts, NULL);
			}
		}
	}

	if ((fd = connect_to(port)) == -1) {
		fail("cannot connect to the daemon");
		goto out;
	}

	/* A wrong token is refused before anything can reach the wheel. */
	if (send_frame(fd, T150_OP_HELLO, (const uint8_t *)
	    "ffffffffffffffffffffffffffffffff", T150_TOKEN_LEN) != 0)
		fail("cannot send");
	else {
		uint8_t rb[T150_PROTO_HDR_LEN + 2];
		struct t150_proto_hdr hdr;
		struct pollfd pfd;

		pfd.fd = fd;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, OUTPUT_MS) != 1 ||
		    read(fd, rb, sizeof(rb)) != (ssize_t)sizeof(rb) ||
		    t150_proto_unpack_hdr(rb, sizeof(rb), &hdr) != 0 ||
		    hdr.op != T150_OP_ERROR ||
		    rb[T150_PROTO_HDR_LEN] != T150_ERR_BAD_TOKEN)
			fail("a wrong token was not refused");
	}

	if (send_frame(fd, T150_OP_HELLO, (const uint8_t *)token,
	    T150_TOKEN_LEN) != 0)
		fail("cannot send the token");
	expect_ok(fd, "the token was not accepted");

	put_u32(buf, 5000);
	if (send_frame(fd, T150_OP_SET_GAIN, buf, 4) != 0)
		fail("cannot set the gain");
	expect_ok(fd, "the gain was refused");
	if (wait_for(pipefd[0], "write 2: 43 40\n") != 0)
		fail("the gain packet did not reach the backend");

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.slot = 0;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	if (send_frame(fd, T150_OP_EFFECT_UPLOAD, buf,
	    t150_proto_pack_effect(buf, sizeof(buf), &ef)) != 0)
		fail("cannot upload");
	expect_ok(fd, "the upload was refused");
	if (wait_for(pipefd[0],
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n") != 0)
		fail("the upload did not reach the backend");

	buf[0] = 0;
	buf[1] = 1;
	if (send_frame(fd, T150_OP_EFFECT_START, buf, 2) != 0)
		fail("cannot start");
	expect_ok(fd, "the start was refused");
	if (wait_for(pipefd[0], "write 4: 41 00 41 01\n") != 0)
		fail("the start did not reach the backend");

	/*
	 * consume() has to find frames in a byte stream, and every frame above
	 * arrived whole in one write, which is the one shape it never has to
	 * work for. These two are the others: a frame dribbled a byte at a
	 * time, so the header itself is split across reads, and two frames in
	 * one write, so the second is only reachable through the leftover
	 * carry that follows the first.
	 */
	{
		uint8_t g[4];

		put_u32(g, 7500);
		if (send_frame_dribbled(fd, T150_OP_SET_GAIN, g, 4) != 0)
			fail("cannot dribble a frame");
		expect_ok(fd, "a frame split across reads was refused");
		if (wait_for(pipefd[0], "write 2: 43 60\n") != 0)
			fail("a frame split across reads did not reach the wheel");

		put_u32(g, 2500);
		if (send_two_frames(fd, T150_OP_KEEPALIVE, NULL, 0,
		    T150_OP_SET_GAIN, g, 4) != 0)
			fail("cannot send two frames at once");
		expect_ok(fd, "the first of two frames in one write");
		expect_ok(fd, "the second of two frames in one write");
		if (wait_for(pipefd[0], "write 2: 43 20\n") != 0)
			fail("the second of two frames in one write was lost");
	}

	/*
	 * Now go quiet while holding the socket open, which is what a frozen
	 * or crashed game looks like from here. The wheel is holding a full
	 * constant force, and nothing will tell the daemon otherwise, so the
	 * watchdog has to notice by itself.
	 */
	if (wait_for(pipefd[0], "write 4: 41 00 00 01\n") != 0)
		fail("the watchdog did not stop the effect");
	if (wait_for(pipefd[0], "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n") != 0)
		fail("the watchdog did not release the wheel");

	/*
	 * A second connection that never proves the token must not take the
	 * wheel. Anything on this machine can reach loopback, and displacing
	 * on the connection alone let any local process kill a game's force
	 * feedback whenever it liked.
	 */
	{
		int bad = connect_to(port);
		size_t mark;
		uint8_t g[4];
		struct timespec nap = { 0, 200 * 1000 * 1000 };

		if (bad == -1)
			fail("cannot open a second connection");

		/*
		 * Give the daemon a poll cycle to accept it, or the checks
		 * below race the accept and pass whatever the daemon does.
		 */
		(void)nanosleep(&nap, NULL);

		/*
		 * From here rather than from the start of the log. Both of
		 * these packets have already been written once by this run,
		 * the half gain by the first SET_GAIN and the full one by the
		 * hello, so searching from offset 0 returned at once without
		 * reading a byte and the two checks below asserted nothing.
		 * The file says so at wait_for_after, and these were the two
		 * places that fell into it.
		 */
		mark = loghave;

		/* Say nothing at all, then check the first client still works. */
		put_u32(g, 5000);
		if (send_frame(fd, T150_OP_SET_GAIN, g, 4) != 0)
			fail("the original client lost its socket");
		expect_ok(fd, "the original client was displaced by a silent peer");
		if (wait_for_after(pipefd[0], "write 2: 43 40\n", mark) != 0)
			fail("the original client's gain did not reach the wheel");

		/* A wrong token is refused and buys nothing either. */
		mark = loghave;
		if (send_frame(bad, T150_OP_HELLO, (const uint8_t *)
		    "ffffffffffffffffffffffffffffffff", T150_TOKEN_LEN) != 0)
			fail("cannot send a bad token");
		put_u32(g, 10000);
		if (send_frame(fd, T150_OP_SET_GAIN, g, 4) != 0)
			fail("the original client lost its socket");
		expect_ok(fd, "a bad token displaced the original client");
		if (wait_for_after(pipefd[0], "write 2: 43 80\n", mark) != 0)
			fail("the original client stopped reaching the wheel");

		(void)close(bad);
	}

	/*
	 * A newcomer with the right token does take over, and the wheel's
	 * input has to survive the handover. The newcomer opens it as part of
	 * proving itself, so a daemon that then closed the outgoing session's
	 * input would hand the replacement a wheel that renders nothing.
	 */
	{
		struct timespec settle = { 0, 300 * 1000 * 1000 };
		struct timespec idle = { T150_IN_USE_MS / 1000 + 1, 0 };
		uint64_t went_ms;
		int good, mute, early;
		size_t mark;

		/*
		 * Not while the original client is using the wheel, which it
		 * did a moment ago. A launcher or the game controller panel
		 * creating the wheel's device says the same HELLO, and it used
		 * to take the wheel from a game in the middle of a race.
		 */
		if ((early = connect_to(port)) == -1)
			fail("cannot open a connection while the wheel is in use");
		if (send_frame(early, T150_OP_HELLO, (const uint8_t *)token,
		    T150_TOKEN_LEN) != 0)
			fail("cannot send the token while the wheel is in use");
		expect_err(early, T150_ERR_DEVICE_SEIZED,
		    "a newcomer took the wheel from a client using it");
		(void)close(early);
		put_u32(buf, 10000);
		if (send_frame(fd, T150_OP_SET_GAIN, buf, 4) != 0)
			fail("the original client lost its socket");
		expect_ok(fd, "the original client lost the wheel to a refused "
		    "newcomer");

		/* Quiet for longer than T150_IN_USE_MS, so it may be taken. */
		(void)nanosleep(&idle, NULL);

		/*
		 * Behind a connection that is waiting and says nothing. Only
		 * one newcomer is held at a time, and the one held used to
		 * keep its place for two seconds and turn the next away, so
		 * a game creating the wheel then never got force feedback:
		 * the proxy asks once. The silent one has to give way.
		 */
		if ((mute = connect_to(port)) == -1)
			fail("cannot open a silent connection");
		(void)nanosleep(&settle, NULL);

		mark = strlen(logbuf);
		if ((good = connect_to(port)) == -1)
			fail("cannot open a third connection");

		if (send_frame(good, T150_OP_HELLO, (const uint8_t *)token,
		    T150_TOKEN_LEN) != 0)
			fail("cannot send the token on the new connection");
		expect_ok(good, "the newcomer's token was refused");

		if (wait_for_after(pipefd[0], "write 2: 42 04\n", mark) != 0)
			fail("the newcomer did not open the wheel's input");
		(void)close(mute);

		/*
		 * Drive something through the new session before judging the
		 * input. Its packet lands after everything the handover
		 * emits, so reaching it means any stray close has arrived
		 * too and the absence below is real rather than early.
		 */
		put_u32(buf, 10000);
		if (send_frame(good, T150_OP_SET_GAIN, buf, 4) != 0)
			fail("the newcomer lost its socket");
		expect_ok(good, "the newcomer could not set the gain");
		if (wait_for_after(pipefd[0], "write 2: 43 80\n", mark) != 0)
			fail("the newcomer's gain did not reach the wheel");

		if (strstr(logbuf + mark, "write 2: 42 00\n") != NULL)
			fail("the handover closed the wheel's input");

		/*
		 * And a client that simply goes away leaves the wheel safe.
		 *
		 * main.c calls t150_session_end on the read that returns zero,
		 * and nothing here asserted it: daemon_check covers the
		 * function and cannot see the call site, so deleting the call
		 * from the poll loop passed the whole suite. A game that quits
		 * while an effect is playing would then hold its force for up
		 * to the watchdog instead of being released at once.
		 *
		 * Something has to be playing for the release to be visible,
		 * so this session gets an effect of its own first.
		 */
		mark = loghave;
		memset(&ef, 0, sizeof(ef));
		ef.kind = T150_EFFECT_CONSTANT;
		ef.slot = 1;
		ef.duration = T150_DURATION_INFINITE;
		ef.direction = 9000;
		ef.gain = T150_DI_MAX;
		ef.u.constant.magnitude = 10000;
		if (send_frame(good, T150_OP_EFFECT_UPLOAD, buf,
		    t150_proto_pack_effect(buf, sizeof(buf), &ef)) != 0)
			fail("the newcomer could not upload");
		expect_ok(good, "the newcomer's upload was refused");
		buf[0] = 1;
		buf[1] = 1;
		if (send_frame(good, T150_OP_EFFECT_START, buf, 2) != 0)
			fail("the newcomer could not start");
		expect_ok(good, "the newcomer's start was refused");
		if (wait_for_after(pipefd[0], "write 4: 41 01 41 01\n", mark) != 0)
			fail("the newcomer's effect never played");

		mark = loghave;
		went_ms = now_ms();
		(void)close(good);

		/*
		 * The stop for the slot that was playing, then the autocenter
		 * pair. The input stays open, deliberately: the daemon holds
		 * the wheel until it is itself leaving, and closing it here
		 * would rest the pedals at maximum for the next game.
		 */
		if (wait_for_after(pipefd[0], "write 4: 41 01 00 01\n"
		    "write 4: 40 03 00 00\n"
		    "write 4: 40 04 00 00\n", mark) != 0)
			fail("a client going away did not leave the wheel safe");
		if (strstr(logbuf + mark, "write 2: 42 00\n") != NULL)
			fail("a client going away closed the wheel's input");

		/*
		 * And it has to be the disconnect that did it rather than the
		 * watchdog noticing the silence afterwards. Both produce the
		 * same packets, so only the timing tells them apart: the read
		 * of end of file is immediate and the watchdog is a whole
		 * T150_WATCHDOG_MS away. Without this the test passed with the
		 * t150_session_end call deleted from the poll loop, which is
		 * the regression it exists to catch.
		 */
		if (now_ms() - went_ms >= T150_WATCHDOG_MS)
			fail("the wheel was released by the watchdog rather "
			    "than by the client going away");
	}

	(void)close(fd);

	/*
	 * A hangup has to leave the wheel safe too. The documented way to run
	 * the daemon is in a terminal, and closing that terminal sends one:
	 * dying without the safe state leaves the wheel holding whatever
	 * force it was last given, with its input still open so it does not
	 * even fall back to its own autocenter.
	 */
	{
		size_t mark;

		drain(pipefd[0]);
		mark = loghave;
		(void)kill(pid, SIGHUP);
		if (wait_for_after(pipefd[0], "write 4: 40 03 00 00\n"
		    "write 4: 40 04 00 00\n"
		    "write 2: 42 00\n", mark) != 0)
			fail("a hangup did not leave the wheel safe");
	}

out:
	(void)kill(pid, SIGTERM);
	(void)waitpid(pid, &status, 0);
	(void)close(pipefd[0]);
	(void)unlink(endpoint);
	{
		char lock[80];

		(void)snprintf(lock, sizeof(lock), "%s.lock", endpoint);
		(void)unlink(lock);
	}

	if (failures != 0) {
		fprintf(stderr, "socket_check: %d failure(s)\n", failures);
		fprintf(stderr, "daemon said:\n%s", logbuf);
		return 1;
	}

	printf("socket_check: ok\n");
	return 0;
}
