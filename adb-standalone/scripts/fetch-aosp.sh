#!/bin/bash
# Fetch the partial AOSP checkout adb-standalone compiles against.
# ---------------------------------------------------------------------------
# Creates ../aosp-adb with the components the host adb client needs. This is
# adb-standalone's OWN tree: since platform-tools 37 its pins are the
# 26Q2/android17-release ones, while adbd-standalone deliberately stays on the
# 2025-03 pins (../aosp-adbd). better_fastboot has ../aosp-fastboot.
# Override with AOSP_ROOT_DIR=<dir>.
#
# Repos fetched here (see README "Upstream" for the pinned SHAs):
#   packages/modules/adb     the client itself + crypto/tls/pairing
#   system/core              libbase/libcutils socket bits, libcrypto_utils,
#                            diagnose_usb, libziparchive deps
#   system/libbase, system/logging, system/libziparchive
#   external/boringssl       TLS (built from source; ASM off)
#   external/protobuf        protoc + full runtime (AdbServerStatus/AppProcesses
#                            are printed with TextFormat)
#   external/fmtlib          built into libbase
#   external/googletest      gtest_prod.h header only (libziparchive)
#   external/libusb          Linux: headers only — the client includes
#                            <libusb/libusb.h> by that path but links the
#                            *system* libusb-1.0 (which has every symbol adb
#                            uses; AOSP's fork only adds Android-only ones).
#                            Windows: the whole library IS compiled from here,
#                            because Arch ships no mingw cross libusb.
#   external/zlib, external/lz4, external/zstd, external/brotli
#                            compression + zip, from AOSP's own copies. On
#                            Linux the system libraries are used; on Windows
#                            these are the only source (no mingw cross packages
#                            exist), and matching AOSP keeps the wire format
#                            identical to what the device expects.
#   external/mdnsresponder   present in the tree but NOT built (its client stub
#                            needs the mdnsd daemon over a Unix socket)
#
# Googlesource may need a proxy; export https_proxy/http_proxy first if direct
# git fails.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
AOSP="${AOSP_ROOT_DIR:-$HERE/../aosp-adb}"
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

fetch packages/modules/adb https://android.googlesource.com/platform/packages/modules/adb 9084198a2d4b0f6a0f174260fb42da33485b684d
fetch system/core         https://android.googlesource.com/platform/system/core         545d2487e38192a2ce25040897ced877cf6b4f53
fetch system/fs/fs_mgr     https://android.googlesource.com/platform/system/fs/fs_mgr    157112fcbaa00b6e84c63146cfde249c56cd652c
fetch system/libbase      https://android.googlesource.com/platform/system/libbase      fef4173e19d97cd4b4fc09a06bccbf800d0d3937
fetch system/logging      https://android.googlesource.com/platform/system/logging       d35ba620451b28512f46ebb5421f783fd77968d5
fetch system/libziparchive https://android.googlesource.com/platform/system/libziparchive bdd41f9c99400f241363b035eb64ad3d5f063c82
fetch external/fmtlib     https://android.googlesource.com/platform/external/fmtlib     e3bef0ad2e9d4ea38ba3b4b2b59e0514f7025fed
fetch external/googletest https://android.googlesource.com/platform/external/googletest 9bcfc87429e9a9e02ccf2b8424b748f05c4842a5
fetch external/boringssl  https://android.googlesource.com/platform/external/boringssl  0cd1f6a94b670e6b61af95a06e71e690ae8e3262
fetch external/protobuf   https://android.googlesource.com/platform/external/protobuf   db06feae31e2a10ffc7ddaccd9e285ff7c13c0ab
fetch external/libusb     https://android.googlesource.com/platform/external/libusb     70460fc2b43c3948f9caae1fd4eacd2d666a872b

# Compression / zip / deflate. Needed only for the Windows cross build (Linux
# links the distro's libraries), but fetched unconditionally so one checkout
# serves both and the two builds cannot drift.
fetch external/zlib       https://android.googlesource.com/platform/external/zlib       8731e6760935ad5289fd64c37d28155a0fa289e3
fetch external/lz4        https://android.googlesource.com/platform/external/lz4        734e07032602e9a72fcc9701028b0aee45147fcd
fetch external/zstd       https://android.googlesource.com/platform/external/zstd       3c0442c12d0f0b612a8869754a3fdf22bf16ef33
fetch external/brotli     https://android.googlesource.com/platform/external/brotli     a927860e79169483cd0ae4f8ad52937bd2c6d377

# development repo — SPARSE: only host/windows/usb (adb_api.h for
# usb_windows.cpp) and host/windows/prebuilt/usb (Google's prebuilt
# AdbWinApi.dll/.a + AdbWinUsbApi.dll). The Windows build falls back to
# win-prebuilt/usb/ when this is absent, so it is optional but preferred: it
# is the same content soong links into the official adb.exe.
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
