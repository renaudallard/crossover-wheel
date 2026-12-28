/*
 * client.c - the proxy's end of the connection to the daemon.
 *
 * Finds the endpoint the daemon published, connects to loopback, and speaks
 * the protocol. Also runs the keepalive, which is not optional: the daemon
 * treats silence as a crashed game and releases the wheel, so a game holding
 * one steady force and calling nothing would otherwise lose it after half a
 * second.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <winsock2.h>
#include <ws2tcpip.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "proxy.h"

/* Comfortably inside T150_WATCHDOG_MS, with room for a scheduling hiccup. */
#define KEEPALIVE_MS	150

static CRITICAL_SECTION lock;
static SOCKET sock = INVALID_SOCKET;
static int keepalive_running;
static int started;
static int online;
/*
 * Bumped on every successful connect. An effect object compares it against
 * its own copy to notice that the daemon it uploaded to is not the daemon it
 * is talking to now, which happens whenever crossover-wheeld is restarted
 * under a running game.
 */
static unsigned int generation;
/*
 * Both of those in one word, the generation above a bit that says online, for
 * a reader that does not wait: the lock is held for as long as the daemon
 * takes to answer. Written with it held.
 */
static volatile LONG link_word;
/* Not before this tick, so a failing reconnect cannot become a spin. */
static ULONGLONG next_connect_ms;
#define RECONNECT_MS	1000
/* How long a game's thread waits for the daemon, to connect or to answer. */
#define PATIENCE_MS	(T150_WATCHDOG_MS / 2)

static int	connect_locked(void);

/*
 * T150_DEBUG speaks to stderr and OutputDebugString, which is enough from a
 * terminal and nothing at all from a game Steam relaunched, whose stderr
 * goes nowhere anyone can see. T150_LOG names a file to append the same
 * lines to, opened per line so any number of bottle processes can share it.
 * Either variable alone is enough to turn logging on.
 */
void
t150_log(const char *fmt, ...)
{
	static int checked, wanted, havelog;
	static char logpath[MAX_PATH];
	char buf[512], v[4] = "";
	va_list ap;
	DWORD len;
	int n;

	if (!checked) {
		checked = 1;
		wanted = GetEnvironmentVariableA("T150_DEBUG", v,
		    sizeof(v)) > 0 && strcmp(v, "0") != 0;
		len = GetEnvironmentVariableA("T150_LOG", logpath,
		    sizeof(logpath));
		havelog = len > 0 && len < sizeof(logpath);
	}
	if (!wanted && !havelog)
		return;

	n = snprintf(buf, sizeof(buf), "t150-dinput8: ");
	va_start(ap, fmt);
	(void)vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
	va_end(ap);

	if (wanted) {
		OutputDebugStringA(buf);
		fprintf(stderr, "%s", buf);
	}
	if (havelog) {
		FILE *fp = fopen(logpath, "a");

		if (fp != NULL) {
			(void)fputs(buf, fp);
			(void)fclose(fp);
		}
	}
}

/*
 * Where the daemon publishes its port and token.
 *
 * T150_ENDPOINT wins, because an installer knows exactly where it put
 * things. The guesses below go through Z:, Wine's mapping of the whole host
 * filesystem, to the daemon's place under a macOS home directory.
 */
/*
 * What call_locked() distinguishes. A refusal is the daemon answering an
 * error, which leaves the connection perfectly usable; a failure is the
 * transport breaking, which does not.
 */
#define CALL_FAILED	(-1)
#define CALL_REFUSED	1

/* What the daemon refused last with. Lock held. */
static uint8_t refused_with;

/* Fill out with the endpoint in one home folder; 0 only if it exists. */
static int
endpoint_in(const char *home, char *out, size_t outlen)
{
	if ((size_t)snprintf(out, outlen,
	    "%s\\Library\\Application Support\\t150ffb\\endpoint", home) >=
	    outlen)
		return -1;
	if (GetFileAttributesA(out) == INVALID_FILE_ATTRIBUTES)
		return -1;

	return 0;
}

