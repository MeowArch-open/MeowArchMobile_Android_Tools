# better_fastboot — AOSP host fastboot, standalone (x86_64 glibc)

Standalone CMake build of AOSP's **official host `fastboot` tool**
(`system/core/fastboot`) plus its Android-forked filesystem helpers
(`mke2fs`, `make_f2fs`, `make_f2fs_casefold`). Not a re-implementation:
the genuine upstream sources are compiled in place, the same code Google's
platform-tools ships — including the official Linux USB backend
(`usb_linux.cpp`, usbdevicefs ioctls, no libusb) that talks to real phones
in bootloader/fastbootd mode out of the box.

Companion to [../adbd-standalone](../adbd-standalone) (the device-side
daemon). It builds from its own partial AOSP checkout in `../aosp-fastboot`
(android17-release pins); adbd-standalone deliberately stays on its 2025-03
tree, so the two no longer share one checkout.

On top of upstream behavior this build adds four UX features (all
opt-out-able, all no-ops on a non-tty so piped output stays byte-identical):

1. **Live progress bar** with instantaneous speed and ETA while
   downloading/uploading/fetching (`NO_PROGRESS=1` or `--no-progress` to
   disable).
2. **"Did you want 'flash'?"** typo suggestions instead of the terse
   upstream error — `fastboot flass` suggests `flash` instantly, before any
   device wait.
3. **Colors** in terminals that support them (`NO_COLOR=1` / `--no-color` to
   disable, `--color` / `FORCE_COLOR=1` to force on a pipe).
4. **Multiple languages** — English (byte-identical to upstream), Simplified
   Chinese, Traditional Chinese, Japanese. Selected via `--lang=CODE`,
   `LANGUAGE`, `LC_ALL`, `LC_MESSAGES`, or `LANG`; list them with
   `--list-langs`.

## What gets built

| binary                 | purpose                                                                  |
|------------------------|--------------------------------------------------------------------------|
| `fastboot`             | the flashing tool (USB + TCP/UDP transports)                             |
| `mke2fs`               | Android e2fsprogs fork — `-E android_sparse` emits sparse ext4 images     |
| `make_f2fs`            | Android f2fs-tools fork — `-S` sparse mode, `-g android` preset           |
| `make_f2fs_casefold`   | same, with `CONF_CASEFOLD`/`CONF_PROJID` defaults baked in                |
| `mke2fs.conf`          | Android ext4 profile; `fastboot -w` points `MKE2FS_CONFIG` at it          |

