/*
 * compat.h — force-included into every AOSP translation unit on GCC builds
 * (see adb_apply_gnu_compat() in CMakeLists.txt).
 *
 * Two jobs, and the second only applies to the mingw-w64 Windows cross build:
 *
 * 1. GCC (unlike clang) has no __builtin_available and none of clang's
 *    nullability keywords. Both are pure syntax as far as this build is
 *    concerned, so they become no-ops:
 *      - __builtin_available(android N, *) is how libbase/liblog reach their
 *        android-N code paths; clang resolves it to true for the `*` branch
 *        ("available on everything else"), and the linux standalone build has
 *        always compiled those branches, so forcing true matches it.
 *      - adb_mdns.h and daemon/adb_wifi.cpp write `const char* _Nonnull x;`,
 *        which GCC rejects as a syntax error.
 *
 * 2. Windows: mingw-w64 is a POSIX-flavored CRT but not a Unix one. adbd's
 *    daemon sources use a handful of POSIX names mingw does not have at all
 *    (uid_t, gid_t, SHUT_RDWR, chown, O_CLOEXEC, ...), and this standalone
 *    build links no libresolv for b64_pton. Each missing piece is supplied
 *    below.
 *    Anything whose behaviour needs a real implementation (not just "accept
 *    and ignore") lives in shim/win32_stubs.cpp instead.
 *
 * Deliberately NOT injected into third-party add_subdirectory() trees
 * (protobuf, boringssl, zlib, ...) — those do not need any of this and some
 * of what is below would confuse them.
 */
#pragma once

#include <cstdint>   /* uint16_t/uint64_t — some AOSP headers use them unguarded */
#include <stdint.h>

#if defined(__GNUC__) && !defined(__clang__)
#ifndef __builtin_available
#define __builtin_available(...) true
#endif
#endif

#if !defined(__clang__)
#ifndef _Nonnull
#define _Nonnull
#endif
#ifndef _Nullable
#define _Nullable
#endif
#ifndef _Null_unspecified
#define _Null_unspecified
#endif
#endif

#ifdef _WIN32
/*
 * ---------------------------------------------------------------------------
 * Windows-only section.
 * ---------------------------------------------------------------------------
 */

/*
 * CRT types before anything uses them. This file is force-included before the
 * TU's first system header, so pull in mingw's <sys/types.h> (crtdefs.h ->
 * corecrt.h) here: it brings mode_t, off_t and time_t with the exact types
 * mingw's own headers use (typedef'ing them ourselves would conflict with
 * corecrt.h's time_t). uid_t and gid_t exist nowhere on Windows; adb's
 * file_sync protocol still sends them, so give them a fixed size.
 *
 * SHUT_RD/SHUT_WR/SHUT_RDWR are only defined in mingw's <unistd.h> under
 * _POSIX_SOURCE, and sysdeps.h wants SHUT_RDWR as a default argument before
 * it reaches <unistd.h>. A zero value on SHUT_RD is fine: Windows has no
 * half-close via shutdown().
 */
#include <sys/types.h>

typedef unsigned int uid_t;
typedef unsigned int gid_t;

/*
 * sockets.cpp:476 calls getuid() (the root:/unroot:/usb:/tcpip: exit_on_close
 * hint). Windows has no uids; none of those services exist there. Report a
 * non-root uid so the "unroot:" test is false like on a normal Android device.
 */
static inline unsigned int getuid() { return 1000; }

#ifndef SHUT_RD
#define SHUT_RD 0
#endif
#ifndef SHUT_WR
#define SHUT_WR 1
#endif
#ifndef SHUT_RDWR
#define SHUT_RDWR 2
#endif

/* shell_service.cpp sizes a hostname buffer with it; Windows' own limit. */
#ifndef HOST_NAME_MAX
#define HOST_NAME_MAX 255
#endif

/*
 * O_CLOEXEC: POSIX open(2) flag; mingw's <fcntl.h> has no spelling for it.
 * adb_open() masks it off (CreateFileW handles are never inherited anyway)
 * and unix_open()/adb_creat() ignore it, so a zero value is the honest one.
 * Except in adb_open()'s switch, which subtracts it before comparing.
 */
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/*
 * _WIN32 names whose real implementations live in shim/win32_stubs.cpp.
 *
 * daemon/file_sync_service.cpp is shared with the Linux build and calls
 * chown()/lchown()/posix_fadvise()/lutimes(); none of those exist on
 * Windows. Rather than growing a patch with half a dozen #ifdefs, the names
 * that SYSTEM headers do not declare are mapped onto stubs here (this file
 * is force-included before everything, and no header included afterwards
 * declares these names). fchown()/chmod()/fchmod()/utime() are left alone:
 * mingw declares them, and the shim keeps their semantics.
 *
 * lutimes: file_sync_service.cpp passes `struct timeval[2]`; utime() is the
 * nearest thing mingw has (`struct utimbuf`, seconds only).
 */
#ifndef _MEOW_FS_SHIMS_DECLARED
#define _MEOW_FS_SHIMS_DECLARED
static inline int chown(const char*, uid_t, gid_t) { return 0; }
static inline int lchown(const char*, uid_t, gid_t) { return 0; }
static inline int posix_fadvise(int, long long, long long, int) { return 0; }
#ifndef POSIX_FADV_SEQUENTIAL
#define POSIX_FADV_SEQUENTIAL 2
#endif
#ifndef POSIX_FADV_NOREUSE
#define POSIX_FADV_NOREUSE 5
#endif
#ifndef POSIX_FADV_WILLNEED
#define POSIX_FADV_WILLNEED 3
#endif
int lutimes(const char* path, const struct timeval tv[2]);
#endif

/*
 * Owned-stdio macros are missing too: mingw has no fchmod/fchown, and uses
 * _chmod/_chown (declared) which the Windows CRT only lets you apply to a
 * path. Applying a mode the client sent is meaningless without Windows ACL
 * translation; ignoring both is what a plain copy does.
 */
static inline int fchmod(int, mode_t) { return 0; }
static inline int fchown(int, uid_t, gid_t) { return 0; }

/*
 * setenv/unsetenv are not shimmed here: sysdeps.h maps them to a deliberate
 * linker error because the UTF-16 CRT environment and the UTF-8 mirror
 * adb_getenv() reads must stay in sync. Patch 0007 in patches/ replaces that
 * mapping with real implementations in sysdeps_win32.cpp.
 */

/*
 * b64_pton: glibc's <resolv.h> (and libresolv) have it; mingw has neither.
 * daemon/auth.cpp decodes the "AAAA..." public key blobs with it. The
 * declaration matches glibc's; shim/win32_stubs.cpp implements it.
 */
#ifndef _MEOW_B64_PTON_DECLARED
#define _MEOW_B64_PTON_DECLARED
extern "C" int b64_pton(const char* src, unsigned char* target, size_t targsize);
#endif

#endif /* _WIN32 */