/* The same for the home of somebody by that name on the Mac. */
static int
endpoint_under(const char *name, char *out, size_t outlen)
{
	char home[MAX_PATH];

	if ((size_t)snprintf(home, sizeof(home), "Z:\\Users\\%s", name) >=
	    sizeof(home))
		return -1;

	return endpoint_in(home, out, outlen);
}

static int
endpoint_path(char *out, size_t outlen)
{
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char user[256], home[MAX_PATH];
	DWORD n;
	int found = -1;

	/*
	 * GetEnvironmentVariableA returns the size it needed, not the size it
	 * wrote, when the buffer is too small, and it leaves the buffer
	 * untouched. Treating that as success handed an uninitialised path to
	 * fopen.
	 */
	n = GetEnvironmentVariableA("T150_ENDPOINT", out, (DWORD)outlen);
	if (n > 0 && n < outlen)
		return 0;

	/*
	 * Wine says whose home it runs in, and that is where the daemon of the
	 * same person puts it. It is written as the kernel has paths,
	 * \??\Z:\Users\name, which the rest of Windows takes with \\?\.
	 */
	n = GetEnvironmentVariableA("WINEHOMEDIR", home, (DWORD)sizeof(home));
	if (n > 0 && n < sizeof(home) && strncmp(home, "\\??\\", 4) == 0) {
		home[1] = '\\';
		if (endpoint_in(home, out, outlen) == 0)
			return 0;
	}

	/*
	 * The rest is for a Wine that does not say.
	 *
	 * The USERNAME guess only holds outside CrossOver: a bottle's Windows
	 * user is named "crossover" whoever owns the Mac, which test 17's log
	 * proved by watching the proxy look in Z:\Users\crossover. So the
	 * guess is checked against the filesystem, and when it misses, every
	 * home under Z:\Users is tried, because the one running the daemon
	 * has the endpoint file and the others have nothing. Shared is no
	 * home, and anybody can put a file there.
	 *
	 * Bounded the same way as the read above, and for the same reason: a
	 * variable that did not fit returns the size it needed and leaves the
	 * buffer untouched, so testing only for non-zero would hand an
	 * uninitialised path on to snprintf.
	 */
	n = GetEnvironmentVariableA("USERNAME", user, (DWORD)sizeof(user));
	if (n > 0 && n < sizeof(user) && endpoint_under(user, out, outlen) == 0)
		return 0;

	if ((h = FindFirstFileA("Z:\\Users\\*", &fd)) == INVALID_HANDLE_VALUE)
		return -1;
	do {
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			continue;
		if (strcmp(fd.cFileName, ".") == 0 ||
		    strcmp(fd.cFileName, "..") == 0 ||
		    strcmp(fd.cFileName, "Shared") == 0)
			continue;
		if (endpoint_under(fd.cFileName, out, outlen) == 0) {
			found = 0;
			break;
		}
	} while (FindNextFileA(h, &fd));
	FindClose(h);

	return found;
}

static int
read_endpoint(unsigned short *port, char *token, size_t tokenlen)
{
	char path[MAX_PATH], line[64];
	unsigned long p;
	FILE *fp;

	if (endpoint_path(path, sizeof(path)) != 0) {
		t150_log("no endpoint under Z:\\Users, is crossover-wheeld "
		    "running? staying out of the way\n");
		return -1;
	}
	if ((fp = fopen(path, "r")) == NULL) {
		t150_log("no endpoint at %s, staying out of the way\n", path);
		return -1;
	}

	if (fgets(line, sizeof(line), fp) == NULL ||
	    (p = strtoul(line, NULL, 10)) == 0 || p > 0xffff ||
	    fgets(token, (int)tokenlen, fp) == NULL) {
		(void)fclose(fp);
		return -1;
	}
	(void)fclose(fp);

	token[strcspn(token, "\r\n")] = '\0';
	if (strlen(token) != T150_TOKEN_LEN)
		return -1;
	*port = (unsigned short)p;

	return 0;
}