`fastboot -w` and `fastboot flash <part>` with userdata-style generation
shell out to `mke2fs`/`make_f2fs` **in the same directory as the fastboot
binary** (`GetExecutableDirectory()`), exactly like Google's platform-tools
dist — the package installs them side by side (see PKGBUILD for the
`/usr/lib` + symlink layout that keeps them out of `e2fsprogs`' way).

## Layout

    CMakeLists.txt        builds fastboot from the AOSP tree in place
    cmake/fs_tools.cmake  Android-forked mke2fs / make_f2fs (mirrors their
                          Android.bp host modules; the forks carry checked-in
                          Android config headers, no autotools needed).
                          android17-release additions: libext2fs getenv.c
                          (ext2fs_safe_getenv, Source Date Epoch) and orphan.c
                          (ext2fs_create_orphan_file); misc/create_inode.c now
                          calls __populate_fs_from_tar, so its stub branch in
                          create_inode_libarchive.c is compiled with upstream's
                          CONFIG_DIABLE_LIBARCHIVE (keeps libarchive out)
    patches/              applied to the AOSP tree with `patch -N` (idempotent):
      0001  fastboot_driver_interface.h: include <cstdint> and <cstring>
            explicitly (memcpy)
      0002  super_flash_helper.cpp: include <climits> explicitly (UINT_MAX)
            (both: the pinned snapshot relies on transitive includes that
            modern stdlib headers no longer leak; soong would break the same
            way today)
      0003  UX integration: one-line hooks into fastboot.cpp /
            fastboot_driver.{h,cpp} / util.cpp calling the glue library in
            src/ — progress callback in the driver's transfer loops,
            localized prolog/epilog/error strings, colored OKAY/FAILED,
            Did-you-want on unknown commands/options (validated BEFORE the
            device-wait), --lang/--color/--no-progress getopt entries, the
            `flash-x` dispatch branch, and 1 MiB transport chunking in
            SendBuffer(buf, size) — the one every caller funnels through — so
            the bar advances even inside a single huge sparse chunk
            (protocol-transparent: the device consumes exactly the DATA byte
            count regardless of framing).
    src/                  the UX glue library (fastboot_glue), no AOSP code:
      fb_progress.{h,cpp}   bar renderer: throttle, speed ring buffer, ETA
      fb_color.{h,cpp}      SGR escapes; tty/NO_COLOR/FORCE_COLOR detection
      fb_i18n.{h,cpp}       X-macro message IDs + per-locale table registry
      fb_i18n_en.cpp        English (matches upstream wording exactly)
      fb_i18n_zh_cn.cpp     Simplified Chinese
      fb_i18n_zh_tw.cpp     Traditional Chinese (opencc s2t + TW terminology)
      fb_i18n_ja.cpp        Japanese
      fb_i18n_en_generated.h  GENERATED — help rows transcribed from upstream
                            show_help() (see scripts/gen-help-entries.py)
      fb_help.{h,cpp}       help renderer reproducing upstream's exact column
                            layout (cmd col 1-28, desc col 29, overflow rules)
      fb_suggest.{h,cpp}    Levenshtein + prefix/substring ranking over the
                            command/option vocabularies
      fb_completion.{h,cpp} --shell-completion={bash,zsh,fish} script generator
                            (same vocabularies as fb_suggest + help rows)
      fb_payload.{h,cpp}    payload.bin reader for flash-x: CrAU header,
                            hand-written protobuf manifest decode, xz/bz2/raw
                            op replay into extents, SHA-256 verification
      fbglue.{h,cpp}        the API the patch calls: EarlyInit, Validate-
                            FirstCommand, UnknownCommandError, ListLangs,
                            ExtractFromPayload, ...
    shim/                 build version stamp + platform_tools_version.h.in
                          (generated at configure time; -DPLATFORM_TOOLS_VERSION=...)
                          gnu_compat/: GCC-only shims — force-included compat.h
                          (__builtin_available) and stdatomic.h for liblog
                          (AOSP sources are clang-built in soong; clang builds
                          use neither)
    scripts/fetch-aosp.sh fetches the partial AOSP checkout (pinned SHAs)
                          into ../aosp-fastboot
    scripts/gen-help-entries.py
                          regenerates src/fb_i18n_en_generated.h from the
                          AOSP tree's fastboot.cpp (run after bumping SHAs)
    scripts/test-ux.sh    UX smoke suite: selftest + byte-parity + Did-you-want
                          + NO_COLOR/NO_PROGRESS + live bar against tests/
                          mock_device.py (mock TCP fastboot device, pty capture)
    scripts/test-ux-wine.sh
                          the same checks against fastboot.exe under wine
    tests/mock_device.py  the mock device (FB01 framing, throttled ingest)
    tests/make_sparse.py  builds one-chunk sparse images for the progress test
    tests/test_sparse_progress.py
                          flashes a huge sparse chunk over a pty and fails if
                          any bar frame is more than 1.5s late (the super/
                          big-partition freeze-and-jump regression)
    tests/make_payload.py  builds real payload.bin files for the flash-x tests
                          (xz/bz2/raw ops, multi-op extents, delta ops,
                          corrupt blobs, hashes on/off)
    tests/test_flash_x.py  drives flash-x over TCP and compares the transmitted
                          bytes with the payload's contents (19 checks)
    tests/help-baseline-en.txt
                          upstream `fastboot --help` (first 100 lines), captured
                          from the distro platform-tools build — the byte-parity
                          reference for both the Linux and Windows suites
    cmake/mingw-i686.cmake  Windows cross toolchain (mingw-w64 i686, as soong)
    cmake/win32.cmake     Windows-specific source/flags selection
    shim/win_compat/openssl/sha.h
                          SHA256 shim over libavb for the Windows liblp build
    win-prebuilt/usb/     Google's prebuilt AdbWinApi.dll/.a + AdbWinUsbApi.dll
                          and adb_api.h (Apache-2.0; the exact files soong
                          links into the official Windows fastboot.exe)
    PKGBUILD              Arch package `fastboot-meowarch` (x86_64)

## Upstream

Sources compile **in place** from the partial AOSP checkout
(`../aosp-fastboot`). Pinned revisions (android17-release, the 26Q2 branch cut 2026-03-25 that the
platform-tools 37 series is built from):

| component                                   | commit                                     | license    |
|---------------------------------------------|--------------------------------------------|------------|
| system/core (fastboot, libsparse, libcutils sockets, diagnose_usb) | `545d2487e38192a2ce25040897ced877cf6b4f53` | Apache-2.0 (fastboot: BSD-3) |
| system/fs/fs_mgr (liblp, libstorage_literals) | `157112fcbaa00b6e84c63146cfde249c56cd652c` | Apache-2.0 |
| system/libbase                              | `fef4173e19d97cd4b4fc09a06bccbf800d0d3937` | Apache-2.0 |
| system/logging (liblog)                     | `d35ba620451b28512f46ebb5421f783fd77968d5` | Apache-2.0 |
| system/libziparchive                        | `bdd41f9c99400f241363b035eb64ad3d5f063c82` | Apache-2.0 |
| system/extras (ext4_utils, mke2fs.conf)     | `1289e9b3f282909eec6e80414e14dcc207bda439` | Apache-2.0 |
| system/tools/mkbootimg (bootimg.h headers)  | `4a27dd13adf9846e12d585d6fe99a375ebb58396` | Apache-2.0 |
| external/avb (libavb headers)               | `ba2dec4b035b0a3b61c5f8f8a74d86bcd450b1ee` | BSD-3 (AVB authors) |
| external/e2fsprogs (mke2fs fork)            | `3eb17241db7cd4408cc1bce9d25b602465ace8ff` | GPL-2.0 / LGPL-2.1 |
| external/f2fs-tools (make_f2fs fork)        | `c64468cb6397fb63bded0f549438b472f7e7cf88` | GPL-2.0 / LGPL-2.1 |
| external/fmtlib (built into libbase)        | `e3bef0ad2e9d4ea38ba3b4b2b59e0514f7025fed` | MIT (fmt)          |
| external/googletest (gtest_prod.h only)     | `9bcfc87429e9a9e02ccf2b8424b748f05c4842a5` | BSD-3              |
| external/zlib                               | `8731e6760935ad5289fd64c37d28155a0fa289e3` | Zlib               |
| external/xz-embedded (libxz, for `flash-x`) | `d2c16535d139cb185e89120452531bba6b36d3c6` | 0BSD / public domain |
| external/bzip2 (libbz, for `flash-x`)       | `3395226d307f42172f7f2350f1f54a62ca394353` | BSD-like           |

System libraries (like Arch's own android-tools): `zlib`, `libcrypto`
(OpenSSL — liblp metadata SHA256 and `flash-x`'s payload checks),
`libstdc++`/`libc++`. BoringSSL is **not** built; nothing here needs TLS.
No protobuf either: `flash-x` parses the payload manifest with its own
minimal reader, and no adb host lib is used. The Windows build swaps
`libcrypto` for `shim/win_compat/openssl/sha.h` over libavb's SHA-256 (the
same shim liblp already uses there), and compiles libxz/libbz statically —
mingw has no cross `liblzma`/`libbz2` in Arch's repos.

Header-only reuse from the tree: `libavb` (AVB footer constants),
`bootimg.h` (boot/vendor-boot header structs), `libstorage_literals`.

`fastboot --version` reports `PLATFORM_TOOLS_VERSION` via a generated shim
header (default `37.0.3`, the platform-tools release matching the pinned
snapshot; override with `-DPLATFORM_TOOLS_VERSION=...`).

## Build

    ./scripts/fetch-aosp.sh                                          # once: ../aosp-fastboot
    cmake -B build-native -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    cmake --build build-native -j$(nproc)
    ./build-native/fastboot_selftest                                 # unit checks (no device)
    bash scripts/test-ux.sh                                          # full UX smoke suite
    makepkg -f                                                       # package (x86_64)

### Windows (cross-compiled; CI-built, like Google's)

Google builds the official Windows `fastboot.exe` with **mingw-w64 GCC, i686**
(soong `x86_windows_host.go`: `-DUSE_MINGW`; `AdbWinApi` pins
`compile_multilib "32"`), not MSVC — the sources are POSIX-flavored
(`getopt_long`, `flock`, `unistd.h`). We reproduce that exactly:

    cmake -B build-win32 -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake
    cmake --build build-win32
    # → build-win32/fastboot.exe (static libstdc++/libgcc, PE32 i386)
    #   + AdbWinApi.dll / AdbWinUsbApi.dll copied next to it (ship all three,
    #     same layout as Google's platform-tools zip)

Same genuine upstream sources and same UX features (colors, progress bar,
Did-you-want, all four languages). Windows-specific substitutions, all
mirroring soong's `windows:` blocks: `usb_windows.cpp` + Google's prebuilt
AdbWinApi (vendored in `win-prebuilt/usb/`, also fetched sparsely by
`fetch-aosp.sh` from `development/host/windows`), `errors_windows.cpp`/
`utf8.cpp` instead of `errors_unix.cpp`, `sockets_windows.cpp` et al. instead
of the unix socket TUs, no `cmsg.cpp`/`event_tag_map.cpp`, zlib compiled from
`external/zlib`, and liblp's `<openssl/sha.h>` satisfied by a 3-function shim
over libavb's SHA256 (`shim/win_compat/`) — same digests, no OpenSSL needed.
mke2fs/make_f2fs are `not_windows` upstream and not built.

Smoke-test the .exe on Linux via wine (`bash scripts/test-ux-wine.sh`); CI
runs it natively on a `windows-latest` runner.

GCC works too (drop the `-DCMAKE_*_COMPILER` flags). Knobs:
`-DFASTBOOT_BUILD_FS_TOOLS=OFF` skips mke2fs/make_f2fs;
`-DFASTBOOT_USE_LIBCXX=ON` links libc++ instead of libstdc++ (upstream soong
host builds use libc++_static, but nothing in this chain needs it — Arch's
android-tools fastboot itself links libstdc++).

## Run

The commands are `mfastboot` and its alias `fastboot-meowarch` (both symlinks
to the same binary). `mfastboot` is short; the alias keeps old scripts
working. Neither collides with the distro's android-tools, which owns
`/usr/bin/fastboot` — both packages install side by side.

USB (real phones): works wherever platform-tools works —

    mfastboot devices                 # bootloader mode
    mfastboot flash boot boot.img
    mfastboot -w                      # formats userdata (uses bundled mke2fs/make_f2fs)

If `mfastboot devices` is empty but `lsusb` sees the phone, it's udev
permissions — install Android udev rules (Arch: `android-udev` AUR) or run
as root.

TCP/UDP fastboot (emulators, network fastboot):

    mfastboot -s tcp:192.168.1.20:5554 devices

### MeowArchMobile additions

    mfastboot --list-langs              # en, zh_CN, zh_TW, ja
    mfastboot --lang=zh_CN devices      # one-shot language override
    LANG=ja_JP.UTF-8 mfastboot --help   # or via the usual locale variables
    mfastboot --no-color ...            # plain output (NO_COLOR=1 also works)
    mfastboot --color ...               # force colors even on a pipe
    mfastboot --no-progress ...         # no bar (NO_PROGRESS=1 also works)
    mfastboot --shell-completion=bash   # completion script (also zsh, fish)

Typo handling — errors out immediately (before any `< waiting for any
device >`), with a suggestion when something is close:

    $ mfastboot flass boot boot.img
    mfastboot: error: unknown command flass
    Did you want 'flash'?
    Run 'mfastboot --help' for usage.

Progress bar (tty only): renders **one line, repainted in place** on the
`Sending/Writing/Fetching/Uploading` lines, with percent, bytes, instantaneous
speed (MiB/s, sampled over a short ring buffer) and ETA, then cleans the line
back to upstream's exact `OKAY [x.xxxs]` format. Bootloader INFO chatter hides
the bar, prints, and the bar resumes.

The frame is assembled in memory, measured in *display columns* (CJK counts
two — the translated prologs used to overflow an 80-column terminal and every
frame then stayed on screen), and truncated to the terminal width, re-queried
each frame so resizes are picked up. When the line is too narrow the detail is
dropped in a fixed order — ETA, then the byte counters, then everything but
the percentage — and finally the prolog itself is shortened with an ellipsis.
Bar and field widths are budgeted rather than measured per frame, so the line
does not jitter as the speed text changes length.

Updates stay smooth on big partitions too. A `flash super super.img` reaches
the driver as a handful of multi-hundred-megabyte raw chunks (libsparse hands
one callback per chunk), and those used to become single transport writes —
the callback only fires when a write *returns*, so the bar sat frozen for the
whole chunk (seconds at USB speed) and then jumped straight to 30-40%. Every
transport write is now split at 1 MiB in `SendBuffer(buf, size)`, which covers
all callers at once: file mappings, sparse extents and resume buffers. The
split is protocol-transparent — the device consumes exactly the bytes DATA
announced regardless of how they are framed, and the USB backend already
submitted ≤256 KiB URBs internally. `tests/test_sparse_progress.py` builds a
one-chunk sparse image and asserts no gap between frames exceeds 1.5s
(pre-fix it is ~5s on the 76 MiB chunk it uses).

Windows: `ENABLE_VIRTUAL_TERMINAL_PROCESSING` is switched on for the console
handle at startup (Windows Terminal and conhost both leave it off, so `\r`
and `\033[K` were being printed as literal text and every frame appended to
the line until it wrapped). Windows terminals also do not export `TERM`, so the
"TERM must be set" gate is POSIX-only; only an explicit `TERM=dumb` opts out.
On a console that cannot do ANSI at all, the bar degrades to printing one
complete line at the end instead of smearing frames.

Byte-parity guarantees (checked in CI): with colors/progress off (any pipe)
and `LANG=en`, `--help`/`--version`/error output match upstream exactly —
except the five extra options appended to the help, the `flash-x` command row
(rendered inside upstream's own `flashing:` section, right after
`flash vendor_boot:RAMDISK` and its `--dtb` modifier), and the `Did you want`
hint replacing the bare `unknown command` line. The parity test strips only the
`flash-x` entry before diffing, so every upstream line is still compared byte
for byte wherever our addition sits.

### `flash-x`: flash straight out of a payload.bin

    mfastboot flash-x <partition> <payload.bin> [<entry-name>]

`payload.bin` is the OTA image container inside a factory/OTA zip. Upstream
fastboot cannot read it: you have to unpack it first (`payload-dumper-go`,
`magiskboot`, `unzip` + python), then flash the resulting `.img`. `flash-x`
does both in one step:

    mfastboot flash-x boot_a payload.bin          # entry "boot" (suffix stripped)
    mfastboot flash-x boot payload.bin boot_b     # explicit entry name
    mfastboot flash-x system payload.bin          # same for dynamic partitions

What it does:

* reads the `CrAU` header (major version 2) and the protobuf
  `DeltaArchiveManifest`, parsed by a small built-in reader — no libprotobuf
  dependency;
* replays the partition's install operations into a temp image, decoding
  `REPLACE` (raw), `REPLACE_XZ` and `REPLACE_BZ` through AOSP's own
  `external/xz-embedded` and `external/bzip2`, and materializing `ZERO`/
  `DISCARD` ranges as holes;
* verifies SHA-256 twice over — each operation blob against its
  `data_sha256_hash`, and the finished image against
  `new_partition_info.hash` (the same check update_engine's filesystem verifier
  performs), so a truncated or corrupt payload fails before anything is
  written to the device;
* hands the temp file to upstream's own `FlashTask`, so sparse re-splitting,
  logical-partition resize, vbmeta rewriting, `--slot` and the progress bar all
  behave exactly as `flash` does. The temp file is unlinked as soon as the
  flash returns.

Two things to know before using it on a big partition:

* Extraction writes a **full uncompressed temp image** to disk before the
  flash starts, so you need free space equal to the partition's size (a
  `super` entry wants several GiB). The location is `TMPDIR` on Linux
  (`/tmp` by default — often a tmpfs, i.e. RAM) and `%TMP%`/`GetTempPathW` on
  Windows. Point `TMPDIR` at a real disk for large extractions:
  `TMPDIR=/var/tmp mfastboot flash-x super payload.bin`.
* The image is sized with `ftruncate64` on Windows, because the mingw i686
  build's `off_t` is 32 bits without `_FILE_OFFSET_BITS=64`; a plain
  `ftruncate` would silently clamp anything over 2 GiB. Verified end to end
  with a 2.2 GiB `super` entry on both builds.

Limits, stated plainly: only **full** payloads work (`minor_version == 0`). A
delta/incremental payload's `SOURCE_COPY`, `SOURCE_BSDIFF`, `PUFFDIFF`,
`BROTLI_BSDIFF`, `ZUCCHINI` and `LZ4DIFF_*` operations read the partition as it
currently exists on the device, which fastboot cannot do; `flash-x` refuses
those with an explicit message rather than producing a half-written image. An
xz blob carrying a SHA-256 integrity check decodes fine but its xz-level check
is skipped, since xz-embedded cannot compute SHA-256 — the manifest hashes
above cover it, and a test pins that behaviour (with `XZ_DEC_ANY_CHECK` absent
that stream is rejected outright, so this is the define doing work, not luck).

Extraction reports progress on its own bar (`Extracting 'boot' from
payload.bin`), then the flash reports on the usual one; `--no-progress` and
`NO_PROGRESS=1` silence both. Errors and the help row are localized in all four
languages.

`tests/make_payload.py` builds real payloads — any codec, multiple ops, delta
ops, corrupt blobs, hashes on/off, missing `dst_length`, short `data_length`,
every xz check type — and `tests/test_flash_x.py` flashes them over TCP
against the mock device, comparing the transmitted bytes with what went in: 36
checks (including ten malformed/hostile payloads that must fail cleanly), run in
`scripts/test-ux.sh`, in the wine suite, and natively on `windows-latest` in CI. The same set runs against the ASAN build
locally. One bug it exists to catch: xz-embedded builds its CRC tables at run
time, and forgetting `xz_crc32_init()` makes every stream fail with
`XZ_DATA_ERROR` instead of anything that names the cause.

### Shell completions (bash / zsh / fish)

The binary generates its own completion scripts, so the vocabulary always
matches the build — commands and long options come from the same tables that
power Did-you-want, descriptions from the same generated help rows, and
`--lang` completes the compiled-in language list:

    mfastboot --shell-completion=bash > /usr/share/bash-completion/completions/mfastboot
    mfastboot --shell-completion=zsh  > /usr/share/zsh/site-functions/_mfastboot
    mfastboot --shell-completion=fish > /usr/share/fish/vendor_completions.d/mfastboot.fish

Each shell autoloads its completion by *command name*, so the package installs
the same script a second time under `fastboot-meowarch` (`_fastboot-meowarch`,
`fastboot-meowarch.fish`). The scripts themselves register for both names
(`complete -F _mfastboot mfastboot fastboot-meowarch`, `#compdef mfastboot
fastboot-meowarch`, `complete -c mfastboot -c fastboot-meowarch`).

Both halves matter: dropping either one leaves `mfastboot` with no completion
at all — either fish/bash find no file to autoload for that name, or the file
they do find only declares rules for the long name. `scripts/test-ux.sh`
asserts both the file pair and the double registration.

The Arch package runs exactly these at package() time (that is why the
upstream 2017-era `fastboot.bash` is no longer shipped: it predates half of
today's command set and knows nothing about our options).

What completes: all commands and options before/instead of a command;
partitions for the *first* argument of `flash`/`flash:raw`/`erase`/`format`/
`fetch` and of `flash-x` (any file for its payload argument, partition names
again for the optional entry name); `*.img` files and directories for the *second and later* arguments of
`flash`/`flash:raw` (so `mfastboot flash boot_a <TAB>` offers `./boot.img`,
not another partition name), any file for `fetch`'s output argument, and
`*.img` for `boot`/`stage`/`wipe-super`; `*.zip` after `update`;
getvar variable names after `getvar`; slots after `--slot`/`--set-active`/
`set_active` (both `--slot a` and `--slot=a` forms); reboot targets after
`reboot`; `flashing`/`gsi`/`snapshot-update` subcommands; languages after
`--lang`; serials of currently connected devices after `-s` (calls
`fastboot devices`).

Deliberately hidden from `--help` (byte-parity); unknown shells exit 1 with
an error. All three scripts are functionally tested in `scripts/test-ux.sh`
(bash/fish drives inline; zsh via `scripts/test-completions.zsh`, skipped
when zsh is absent), including the flash-second-argument file rule.

## Known quirks (all upstream behavior, not build bugs)

* `make_f2fs -S <size>` SIGFPEs below ~64 MiB (division by zero in the
  overprovisioning math) — the system `make_f2fs` from f2fs-tools does the
  same with `-g android`.
* `mke2fs` without `MKE2FS_CONFIG` falls back to `/etc/mke2fs.conf`, which on
  a modern distro (e2fsprogs ≥ 1.47) enables `orphan_file`/`metadata_csum_seed`
  that the 1.46.6-based fork rejects. fastboot always points `MKE2FS_CONFIG`
  at the bundled Android profile, so this only affects manual invocation.

## License

AOSP sources keep their upstream licenses (Apache-2.0 / BSD-3 / GPL-2.0 as
tabled above). This project's own glue — CMakeLists.txt, cmake/, shims,
patches, packaging — is GPL-3.0 (see ../LICENSE).

## Acknowledgements

* **The Android Open Source Project** — fastboot, libsparse, liblp,
  libziparchive, libbase, liblog, and the Android forks of e2fsprogs /
  f2fs-tools.
* **Android Tools (android-tools package maintainers)** — prior art for
  building fastboot off-Android.
