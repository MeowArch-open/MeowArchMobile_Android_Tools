#!/bin/bash
# Fetch the partial AOSP checkout the fastboot standalone build compiles against.
# ---------------------------------------------------------------------------
# Creates ../aosp-fastboot (relative to this script's better_fastboot/) with
# just the components CMakeLists.txt references — NOT a full repo/AOSP sync.
# Each component is a shallow-pinned checkout at the revision this build was
# verified against (android17-release, the 26Q2 branch cut 2026-03-25 that the
# platform-tools 37 series is built from). This is fastboot's OWN tree;
# adbd-standalone still pins 2025-03 (../aosp-adbd), adb-standalone has
# ../aosp-adb.
#
# Repos fetched (see README "Upstream" for the full table):
#   system/core               fastboot itself, libsparse, libcutils sockets,
#                             diagnose_usb
#   system/fs/fs_mgr          liblp + libstorage_literals (moved out of
#                             system/core in android17-release)
#   system/libbase            libbase (host property store, files, logging)
#   system/logging            liblog subset
#   system/libziparchive      zip reader used by `fastboot update/flashall`
#   external/fmtlib           fmt (built into libbase; result.h ErrorfImpl)
#   external/zlib             (referenced for completeness; system libz is used)
#   external/googletest       gtest_prod.h header only (libziparchive)
#   external/avb              libavb headers (AVB footer handling)
#   system/tools/mkbootimg    bootimg.h headers
#   system/extras             ext4_utils (liblp block-device sizing) + mke2fs.conf
#   external/e2fsprogs        Android fork: mke2fs with -E android_sparse
#   external/f2fs-tools       Android fork: make_f2fs / make_f2fs_casefold
#   external/xz-embedded      libxz (REPLACE_XZ in payload.bin) for flash-x
#   external/bzip2            libbz (REPLACE_BZ in payload.bin) for flash-x
#   development               SPARSE (host/windows/usb + prebuilt/usb):
#                             adb_api.h and Google's prebuilt AdbWinApi —
#                             Windows (mingw i686) build only, see cmake/win32
#
# NOT fetched here (adbd-standalone needs them, fastboot does not): protobuf,
# boringssl, packages/modules/adb. fastboot's libcrypto need (liblp SHA256)
# is satisfied by the system OpenSSL, so no boringssl checkout is required.
#
# googlesource may need a proxy; export https_proxy (and http_proxy) first if
# direct git fails.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
AOSP="${AOSP_ROOT_DIR:-$HERE/../aosp-fastboot}"
mkdir -p "$AOSP"

fetch() {  # fetch <path-in-tree> <url> <pinned-sha>
    local path="$1" url="$2" sha="$3"
    # A cached or half-finished tree is only reusable if it sits at the pin:
    # an interrupted clone leaves the directory (and maybe .git) behind but
    # no checkout, and a stale pin would otherwise compile against the wrong
    # sources. Anything else is cleared and fetched again.
    if [ -d "$AOSP/$path/.git" ] \
       && [ "$(git -C "$AOSP/$path" rev-parse HEAD 2>/dev/null)" = "$sha" ]; then
        echo "==> $path: exists"
        return
    fi
    rm -rf "$AOSP/$path"
    echo "==> $path @ ${sha:0:12}"
    # Shallow fetch of the exact SHA (googlesource allows want-by-sha);
    # fall back to a full clone if the server refuses.
    if git init -q "$AOSP/$path" \
       && git -C "$AOSP/$path" remote add origin "$url" \
       && git -C "$AOSP/$path" fetch -q --depth 1 origin "$sha" \
       && git -C "$AOSP/$path" checkout -q FETCH_HEAD; then
        return
    fi
    echo "    shallow fetch failed, full clone..."
    rm -rf "$AOSP/$path"
    git -c advice.detachedHead=false clone -q --no-checkout "$url" "$AOSP/$path"
    git -C "$AOSP/$path" checkout -q "$sha"
}

fetch system/core           https://android.googlesource.com/platform/system/core           545d2487e38192a2ce25040897ced877cf6b4f53
fetch system/fs/fs_mgr     https://android.googlesource.com/platform/system/fs/fs_mgr    157112fcbaa00b6e84c63146cfde249c56cd652c
fetch system/libbase        https://android.googlesource.com/platform/system/libbase        fef4173e19d97cd4b4fc09a06bccbf800d0d3937
fetch system/logging        https://android.googlesource.com/platform/system/logging        d35ba620451b28512f46ebb5421f783fd77968d5
fetch system/libziparchive  https://android.googlesource.com/platform/system/libziparchive  bdd41f9c99400f241363b035eb64ad3d5f063c82
fetch external/fmtlib       https://android.googlesource.com/platform/external/fmtlib       e3bef0ad2e9d4ea38ba3b4b2b59e0514f7025fed
fetch external/zlib         https://android.googlesource.com/platform/external/zlib         8731e6760935ad5289fd64c37d28155a0fa289e3
fetch external/googletest   https://android.googlesource.com/platform/external/googletest   9bcfc87429e9a9e02ccf2b8424b748f05c4842a5
fetch external/avb          https://android.googlesource.com/platform/external/avb          ba2dec4b035b0a3b61c5f8f8a74d86bcd450b1ee
fetch system/tools/mkbootimg https://android.googlesource.com/platform/system/tools/mkbootimg 4a27dd13adf9846e12d585d6fe99a375ebb58396
fetch system/extras         https://android.googlesource.com/platform/system/extras         1289e9b3f282909eec6e80414e14dcc207bda439
fetch external/e2fsprogs    https://android.googlesource.com/platform/external/e2fsprogs    3eb17241db7cd4408cc1bce9d25b602465ace8ff
fetch external/f2fs-tools   https://android.googlesource.com/platform/external/f2fs-tools   c64468cb6397fb63bded0f549438b472f7e7cf88
# flash-x (payload.bin extraction) needs the two compressors update_engine uses.
# AOSP's own copies, not the system libraries: mingw has no cross liblzma/libbz2
# packages, and matching AOSP keeps decode behaviour identical.
fetch external/xz-embedded  https://android.googlesource.com/platform/external/xz-embedded  d2c16535d139cb185e89120452531bba6b36d3c6
fetch external/bzip2        https://android.googlesource.com/platform/external/bzip2        3395226d307f42172f7f2350f1f54a62ca394353

# development repo — SPARSE: only host/windows/usb (adb_api.h for
# usb_windows.cpp) and host/windows/prebuilt/usb (Google's prebuilt
# AdbWinApi.dll/.a + AdbWinUsbApi.dll, exactly what soong links into the
# official Windows fastboot.exe — AdbWinApi_defaults ships compile_multilib
# "32", so the Windows target here is i686-w64-mingw32, same as Google).
DEVELOPMENT_SHA=4dafd114fab3c3d9543a5aff0ad097f479915176
if [ -d "$AOSP/development/.git" ]; then
    echo "==> development: exists"
else
    echo "==> development (sparse: host/windows/usb + prebuilt) @ ${DEVELOPMENT_SHA:0:12}"
    git init -q "$AOSP/development"
    git -C "$AOSP/development" remote add origin \
        https://android.googlesource.com/platform/development
    git -C "$AOSP/development" sparse-checkout init --cone
    git -C "$AOSP/development" sparse-checkout set host/windows/usb host/windows/prebuilt/usb
    git -C "$AOSP/development" fetch -q --depth 1 origin "$DEVELOPMENT_SHA"
    git -C "$AOSP/development" checkout -q FETCH_HEAD
fi

echo "==> done: $AOSP"
echo "    build with: cmake -B build-native && cmake --build build-native"