/*
 * A setting the menu bar application keeps beside the endpoint, in a file of
 * its own name holding one word: the first line, without its newline. That
 * folder is reached the way the endpoint is, so a setting made once on the
 * Mac reaches every bottle without anything written into one. Returns 0 and
 * fills out, -1 when there is no such file.
 */
int
t150_client_setting(const char *name, char *out, size_t outlen)
{
	char path[MAX_PATH], *a, *b, *sep;
	size_t n;
	FILE *fp;

	if (outlen == 0 || endpoint_path(path, sizeof(path)) != 0)
		return -1;
	a = strrchr(path, '\\');
	b = strrchr(path, '/');
	sep = a == NULL || (b != NULL && b > a) ? b : a;
	if (sep == NULL)
		return -1;
	n = (size_t)(sep + 1 - path);
	if ((size_t)snprintf(path + n, sizeof(path) - n, "%s", name) >=
	    sizeof(path) - n)
		return -1;

	if ((fp = fopen(path, "r")) == NULL)
		return -1;
	if (fgets(out, (int)outlen, fp) == NULL) {
		(void)fclose(fp);
		return -1;
	}
	(void)fclose(fp);
	out[strcspn(out, "\r\n")] = '\0';

	return 0;
}

/* Send a whole frame and read the single reply it earns. Lock held. */
static int
call_locked(uint8_t op, const void *payload, size_t len)
{
	uint8_t buf[T150_PROTO_HDR_LEN + T150_PROTO_MAX_PAYLOAD];
	struct t150_proto_hdr hdr;
	size_t n, off;
	int r;

	if (sock == INVALID_SOCKET || len > T150_PROTO_MAX_PAYLOAD)
		return CALL_FAILED;

	hdr.magic = T150_PROTO_MAGIC;
	hdr.version = T150_PROTO_VERSION;
	hdr.op = op;
	hdr.length = (uint16_t)len;

	if ((n = t150_proto_pack_hdr(buf, sizeof(buf), &hdr)) == 0)
		return CALL_FAILED;
	if (len > 0)
		memcpy(buf + n, payload, len);
	n += len;

	for (off = 0; off < n; off += (size_t)r) {
		r = send(sock, (const char *)buf + off, (int)(n - off), 0);
		if (r <= 0)
			return CALL_FAILED;
	}

	for (off = 0; off < T150_PROTO_HDR_LEN; off += (size_t)r) {
		r = recv(sock, (char *)buf + off,
		    (int)(T150_PROTO_HDR_LEN - off), 0);
		if (r <= 0)
			return CALL_FAILED;
	}
	if (t150_proto_unpack_hdr(buf, T150_PROTO_HDR_LEN, &hdr) != 0)
		return CALL_FAILED;

	for (off = 0; off < hdr.length; off += (size_t)r) {
		r = recv(sock, (char *)buf + off, (int)(hdr.length - off), 0);
		if (r <= 0)
			return CALL_FAILED;
	}

	if (hdr.op != T150_OP_OK) {
		refused_with = hdr.length >= 2 ? buf[0] : T150_ERR_NONE;
		t150_log("daemon refused op %u with error %u\n", op,
		    refused_with);
		return CALL_REFUSED;
	}

	return 0;
}

static void
note_link(void)
{
	link_word = (LONG)(generation << 1 | (online ? 1u : 0u));
}

static void
drop_locked(void)
{
	if (sock != INVALID_SOCKET) {
		(void)closesocket(sock);
		sock = INVALID_SOCKET;
	}
	online = 0;
	note_link();
}

