# mingw-aarch64.cmake — Windows on ARM64 (aarch64-w64-mingw32) adbd.exe
# ============================================================================
# Toolchain: llvm-mingw's clang driver with the aarch64-w64-mingw32 target.
# Microsoft's own ARM64 build of the platform tools is built with MSVC, which
# cannot compile adbd's POSIX-flavored sources (getopt_long, unistd.h, ...);
# llvm-mingw is the only mingw-w64 CRT that ships an ARM64 target.
#
# Why clang and not GCC: Debian ships no aarch64-w64-mingw32 GCC, and GCC's
# mingw targets are x86-only in practice. llvm-mingw also ships libc++, which
# is what ADBD_USE_LIBCXX=ON links (adb's adb/types.h static_asserts require
# it, and clang has no libstdc++ for this target).
#
# Pick the runtime flavour to match the machine:
#   * ucrt (default) — universal CRT, Windows 10 1809+ incl. Windows 11 on
#     ARM. The archive name carries -ucrt.
#   * msvcrt — older Windows; set the toolchain dir to the -msvcrt release.
#
# Setup (once, on the build machine):
#   curl -LO https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz
#   tar -xJf llvm-mingw-*.tar.xz -C /opt
#
# Usage (from adbd-standalone/):
#   cmake -B build-win-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-aarch64.cmake \
#         -DADBD_USE_LIBCXX=ON \
#         -DHOST_PROTOC="$PWD/build-native/protobuf/protoc"
#   cmake --build build-win-arm64
# (LLVM_MINGW defaults to /opt/llvm-mingw; pass -DLLVM_MINGW=... otherwise.)
# Output: build-win-arm64/adbd.exe (PE32+ Aarch64)
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(LLVM_MINGW /opt/llvm-mingw CACHE PATH "llvm-mingw installation (contains bin/aarch64-w64-mingw32-clang)")

get_filename_component(LLVM_MINGW "${LLVM_MINGW}" ABSOLUTE)
if(NOT EXISTS "${LLVM_MINGW}/bin/aarch64-w64-mingw32-clang")
    message(FATAL_ERROR
        "LLVM_MINGW=${LLVM_MINGW} has no bin/aarch64-w64-mingw32-clang — "
        "download a llvm-mingw release (see the header of this file)")
endif()

set(_prefix "${LLVM_MINGW}/bin/aarch64-w64-mingw32")
# The target-triple-prefixed driver wrappers pass --target for us and find
# the sysroot relative to their own location.
set(CMAKE_C_COMPILER   ${_prefix}-clang)
set(CMAKE_CXX_COMPILER ${_prefix}-clang++)
set(CMAKE_RC_COMPILER  ${_prefix}-windres)
set(CMAKE_AR           ${_prefix}-ar)
set(CMAKE_RANLIB       ${_prefix}-ranlib)
set(CMAKE_STRIP        ${_prefix}-strip)

set(CMAKE_FIND_ROOT_PATH ${LLVM_MINGW}/aarch64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Same seeding as the i686 toolchain: find_package(Threads) cannot probe in a
# cross build; libc++ uses the winpthreads layer below it.
set(CMAKE_THREAD_LIBS_INIT "-lpthread")
set(CMAKE_HAVE_THREADS_LIBRARY 1)
set(CMAKE_USE_PTHREADS_INIT 1)
set(THREADS_PREFER_PTHREAD_FLAG OFF)

# Self-contained exe: -static links libc++, libc++abi, libunwind and
# winpthread statically. The only imports left are API sets that are part of
# Windows itself (KERNEL32, ADVAPI32, WS2_32, ... and the api-ms-win-crt-*
# ucrtbase split). Without it, llvm-mingw's default links libwinpthread-1.dll,
# which nobody wants to ship next to adbd.exe.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
