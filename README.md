# MeowArchMobile_Android_Tools

[![build](https://github.com/MeowArch-open/MeowArchMobile_Android_Tools/actions/workflows/build.yml/badge.svg)](https://github.com/MeowArch-open/MeowArchMobile_Android_Tools/actions/workflows/build.yml)

AOSP's mobile tooling rebuilt standalone from upstream sources — no Android
userland, no soong:

* [`adbd-standalone/`](adbd-standalone/) — AOSP's **adbd** as a native glibc
  binary for **Arch Linux ARM (aarch64)**: TCP adb plus USB (FunctionFS).
  Runs *on* the device. Also cross-built into a **Windows** `adbd.exe`
  (mingw-w64 i686 / llvm-mingw ARM64, TCP only: PowerShell `pwsh`-first shell
  with ConPTY, full file sync) — see that README's Windows section.
* [`adb-standalone/`](adb-standalone/) — AOSP's host **adb** client
  (platform-tools' `adb`), built standalone for **x86_64 Linux**: real USB via
  libusb, TCP/`adb connect`, shell/sync/forward/pairing with brotli/lz4/zstd
  compression. Runs on the host, talks to real phones. Plus UX additions:
  coloured `adb devices`, a push/pull progress bar with speed, categorised
  `adb help [section]`, and four languages (en/zh_CN/zh_TW/ja).
  Also cross-built into a real **Windows** `adb.exe` with the same sources
  (mingw-w64 i686, `usb_windows.cpp` + Google's `AdbWinApi.dll`, exactly the
  combination soong builds) — see that README's Windows section.
* [`better_fastboot/`](better_fastboot/) — AOSP's official host **fastboot**
  tool for **x86_64 Linux** (real `usb_linux` backend, Android-forked
  `mke2fs`/`make_f2fs` for `fastboot -w`) **and Windows** (`fastboot.exe`,
  mingw-w64 i686 cross-built exactly like Google's, `usb_windows.cpp` +
  AdbWinApi). Runs on the host, talks to real phones. Plus UX additions:
  live progress bar with speed/ETA, Did-you-want typo suggestions, colors,
  four languages (en/zh_CN/zh_TW/ja), generated bash/zsh/fish completions, and
  `flash-x` — flash a partition straight out of an OTA `payload.bin` without
  unpacking it first.

All three compile the genuine AOSP sources in place from a shared partial checkout
(`../aosp-adbd`, pinned SHAs — see each README's Upstream table).

## Quick start

On the device (adbd):

    pacman -U adbd-meowarch-*.pkg.tar.zst
    sudo systemctl enable --now adbd
    adb connect <device>:5555

On the host (adb):

    pacman -U adb-meowarch-*.pkg.tar.zst
    madb devices
    madb -s <serial> shell

On the host (fastboot):

    pacman -U fastboot-meowarch-*.pkg.tar.zst
    mfastboot devices
    mfastboot flash boot boot.img
    mfastboot flash-x boot payload.bin      # straight from an OTA payload

The package names stay `adb-meowarch` / `fastboot-meowarch` (so upgrades are
seamless); the *commands* are `madb` and `mfastboot`, with `adb-meowarch` and
`fastboot-meowarch` kept as aliases. The distro's `android-tools` `adb` and
`fastboot` are untouched, so all four names coexist.

## Build

adbd (x86_64 + aarch64 cross):

    cd adbd-standalone
    ./scripts/fetch-aosp.sh         # pinned partial AOSP sources (~300 MB)
    cmake -B build-native && cmake --build build-native -j$(nproc)
    ./scripts/make-sysroot.sh       # ALARM cross sysroot
    cmake -B build-aarch64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64.cmake \
          -DHOST_PROTOC=$PWD/build-native/protobuf/protoc
    cmake --build build-aarch64 -j$(nproc)
    CARCH=aarch64 makepkg -f

adbd.exe (Windows, mingw-w64 cross — needs `mingw-w64-gcc`; build the native
tree first, because protoc has to run on the build machine):

    cd adbd-standalone
    cmake -B build-win32 -G Ninja -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake \
          -DADBD_USE_LIBCXX=OFF \
          -DHOST_PROTOC="$PWD/build-native/protobuf/protoc"
    cmake --build build-win32
    # build-win32/adbd.exe (TCP only; run with ADBD_NO_AUTH=1)
    bash scripts/test-adbd-wine.sh   # wine suite vs the native adb client

adbd.exe (Windows on ARM64, llvm-mingw clang + libc++ — Windows 10/11 arm64):

    cd adbd-standalone
    # unpack llvm-mingw 20261215 ucrt to /opt/llvm-mingw first (see README)
    cmake -B build-win-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-aarch64.cmake \
          -DADBD_USE_LIBCXX=ON \
          -DHOST_PROTOC="$PWD/build-native/protobuf/protoc"
    cmake --build build-win-arm64
    # build-win-arm64/adbd.exe (PE32+ AArch64, static, TCP only)

adb (x86_64 Linux):

    cd adb-standalone
    ./scripts/fetch-aosp.sh         # shares ../aosp-adbd
    cmake -B build-native -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    cmake --build build-native -j$(nproc)
    makepkg -f
    bash scripts/test-adb.sh        # end-to-end against adbd-standalone

adb.exe (Windows, mingw-w64 cross — needs `mingw-w64-gcc`; build the native
tree first, because protoc has to run on the build machine):

    cd adb-standalone
    cmake -B build-win32 -G Ninja -DCMAKE_BUILD_TYPE=Release \
          -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake \
          -DHOST_PROTOC="$PWD/build-native/protobuf/protoc"
    cmake --build build-win32
    # build-win32/: adb.exe + AdbWinApi.dll + AdbWinUsbApi.dll (ship together)
    bash scripts/test-adb-wine.sh   # drives adb.exe against the native Linux adbd

fastboot (x86_64 Linux):

    cd better_fastboot
    ./scripts/fetch-aosp.sh         # shares ../aosp-adbd with adbd-standalone
    cmake -B build-native -G Ninja && cmake --build build-native -j$(nproc)
    makepkg -f

fastboot.exe (Windows, mingw-w64 cross — needs `mingw-w64-gcc`):

    cd better_fastboot
    cmake -B build-win32 -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake
    cmake --build build-win32
    # build-win32/: fastboot.exe + AdbWinApi.dll + AdbWinUsbApi.dll (ship together)

Shell completions are generated by the binary itself and packaged for
bash/zsh/fish under both command names; regenerate manually with
`mfastboot --shell-completion=bash|zsh|fish` (see better_fastboot/README.md).

CI builds and smoke-tests all of it on every push (Linux native + aarch64
cross, and all three .exe files: `adb.exe`/`fastboot.exe` run natively on a
`windows-latest` runner, while `adb.exe` is additionally driven under wine in an
Arch container against the native adbd so the real sync protocol is covered,
and `adbd.exe` is driven under wine by the native adb client — both the GCC
i686 build and an llvm-mingw i686 control of the Windows ARM64 configuration;
the ARM64 `adbd.exe` itself cannot run under an x86_64 wine and is checked
statically: PE32+ AArch64, static libc++ imports, `wmain` + `-municode`
startup).

## License

Project glue (CMake, shims, patches, packaging) is GPL-3.0 — see
[LICENSE](LICENSE). The AOSP sources it builds remain under their upstream
licenses (Apache-2.0 unless noted in `adbd-standalone/README.md` and
`better_fastboot/README.md`).