int
t150_client_call(uint8_t op, const void *payload, size_t len)
{
	int r;

	EnterCriticalSection(&lock);

	/*
	 * A dead socket used to stay dead. t150_client_start is reachable only
	 * from di_CreateDevice, which a game does not call again for a device
	 * it already holds, so restarting the daemon under a running game cost
	 * that game its force feedback until it was restarted too. The tester
	 * hit this on every comparison he ran for us.
	 *
	 * Rate limited, because reconnecting takes the wheel from whoever else
	 * has it and a game that keeps asking must not turn that into a fight.
	 */
	if (sock == INVALID_SOCKET) {
		ULONGLONG now = GetTickCount64();

		if (now >= next_connect_ms) {
			next_connect_ms = now + RECONNECT_MS;
			(void)connect_locked();
		}
	}

	r = call_locked(op, payload, len);
	/*
	 * Only a transport failure costs the connection. The daemon answers
	 * an error rather than hanging up precisely so a game can carry on,
	 * and dropping the socket here threw that away: the daemon stops
	 * every effect of a client that goes, so one refused effect cost the
	 * game all of them.
	 */
	if (r == CALL_FAILED)
		drop_locked();
	LeaveCriticalSection(&lock);

	return r == 0 ? 0 : -1;
}

int
t150_client_send(uint8_t op, const void *payload, size_t len,
    unsigned int *gen)
{
	int r;

	EnterCriticalSection(&lock);
	*gen = generation;
	r = sock == INVALID_SOCKET ? CALL_FAILED :
	    call_locked(op, payload, len);
	if (r == CALL_FAILED)
		drop_locked();
	LeaveCriticalSection(&lock);

	return r == CALL_FAILED ? -1 : r;
}

/*
 * The keepalive runs for the life of the process, and there is nowhere to stop
 * it from. The only teardown hook a DLL has is DllMain, which holds the loader
 * lock, so waiting on a thread there deadlocks; a game on its way out is
 * exactly the case the daemon's watchdog exists for, and it releases the wheel
 * half a second later whatever this thread does.
 *
 * It knows nothing about whether the game is still running its frame loop,
 * which is the limit of what the watchdog can protect against: a game whose
 * logic thread deadlocks keeps it fed for as long as the process is scheduled,
 * and whatever force it had commanded stays on the wheel. Gating this on
 * recent DirectInput activity would tell a hung game from a live one for most
 * games and bring back the regression this thread was added for in the rest,
 * which is a game holding one steady force and calling nothing. Nothing has
 * measured which games are which. See the watchdog note in t150/proto.h.
 */
static DWORD WINAPI
keepalive_main(LPVOID arg)
{
	(void)arg;

	for (;;) {
		Sleep(KEEPALIVE_MS);

		EnterCriticalSection(&lock);
		if (sock != INVALID_SOCKET &&
		    call_locked(T150_OP_KEEPALIVE, NULL, 0) != 0)
			drop_locked();
		LeaveCriticalSection(&lock);
	}

	/* Not reached. */
	return 0;
}

/*
 * A connection to that port, or INVALID_SOCKET.
 *
 * Bounded like the calls that follow, because the caller is the game's own
 * thread. A daemon that hangs with its queue full does not refuse a connect:
 * the kernel keeps trying for it, and the game froze for as long.
 */
