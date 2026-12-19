# adbd-standalone — AOSP adbd for Arch Linux ARM (aarch64, glibc)

[![build](https://github.com/MeowArch-open/MeowArchMobile_Android_Tools/actions/workflows/build.yml/badge.svg)](https://github.com/MeowArch-open/MeowArchMobile_Android_Tools/actions/workflows/build.yml)

Standalone CMake build of AOSP's adbd (`packages/modules/adb` daemon) that runs
on standard Arch Linux ARM — no Android userland, no soong. Produces a native
glibc aarch64 binary speaking both TCP adb and USB (FunctionFS), plus a
Windows `adbd.exe` (mingw-w64 cross build for i686 with GCC and for ARM64 with
llvm-mingw clang, TCP only — see [Windows](#windows)).

## Layout

    CMakeLists.txt            build; references the AOSP tree in place
    cmake/aarch64.cmake       cross toolchain (clang --target=aarch64-linux-gnu, libc++)
    cmake/mingw-i686.cmake    cross toolchain for adbd.exe (mingw-w64 GCC i686)
    cmake/mingw-aarch64.cmake cross toolchain for adbd.exe (llvm-mingw clang, aarch64-w64-mingw32)
    cmake/win32.cmake         Windows platform flags (WIN32_BUILD)
    cmake/protobuf-compat/    minimal config.h for AOSP protobuf 21.12
    patches/                  applied to the AOSP tree with `patch -N` (idempotent):
      0001  fdevent.h: include <vector> explicitly
      0002  daemon/main.cpp: ADBD_NO_AUTH env disables key authorization
      0003  daemon/main.cpp: unguard usb_init() so FunctionFS works off-Android
      0004  adb_listeners.cpp: disable Nagle on accepted sockets
      0005  file_sync_service.cpp: batch directory-listing writes
      0006  daemon/main.cpp: Windows guards (no USB, Windows env handling)
      0007  sysdeps_win32.cpp: setenv/unsetenv
      0008  daemon/services.cpp: Windows guards
      0009  daemon/auth.cpp: Windows guards
      0010  daemon/file_sync_service.cpp: Windows path handling, flush, no symlinks
      0011  adb.h: Windows includes
      0012  sysdeps_win32.cpp: honour O_CREAT/O_EXCL/O_TRUNC in adb_open()
      0013  sysdeps/win32/stat.cpp: stat through the fixed-size wstat struct
    shim/                     small host implementations:
      processgroup shim (jdwp_service's freezer query), build version stamp,
      sys/system_properties.h + __system_property_wait (bionic-only API that
      PropertyMonitor needs; backed by libbase's host property store)
    shim/compat/              force-included on Windows (and on GCC for clang
                              syntax): the POSIX names mingw's headers omit
                              (shutdown constants, uid/gid, ...)
    shim/win32_stubs.cpp      stubs for the Android-only daemon services
    shim/jdwp_stub_windows.cpp inert JDWP service for the Windows build
    sources/adbd_auth/        libadbd_auth vendored from frameworks/native
                              (adbd's auth callback surface, Apache-2.0), plus
                              adbd_auth_windows.cpp (inert on Windows)
    sources/shell/            shell_service_windows.cpp: CreateProcessW +
                              pipes/ConPTY + socketpair shell service
                              (replaces forkpty)
    scripts/fetch-aosp.sh     fetches the partial AOSP checkout (pinned SHAs)
                              into ../aosp-adbd
    scripts/make-sysroot.sh   assembles sysroot-aarch64/ (cross gcc glibc +
                              ALARM packages: libc++, libcap, brotli, zstd, lz4)
    scripts/test-adbd-wine.sh wine smoke suite for adbd.exe
    PKGBUILD                  in-tree package; run as `CARCH=aarch64 makepkg -f`
                              on an x86_64 host (the env var survives makepkg.conf,
                              so .PKGINFO gets "arch = aarch64" and the device
                              installs it with a plain pacman -U; without it the
                              package is stamped x86_64 and pacman -U on the
                              device refuses with "not a valid architecture")

## Upstream

The build compiles sources **in place** from a partial AOSP checkout
(`../aosp-adbd`) — no source vendoring except `sources/adbd_auth`. Pinned
component revisions (as of this build, 2025-03 AOSP main):

| component                                | commit                                    | license    |
|------------------------------------------|-------------------------------------------|------------|
| packages/modules/adb                     | `1cf2f017d312f73b3dc53bda85ef2610e35a80e9` | Apache-2.0 |
| system/core (libcutils, libasyncio, diagnose_usb, headers) | `a3b721a32242006b59cb12bd62c9133632af3a2d` | Apache-2.0 |
| system/libbase                           | `6d19b5c690fa4220c10e42c2326150bbd4d4b7bb` | Apache-2.0 |
| system/logging/liblog                    | `bcac7c30d88a3773a7c0bc9f5617a23a886331fd` | Apache-2.0 |
| frameworks/native (libadbd_auth, vendored in sources/adbd_auth) | copied from the same 2025-03 main snapshot | Apache-2.0 |
| external/protobuf                        | `c8206780937dba60e53ce2fef7cc57c50439c30b` | BSD-3      |
| external/boringssl                       | `ff82e866658b678df9ae4aac825828ce45b50209` | ISC-style (BoringSSL authors) |
| external/fmtlib                          | `97ceae9d27415d6444f3e24f491da8ed6902ecfa` | MIT (fmt)  |
| external/lz4 (Windows cross build)       | `f2a717445d3a8a1aaa5aeef1cb2e9a4bc739e9b1` | BSD-2      |
| external/zstd (Windows cross build)      | `415469b3387190483d00ed838165d022d86cb899` | BSD-3/GPL-2 (dual) |
| external/brotli (Windows cross build)    | `e6b1ca20ff13da592055bbbc4f907c68ae8931d2` | MIT        |
| build/soong (libbuildversion header, vendored in shim/include/build) | header copied from the same snapshot | Apache-2.0 |

Upstream repositories:

* adb: https://android.googlesource.com/platform/packages/modules/adb/
* AOSP mirror (GitHub): https://github.com/aosp-mirror
* libadbd_auth: https://android.googlesource.com/platform/frameworks/native/

All AOSP sources remain under their original licenses (Apache-2.0 unless noted
above). This project's own glue — CMakeLists.txt, shims, patches, packaging —
is licensed GPL-3.0 (see LICENSE). AOSP-derived files keep their upstream
license headers intact.

### Vendored files provenance

* `sources/adbd_auth/` — copied from AOSP `frameworks/native/libs/adbd_auth`
  (Apache-2.0, copyright The Android Open Source Project). The daemon's auth
  callback library lives there rather than in packages/modules/adb, so it is
  vendored here unchanged.
* `shim/include/build/version.h` — copied from AOSP
  `build/soong/cc/libbuildversion/include/build/version.h` (Apache-2.0); the
  implementation is ours (shim/build_version.cpp).

## Build

    ./scripts/fetch-aosp.sh                                         # once: ../aosp-adbd
    cmake -B build-native && cmake --build build-native -j$(nproc)  # host tools + protoc
    ./scripts/make-sysroot.sh                                       # once
    cmake -B build-aarch64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64.cmake \
          -DHOST_PROTOC=$PWD/build-native/protobuf/protoc
    cmake --build build-aarch64 -j$(nproc)
    CARCH=aarch64 makepkg -f                                       # package

The x86_64 build (build-native/adbd) is fully functional too — handy for
development loops with `adb connect 127.0.0.1:<port>`.

## Windows

`adbd.exe` is a 32-bit mingw-w64 cross build (the same i686 GCC toolchain
soong uses for the official Windows host tools), self-contained apart from
Windows system DLLs (static libstdc++/libgcc/winpthread):

    ./scripts/fetch-aosp.sh                     # also fetches external/{brotli,lz4,zstd}
    cmake -B build-native && cmake --build build-native -j$(nproc)   # host protoc
    cmake -B build-win32 -G Ninja -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake \
          -DADBD_USE_LIBCXX=OFF \
          -DHOST_PROTOC=$PWD/build-native/protobuf/protoc
    cmake --build build-win32 -j$(nproc)       # -> build-win32/adbd.exe
    bash scripts/test-adbd-wine.sh             # wine smoke suite vs native adb client

Requires `mingw-w64-gcc` (Arch: `mingw-w64-gcc mingw-w64-crt mingw-w64-headers
mingw-w64-winpthreads`).

For **Windows on ARM64** (Windows 10/11 arm64), use llvm-mingw's clang
(`aarch64-w64-mingw32`), which also links the normal libc++ configuration:

    curl -LO https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz
    tar -xJf llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz -C /opt
    cmake -B build-win-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-aarch64.cmake \
          -DADBD_USE_LIBCXX=ON \
          -DHOST_PROTOC=$PWD/build-native/protobuf/protoc
    cmake --build build-win-arm64 -j$(nproc)   # -> build-win-arm64/adbd.exe (PE32+ AArch64)

It is statically linked against libc++/libc++abi/libunwind/winpthread and
imports only Windows system DLLs (KERNEL32, ADVAPI32, WS2_32, ... and the
ucrt `api-ms-win-crt-*` sets). The ARM64 exe cannot run under an x86_64 wine,
so it is validated statically (PE machine, imports, `wmain` symbol) and the
clang/libc++ configuration itself is covered by an i686 llvm-mingw build that
runs the same wine suite above.

What the Windows build keeps and drops:

* **Kept**: TCP listener (`ADBD_PORT`, default 5555), the adb smart-socket and
  shell-v2 protocols, `adb shell` / `exec-out`, the full file-sync service
  (push, pull, recursive transfers, all four compression codecs built from
  AOSP's `external/{brotli,lz4,zstd}`), and `adb forward`/`reverse`.
* **Shell**: PowerShell, in this order — `pwsh.exe` (PowerShell 7, looked up in
  `%ProgramFiles%\PowerShell\{7,7-preview,6}`, Chocolatey and then `PATH`) →
  Windows PowerShell 5.1 → `cmd.exe`. `ADBD_SHELL=<path>` forces a shell.
  A command runs through `-EncodedCommand` (UTF-16LE base64), so the client's
  quoting reaches PowerShell exactly as sent, and a trailing
  `if ($null -ne $LASTEXITCODE) { exit $LASTEXITCODE }` makes a native tool's
  exit code visible to `adb shell`'s client. PowerShell stderr is merged into
  stdout: non-interactive PowerShell emits CLIXML, not text.
  The child's stdio is anonymous pipes (never SOCKET handles), pumped by
  threads into the shell-v2 socketpair. `kIdCloseStdin` closes the stdin pipe
  (a real EOF), and a client disconnect terminates the child.
* **Interactive `adb shell`** (no command, with a terminal) gets a ConPTY
  pseudo console on Windows 10 1809+, so echo, line editing and window-size
  changes work; without ConPTY (older Windows, wine) it falls back to pipes
  (no echo). `ADBD_SHELL_CONSOLE=1` forces the ConPTY path, e.g. to check it.
  The shell runs with adbd's own token: on a Windows service or elevated
  Administrator adbd, `adb shell` is elevated too; it never triggers a UAC
  prompt on its own.
* **Dropped or inert**: USB/FunctionFS transports, Linux epoll (uses
  `fdevent_poll`), symlinks in file sync (a push of a symlink is refused with
  "symlinks not supported on Windows"), JDWP, framing/auth (the Windows auth
  callback is inert, so run with `ADBD_NO_AUTH=1`), and the Android-only
  service verbs (`root:`, `reboot:`, `tcpip:`, ...).
* **Tested under wine** with the native Linux adb client as the peer:
  `scripts/test-adbd-wine.sh` covers listener attach, shell output/exit codes,
  exec-out, an interactive shell fed from piped stdin (ending on EOF instead
  of hanging), push/pull (including creating missing parent directories and
  overwrite without a stale tail), recursive directory sync and forward.
  Wine's `powershell.exe` is a no-op stub, so the suite runs the daemon with
  `ADBD_SHELL=cmd.exe`.

## Run (on the device)

    pacman -U adbd-meowarch-*.pkg.tar.zst
    systemctl enable --now adbd          # TCP :5555, ADBD_NO_AUTH=1 by default
    adb connect <device>:5555

USB: the daemon picks up /dev/usb-ffs/adb/ep0 automatically when present —
configure the gadget first, e.g.:

    sudo /usr/lib/adbd/adbd-usb          # binds the FunctionFS gadget to a UDC

Kernel AIO (CONFIG_AIO) must be available for the USB transport.

## Security note

A glibc host has no framework to approve RSA keys, so ADBD_NO_AUTH=1 (default
in /etc/conf.d/adbd) lets *anyone who can reach the port* run shell commands.
Keep ADBD_NO_AUTH=0 and accept "unauthorized" if the device is network-visible;
or firewall the port.

## Acknowledgements

* **The Android Open Source Project** — adbd, libbase, libcutils, liblog,
  libadbd_auth and the rest of the code this project builds.
* **Arch Linux ARM** — the target distribution, whose packaged libc++/libcap/
  brotli/zstd/lz4 the binary links against.
* **Android Tools (android-tools package maintainers)** — prior art for
  building adb components off-Android.
