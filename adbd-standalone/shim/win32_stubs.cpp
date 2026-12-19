/*
 * win32_stubs.cpp — the pieces a Windows adbd needs that AOSP's daemon
 * sources assume from Android or POSIX but mingw-w64 does not provide.
 *
 * Every other Windows-specific substitution lives in its own file where it
 * is more than a few lines (sources/shell/shell_service_windows.cpp,
 * sources/adbd_auth/adbd_auth_windows.cpp, shim/jdwp_stub_windows.cpp);
 * compat.h declares the names that SYSTEM headers would otherwise declare.
 */

#include "sysdeps.h"

#include <stdint.h>
#include <string.h>

#include <string>

#include <android-base/file.h>
#include <android-base/stringprintf.h>
#include <adbd_fs.h>
#include <private/android_logger.h>

#include "adb_utils.h"

// ---------------------------------------------------------------------------
// libadbd_fs
//
// adbd_fs_config() exists so that pushes can apply Android's on-device
// ownership/mode policy. On a Windows host there is no such policy: uid/gid
// have no meaning in a NTFS ACL, and cmd.exe-side paths are resolved by the
// OS. Leave whatever was passed in untouched (the caller's defaults, or the
// values from the client) — that is what a plain `copy` would do.
// ---------------------------------------------------------------------------
extern "C" void adbd_fs_config(const char* path, int dir, const char* target_out_path, uid_t* uid,
                               gid_t* gid, mode_t* mode, uint64_t* capabilities) {
    (void)path;
    (void)dir;
    (void)target_out_path;
    (void)uid;
    (void)gid;
    (void)mode;
    (void)capabilities;
}

// ---------------------------------------------------------------------------
// base64  (b64_pton, glibc <resolv.h> + libresolv on Linux)
//
// daemon/auth.cpp decodes "AAAA...==" adb public keys with it. A textbook
// POSIX implementation: skips whitespace, rejects bad padding/symbols,
// returns the decoded length (glibc semantics).
// ---------------------------------------------------------------------------
extern "C" int b64_pton(const char* src, unsigned char* target, size_t targsize) {
    static const char kAlphabet[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    auto value = [](unsigned char c) -> int {
        const char* p = strchr(kAlphabet, c);
        return (p && c != '\0') ? static_cast<int>(p - kAlphabet) : -1;
    };

    size_t out = 0;
    int quad[4];
    int nquad = 0;
    bool padded = false;

    for (const char* p = src; *p; ++p) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        if (padded) return -1;  // data after padding
        if (c == '=') {
            padded = true;
            quad[nquad++] = -2;
        } else {
            int v = value(c);
            if (v < 0) return -1;
            quad[nquad++] = v;
        }
        if (nquad == 4) {
            int pad = (quad[3] == -2) + (quad[2] == -2);
            if (quad[2] == -2 && quad[3] != -2) return -1;
            if (quad[0] < 0 || quad[1] < 0) return -1;
            size_t produced = 3 - pad;
            unsigned int bits = (quad[0] << 18) | (quad[1] << 12) |
                                ((quad[2] < 0 ? 0 : quad[2]) << 6) |
                                (quad[3] < 0 ? 0 : quad[3]);
            if (out + produced > targsize) return -1;
            for (size_t i = 0; i < produced; ++i) {
                target[out++] = static_cast<unsigned char>((bits >> (16 - 8 * i)) & 0xff);
            }
            nquad = 0;
            if (pad) break;
        }
    }
    // A trailing, unpadded partial quad is malformed; glibc accepts only
    // complete quads (the adb key blobs are always padded).
    return nquad == 0 ? static_cast<int>(out) : -1;
}

// ---------------------------------------------------------------------------
// file times
//
// file_sync_service.cpp restores the client's mtime with lutimes(), which
// mingw does not have. utime() is the closest CRT call; it defaults to
// following links, which is also what adb's sync semantics want (nothing on
// Windows creates symlinks in the first place).
// ---------------------------------------------------------------------------
int lutimes(const char* path, const struct timeval tv[2]) {
    // sysdeps.h redefines utime as adb_utime (UTF-8 path -> _wutime).
    if (tv == nullptr) return utime(path, nullptr);
    utimbuf ub{};
    ub.actime = static_cast<time_t>(tv[0].tv_sec);
    ub.modtime = static_cast<time_t>(tv[1].tv_sec);
    return utime(path, &ub);
}

// ---------------------------------------------------------------------------
// daemon/auth.cpp: adbd_cloexec_auth_socket()
//
// Only meaningful for the init-managed Android "adbd" control socket. The
// Windows adbd is started by the user (or a console script) and has no
// inherited control socket to flag, so the Linux implementation (which
// fopen()s /dev/urandom and calls fcntl()) is replaced with this no-op.
// The token generator itself switches to RAND_bytes inside auth.cpp.
// ---------------------------------------------------------------------------
void adbd_cloexec_auth_socket() {}