static SOCKET
reach(unsigned short port)
{
	struct timeval tv = { 0, PATIENCE_MS * 1000 };
	struct sockaddr_in sa;
	u_long on = 1, off = 0;
	fd_set done, failed;
	SOCKET s;

	if ((s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == INVALID_SOCKET)
		return INVALID_SOCKET;

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = htons(port);

	FD_ZERO(&done);
	FD_ZERO(&failed);
	FD_SET(s, &done);
	FD_SET(s, &failed);
	if (ioctlsocket(s, FIONBIO, &on) == 0 &&
	    (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0 ||
	    (WSAGetLastError() == WSAEWOULDBLOCK &&
	    select(0, NULL, &done, &failed, &tv) == 1 &&
	    FD_ISSET(s, &done))) && ioctlsocket(s, FIONBIO, &off) == 0)
		return s;
	(void)closesocket(s);

	return INVALID_SOCKET;
}

/*
 * Connect, say hello, and start the keepalive. Called the first time a game
 * asks about a device rather than from DllMain, where creating a thread is
 * not allowed.
 */
/* The connect itself, for a caller that already holds the lock. */
static int
connect_locked(void)
{
	char token[T150_TOKEN_LEN + 1];
	unsigned short port;
	WSADATA wsa;
	DWORD tv;
	int one, r, ok = 0;

	if (online)
		return 0;
	if (!started) {
		/*
		 * The lock is the caller's, as the comment above says and as
		 * every other exit from this function assumes. Releasing it
		 * here as well, which is what this did, left it released twice
		 * for one enter: a leftover from when this code was the body
		 * of t150_client_start and took the lock itself.
		 */
		if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
			return -1;
		started = 1;
	}

	if (read_endpoint(&port, token, sizeof(token)) != 0)
		goto out;
	if ((sock = reach(port)) == INVALID_SOCKET) {
		t150_log("cannot reach the daemon on port %u\n", port);
		goto out;
	}

	/*
	 * Bound the round trip. A call is a blocking send and two blocking
	 * receives, on the thread the game is waiting on for all but the
	 * updates effect.c hands to a thread of its own, and winsock waits for
	 * ever by default, so a peer that stopped reading without closing
	 * would park the game's frame indefinitely. Freezing the game
	 * rather than degrading is the exact failure this proxy exists to
	 * avoid: it is the first of the five seams ARCHITECTURE.md lists
	 * against putting a bus driver in the bottle.
	 *
	 * Shorter than the daemon's watchdog, so a stall is noticed before the
	 * wheel is released for it, and long enough that an ordinary reply is
	 * never in danger. A timeout goes through drop_locked rather than
	 * being retried, because a late reply would arrive against the next
	 * call and desynchronise the stream; the reconnect in t150_client_call
	 * then re-establishes the session.
	 */
	/*
	 * Nagle has nothing to hold back while the protocol stays a strict
	 * ping pong, because one frame is outstanding at a time and the
	 * daemon's reply carries the acknowledgement. It has something the
	 * moment a frame does not leave in one segment, and then the tail
	 * waits for a delayed acknowledgement rather than for the daemon.
	 * That is a stall measured in tens of milliseconds on a path whose
	 * whole budget is four, so the option goes on and the case cannot
	 * arise.
	 */
	one = 1;
	(void)setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&one,
	    sizeof(one));

	tv = PATIENCE_MS;
	(void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv,
	    sizeof(tv));
	(void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv,
	    sizeof(tv));
	if ((r = call_locked(T150_OP_HELLO, token, T150_TOKEN_LEN)) != 0) {
		t150_log("%s\n", r == CALL_FAILED ?
		    "the daemon did not answer our hello" :
		    refused_with == T150_ERR_DEVICE_SEIZED ?
		    "another program is using the wheel" :
		    "the daemon would not take our token");
		goto out;
	}

	/*
	 * One for the process, and its handle is closed straight away because
	 * nothing ever waits on it. Closing a thread handle does not end the
	 * thread.
	 */
	if (!keepalive_running) {
		HANDLE th;

		/*
		 * Pin the module first. The thread below runs for the life of
		 * the process and there is nowhere to stop it from, because a
		 * DLL's only teardown hook is DllMain and waiting on a thread
		 * under the loader lock deadlocks. That reasoning covers the
		 * process ending; it does not cover the module being unloaded
		 * while the process carries on.
		 *
		 * Nothing here held a reference against that, and the proxy
		 * hands the verdict to a DLL that knows nothing about this
		 * thread: DllCanUnloadNow forwards to the chained builtin. A
		 * program that loads dinput8 with LoadLibrary, plays, releases
		 * everything and calls FreeLibrary would unmap the code this
		 * thread is sitting in, and up to KEEPALIVE_MS later it wakes
		 * in freed address space.
		 *
		 * Pinning is the honest answer rather than refusing to unload:
		 * this really cannot be unloaded once the thread exists.
		 */
		HMODULE self = NULL;

		(void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN |
		    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
		    (LPCWSTR)(void *)&keepalive_main, &self);

		th = CreateThread(NULL, 0, keepalive_main, NULL, 0, NULL);
		if (th != NULL) {
			keepalive_running = 1;
			(void)CloseHandle(th);
		}
	}

	online = 1;
	ok = 1;
	generation++;
	note_link();
	t150_log("connected to the daemon on port %u\n", port);

out:
	if (!ok)
		drop_locked();

	return ok ? 0 : -1;
}

