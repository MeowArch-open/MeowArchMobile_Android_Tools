# cmake/win32.cmake — Windows (mingw-w64 i686) cross build of adbd.exe
# ============================================================================
# Works with either mingw-w64 family: the Debian i686-w64-mingw32 GCC
# (cmake/mingw-i686.cmake) or llvm-mingw clang (cmake/mingw-aarch64.cmake,
# aarch64-w64-mingw32). Runtime choice is llvm-mingw's ucrt build, which needs
# Windows 10 or later; _WIN32_WINNT stays 0x0601 (Windows 7 API surface, as in
# soong) so the code only calls what every supported Windows has.
#
# Global defines: -DUSE_MINGW -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0601;
# -mno-ms-bitfields is added for GCC only (see below).
# MSVC is not an option for adbd for the same reason it is not for adb: the
# sources are POSIX-flavored and Google only ever built them with mingw.
#
# What the daemon does NOT get on Windows, and what replaces it:
#   * USB (FunctionFS) — a Linux kernel interface. TCP only.
#   * Linux epoll — fdevent_poll.cpp replaces fdevent_epoll.cpp, exactly as
#     soong's libadb_windows_srcs does for the host client.
#   * forkpty()/PTY shells — sources/shell/shell_service_windows.cpp launches
#     the command with CreateProcessW (cmd.exe) over socketpairs; no terminal
#     emulation, and the shell-v2 protocol still works.
#   * The framework auth service — sources/adbd_auth/adbd_auth_windows.cpp
#     keeps the key list empty, so ADBD_NO_AUTH=1 (patch 0002) is how a client
#     gets in. See README "Windows".
#   * JDWP and the Android-only service verbs (fb:, root:, tcpip:, reboot:,
#     ...) — shim/jdwp_stub_windows.cpp and the sources' own
#     #if defined(__ANDROID__) guards.
#   * pkg-config third-party libraries — Arch ships no mingw cross packages for
#     zlib/lz4/zstd/brotli or libcap, so the AOSP external/ checkouts are
#     compiled here instead (the same copies soong builds into the official
#     Windows adb, so the compression wire format matches). libcap has no
#     Windows counterpart and none is needed: there are no file capabilities
#     to apply.
#
# Same source swaps as soong's windows block for the shared libraries:
#   libbase: errors_windows.cpp + utf8.cpp replace errors_unix.cpp; cmsg.cpp is
#     dropped (SCM_RIGHTS over a unix socketpair). The distinct _WIN32 twins of
#     several files are used instead of their POSIX versions (see CMakeLists).
#   libcutils: sockets_windows.cpp + the *_windows socket TUs replace the unix
#     ones; socket_local_* do not exist on Windows.
#   liblog: event_tag_map.cpp is dropped (needs sys/mman.h).
#   libadb: sysdeps_win32.cpp + sysdeps/win32/{errno,stat}.cpp replace
#     sysdeps_unix.cpp + sysdeps/posix/network.cpp.
#
# Flags are global where they have to be (soong's windowsCflags): the
# _FILE_OFFSET_BITS=64 define changes mingw's struct stat layout AND the wstat
# entry point the adb_stat() TU and its callers must agree on — see
# adb-standalone/cmake/win32.cmake for the measurement.
#
# Usage (from adbd-standalone/):
#   cmake -B build-win32 -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake \
#         -DADBD_USE_LIBCXX=OFF \
#         -DHOST_PROTOC="$PWD/build-native/protobuf/protoc"
#   cmake --build build-win32
# HOST_PROTOC is mandatory: protoc must run on the build machine. Build the
# native tree first (cmake -B build-native && cmake --build build-native).
# Output: build-win32/adbd.exe

set(WIN32_BUILD TRUE)

add_compile_definitions(
    USE_MINGW
    __USE_MINGW_ANSI_STDIO=1
    __STDC_CONSTANT_MACROS
    _WIN32_WINNT=0x0601
    WINVER=0x0601
    _POSIX_THREAD_SAFE_FUNCTIONS # localtime_r/gmtime_r in mingw <time.h>
    # MUST be global, not per-target: mingw's <sys/stat.h> picks both the
    # struct layout and the wstat entry point from it. sysdeps/win32/stat.cpp
    # fills the struct in one TU and file_sync_service.cpp reads st_size in
    # another; a mismatch hands directory listings a garbage size (measured
    # in adb-standalone: a size taken from the wrong offset, Block::resize()
    # to it, std::bad_alloc).
    _FILE_OFFSET_BITS=64
)
add_compile_options(-Wno-ignored-attributes   # clang-only annotations on GCC
                    -Wno-thread-safety
                    -Wno-unused-parameter)

# -mno-ms-bitfields is a GCC-only option (clang's spelling is -mms-bitfields,
# and clang already defaults to natural bitfield layout for mingw targets).
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    add_compile_options(-mno-ms-bitfields)
endif()

# Every compiler needs -municode at link time: it selects the unicode CRT
# start object (crt2u.o), whose startup sets _wenviron and calls wmain().
# sysdeps_win32.cpp defines wmain() and main.cpp's Windows path LOG(FATAL)s on
# a missing _wenviron, so without it adbd.exe starts and dies immediately.
# Both GCC and llvm-mingw clang accept it as a link option.
set(WIN32_MUNICODE_FLAG -municode)
