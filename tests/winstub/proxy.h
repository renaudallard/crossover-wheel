/*
 * proxy.h - fake Windows, for running src/dll/leds.c on any machine.
 *
 * tests/leds_check.c builds a copy of leds.c with this directory first on its
 * include path, so the proxy.h it asks for is this one: the few types and
 * calls leds.c names, declared as mingw-w64's own headers declare them, and
 * the proxy's own functions it calls, which the test implements. Like
 * tests/stubs, a name is added here from the compiler's error and the real
 * header, never from the code that wants it. The real build compiles leds.c
 * against the real headers, which is what holds the two together.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_WINSTUB_PROXY_H
#define T150_WINSTUB_PROXY_H

#include <stddef.h>
#include <stdint.h>

#include "t150/proto.h"

#define WINAPI
#define FALSE		0

typedef uint32_t		DWORD;
typedef int32_t			LONG;
typedef int			WINBOOL;
typedef unsigned long long	ULONGLONG;
typedef size_t			SIZE_T;
typedef void			*HANDLE;
typedef void			*PVOID;
typedef void			*LPVOID;
typedef const void		*LPCVOID;
typedef const char		*LPCSTR;
typedef DWORD			*LPDWORD;
typedef void			*LPSECURITY_ATTRIBUTES;

/* winnt.h: SECTION_MAP_READ, and memoryapi.h's FILE_MAP_READ */
#define FILE_MAP_READ	0x0004

/* winnt.h, without the fields leds.c does not read */
typedef struct _MEMORY_BASIC_INFORMATION {
	PVOID	BaseAddress;
	PVOID	AllocationBase;
	DWORD	AllocationProtect;
	SIZE_T	RegionSize;
	DWORD	State;
	DWORD	Protect;
	DWORD	Type;
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;

/* dinput.h */
typedef struct DIEFFESCAPE {
	DWORD	dwSize;
	DWORD	dwCommand;
	LPVOID	lpvInBuffer;
	DWORD	cbInBuffer;
	LPVOID	lpvOutBuffer;
	DWORD	cbOutBuffer;
} DIEFFESCAPE, *LPDIEFFESCAPE;

/* minwinbase.h */
typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(LPVOID lpThreadParameter);

/*
 * synchapi.h's slim reader writer lock. One thread of the test touches it at
 * a time, by the way the test steps, so it locks nothing.
 */
typedef struct { void *Ptr; } SRWLOCK, *PSRWLOCK;
#define SRWLOCK_INIT	{ 0 }

static inline void AcquireSRWLockExclusive(PSRWLOCK l) { (void)l; }
static inline void ReleaseSRWLockExclusive(PSRWLOCK l) { (void)l; }
static inline void AcquireSRWLockShared(PSRWLOCK l) { (void)l; }
static inline void ReleaseSRWLockShared(PSRWLOCK l) { (void)l; }

/* The interlocked calls, as GCC's builtins with Windows' answers. */
static inline LONG
InterlockedExchange(LONG volatile *p, LONG v)
{
	return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}

static inline LONG
InterlockedIncrement(LONG volatile *p)
{
	return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST);
}

static inline LONG
InterlockedCompareExchange(LONG volatile *p, LONG v, LONG cmp)
{
	(void)__atomic_compare_exchange_n(p, &cmp, v, 0, __ATOMIC_SEQ_CST,
	    __ATOMIC_SEQ_CST);
	return cmp;
}

ULONGLONG WINAPI GetTickCount64(void);
void	WINAPI Sleep(DWORD dwMilliseconds);
HANDLE	WINAPI OpenFileMappingA(DWORD dwDesiredAccess, WINBOOL bInheritHandle,
	    LPCSTR lpName);
LPVOID	WINAPI MapViewOfFile(HANDLE hFileMappingObject, DWORD dwDesiredAccess,
	    DWORD dwFileOffsetHigh, DWORD dwFileOffsetLow,
	    SIZE_T dwNumberOfBytesToMap);
WINBOOL	WINAPI UnmapViewOfFile(LPCVOID lpBaseAddress);
WINBOOL	WINAPI CloseHandle(HANDLE hObject);
SIZE_T	WINAPI VirtualQuery(LPCVOID lpAddress,
	    PMEMORY_BASIC_INFORMATION lpBuffer, SIZE_T dwLength);
HANDLE	WINAPI CreateThread(LPSECURITY_ATTRIBUTES lpThreadAttributes,
	    SIZE_T dwStackSize, LPTHREAD_START_ROUTINE lpStartAddress,
	    LPVOID lpParameter, DWORD dwCreationFlags, LPDWORD lpThreadId);

/*
 * The proxy's own, as src/dll/proxy.h declares them, with a check of the
 * log's format that the real declaration does not ask for.
 */
unsigned int t150_client_state(int *online);
int	t150_client_send(uint8_t op, const void *payload, size_t len,
	    unsigned int *gen);
void	t150_log(const char *fmt, ...)
	    __attribute__((format(printf, 1, 2)));
void	t150_leds_escape(const DIEFFESCAPE *esc);
void	t150_leds_start(void);

#endif /* T150_WINSTUB_PROXY_H */