/*
 * Whether a daemon is listening, asked without saying anything to it.
 *
 * Enumeration needs the answer and nothing else: it decides whether to offer
 * the wheel as a force feedback device, and it may run in a process that will
 * never create one. Asking with a full connect was asking with the token, and
 * the token is exactly what authorises the daemon to displace whoever holds
 * the wheel, so a second DirectInput program merely listing devices threw the
 * running game off it.
 *
 * A connect that says nothing cannot do that. The daemon gives it the pending
 * slot, waits PEND_MS for a HELLO that never comes and drops it, having
 * written nothing to the wheel on its account; and where no client is
 * connected at all it takes the client slot and is let go the same way, since
 * a session that never reached the wheel is owed nothing on the way out.
 */
static int
t150_client_probe(void)
{
	char token[T150_TOKEN_LEN + 1];
	unsigned short port;
	WSADATA wsa;
	SOCKET s;

	if (!started) {
		if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
			return -1;
		started = 1;
	}
	if (read_endpoint(&port, token, sizeof(token)) != 0)
		return -1;
	if ((s = reach(port)) == INVALID_SOCKET)
		return -1;
	(void)closesocket(s);

	return 0;
}

int
t150_client_listening(void)
{
	int r;

	EnterCriticalSection(&lock);
	/* Already talking to one is the same answer and costs nothing. */
	r = online ? 0 : t150_client_probe();
	LeaveCriticalSection(&lock);

	return r;
}

int
t150_client_start(void)
{
	int r;

	/*
	 * Not rate limited, deliberately, and it was for a while.
	 *
	 * The limiter belongs to t150_client_call, which is retried on the
	 * game's next frame, so a refusal there costs one frame. This is
	 * asked once by di_CreateDevice and the answer is never revisited: a
	 * -1 hands the game the raw Wine device and there is no second
	 * chance, so a limiter that happened to be closed at that moment cost
	 * the whole session its force feedback. Any reconnect attempt in
	 * t150_client_call closes it, and a daemon being restarted is exactly
	 * when one happens: the keepalive drops the dead socket, and the
	 * game's next call tries again.
	 *
	 * What the limiter was extended to here for was enumeration asking as
	 * fast as it liked, and enumeration does not ask any more:
	 * t150_client_listening probes without proving the token, so it
	 * cannot displace anybody however often it runs.
	 */
	EnterCriticalSection(&lock);
	r = connect_locked();
	LeaveCriticalSection(&lock);

	return r;
}

unsigned int
t150_client_state(int *up)
{
	unsigned int w = (unsigned int)link_word;

	if (up != NULL)
		*up = (w & 1) != 0;

	return w >> 1;
}

/*
 * Called from DllMain, so it does nothing that can block or load anything.
 *
 * There is no matching teardown, and the one that used to be here was never
 * called: DllMain's detach deliberately does nothing, because the loader lock
 * is held there and the keepalive thread cannot be waited on under it. The
 * thread pins the module for the same reason, so the only way out is the
 * process ending, and a critical section deleted on the way out of a process
 * buys nobody anything. A function nothing calls reads as though teardown
 * happens.
 */
void	t150_client_init_lock(void);

void
t150_client_init_lock(void)
{
	InitializeCriticalSection(&lock);
}
