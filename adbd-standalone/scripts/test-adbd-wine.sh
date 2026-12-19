#!/bin/bash
# test-adbd-wine.sh — smoke tests for the Windows (mingw i686) adbd.exe under
# wine.
# ---------------------------------------------------------------------------
# The Linux suites (test-adb.sh, test-adb-wine.sh in adb-standalone) exercise
# the *client*. This one runs the daemon itself: adbd.exe listens on a TCP
# port inside wine, and a native Linux adb client drives it over the network.
# That covers exactly the parts that only exist in the Windows build —
# sysdeps_win32's FD indirection, adb_writev over WSABUF, the CreateProcessW
# shell service, and file_sync_service's Windows path handling.
#
# Usage: bash scripts/test-adbd-wine.sh [adbd.exe] [adb-client]
#        (defaults: build-win32/adbd.exe, ../adb-standalone/build-native/adb)
#
# Requires: wine, and a native adb client (skipped, not failed, when absent).
set -uo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
ADBD="${1:-$HERE/build-win32/adbd.exe}"
ADB="${2:-$HERE/../adb-standalone/build-native/adb}"
PORT="${ADBD_WIN_TEST_PORT:-15555}"
# The client talks to its OWN adb server, not the developer's on 5037: that
# server may already hold a stale "localhost:$PORT" transport from an earlier
# run of this suite, and its automatic reconnect then races the new daemon.
SERVER_PORT="${ADBD_WIN_SERVER_PORT:-15601}"
PASS=0; FAIL=0; SKIP=0

ok()   { echo "  ok   $*"; PASS=$((PASS+1)); }
bad()  { echo "  FAIL $*"; FAIL=$((FAIL+1)); }
skip() { echo "  skip $*"; SKIP=$((SKIP+1)); }

command -v wine >/dev/null 2>&1 || { echo "wine not found"; exit 2; }
[ -f "$ADBD" ] || { echo "no adbd.exe at $ADBD (cross-build it first)"; exit 2; }
if [ ! -x "$ADB" ]; then
    echo "no adb client at $ADB; nothing to drive the daemon with (skipped)"
    exit 0
fi

export WINEDEBUG=-all
# Quiet wine: no first-run prefix chatter, no Mesa/GL noise.
export WINEDLLOVERRIDES="mscoree,mshtml="
TMP="$(mktemp -d /tmp/adbdwine.XXXXXX)"
ADBD_PID=""
cleanup() {
    [ -n "$ADBD_PID" ] && kill "$ADBD_PID" 2>/dev/null
    "$ADB" disconnect "localhost:$PORT" >/dev/null 2>&1
    "$ADB" kill-server >/dev/null 2>&1
    rm -rf "$TMP"
}
trap cleanup EXIT

# The daemon's whole stdout/stderr goes to a file (never a pipe: the inherited
# handles of forked children would keep a pipe open past adbd's own exit).
LOG="$TMP/adbd.log"

# Every adb invocation below uses this server socket.
export ADB_SERVER_SOCKET="tcp:localhost:$SERVER_PORT"

echo "== 0. pre-flight =="
"$ADBD" --version 2>&1 | grep -v "MESA\|pci id" > "$TMP/version.txt"
if grep -q "Android Debug Bridge Daemon version" "$TMP/version.txt"; then
    ok "wine runs adbd.exe ($(head -1 "$TMP/version.txt" | tr -d '\r'))"
else
    echo "  FATAL wine cannot run $ADBD:"; head -8 "$TMP/version.txt"
    echo "== summary: 0 passed, 1 failed, 0 skipped =="
    exit 1
fi

echo "== 1. TCP listener =="
# ADBD_NO_AUTH and ADBD_PORT are this project's additions (patches 0002 and
# 0003) — on Windows they go through adb_getenv(), which reads the UTF-8
# shadow of the UTF-16 environment (patch 0007).
# No --device_banner override: the banner is what the client parses to decide
# the transport state ("device::..." is a device, anything else is "host").
# ADBD_SHELL=cmd.exe: wine has no PowerShell 7 and its powershell.exe is a
# no-op stub, so the daemon's pwsh -> powershell -> cmd.exe preference would
# land on the stub. Real Windows uses pwsh/Windows PowerShell without this.
ADBD_NO_AUTH=1 ADBD_PORT="$PORT" ADBD_SHELL=cmd.exe timeout 600 wine "$ADBD" \
    > "$LOG" 2>&1 &
ADBD_PID=$!
LISTENING=0
for _ in $(seq 1 30); do
    sleep 1
    grep -q "listening on tcp:$PORT" "$LOG" 2>/dev/null && { LISTENING=1; break; }
done
if [ "$LISTENING" = "1" ]; then
    ok "listens on tcp:$PORT"
else
    echo "  FATAL adbd.exe did not start:"; grep -v "MESA\|pci id" "$LOG" | head -8
    echo "== summary: 0 passed, 1 failed, 0 skipped =="
    exit 1
fi
# Not just bound: the transport has to complete and authenticate.
"$ADB" start-server >/dev/null 2>&1
"$ADB" connect "localhost:$PORT" > "$TMP/connect.txt" 2>&1
DEV=""
for _ in $(seq 1 20); do
    DEV="$("$ADB" devices | awk -v d="localhost:$PORT" '$1 == d && $2 == "device" {print $1}')"
    [ -n "$DEV" ] && break
    sleep 1
done
if [ -n "$DEV" ]; then
    ok "a native adb client attaches ($DEV)"
else
    echo "  FATAL the client cannot attach:"; cat "$TMP/connect.txt"
    grep -v "MESA\|pci id" "$LOG" | tail -10
    echo "== summary: 0 passed, 1 failed, 0 skipped =="
    exit 1
fi
S="-s localhost:$PORT"

echo "== 2. shell service (CreateProcessW) =="
# Output goes through anonymous pipes into the shell-v2 protocol; cmd.exe
# writes CRLF, so compare with the line ending stripped.
OUT="$("$ADB" $S shell "echo win32-shell" 2>&1 | tr -d '\r\n')"
if [ "$OUT" = "win32-shell" ]; then ok "shell runs a command and returns its output"
else bad "shell output: $(echo "$OUT" | tr '\n' '|' | head -c 160)"; fi

"$ADB" $S shell "exit 3" >/dev/null 2>&1
RC=$?
if [ "$RC" = "3" ]; then ok "the child's exit code reaches the client"
else bad "exit code: expected 3, got $RC"; fi

OUT="$("$ADB" $S exec-out "echo exec-out" 2>&1 | tr -d '\r\n')"
if [ "$OUT" = "exec-out" ]; then ok "exec-out (raw, no protocol) works"
else bad "exec-out: $(echo "$OUT" | tr '\n' '|' | head -c 160)"; fi

# Interactive shell with piped stdin: the shell must read the commands, and
# exit / EOF must end the session instead of hanging (kIdCloseStdin closes the
# child's stdin pipe on the Windows side).
printf 'echo from-stdin\r\nexit\r\n' | timeout 15 "$ADB" $S shell > "$TMP/stdin-shell.txt" 2>&1
RC=$?
OUT="$(tr -d '\r' < "$TMP/stdin-shell.txt")"
if [ "$RC" = "0" ] && echo "$OUT" | grep -q "from-stdin"; then
    ok "shell with piped stdin runs commands and exits on EOF"
else
    bad "piped stdin shell: rc=$RC out=$(echo "$OUT" | tr '\n' '|' | head -c 160)"
fi

echo "== 3. file_sync =="
# $TMP is a host directory; inside wine it is a drive (the prefix's Z: maps to
# /). Push and pull through the daemon and compare bytes on both sides.
mkdir -p "$TMP/src/sub"
echo "hello from the host" > "$TMP/src/a.txt"
head -c 300000 /dev/urandom > "$TMP/src/sub/random.bin"
WIN_TMP="$(winepath -w "$TMP" 2>/dev/null)"
if [ -z "$WIN_TMP" ]; then
    # winepath may print Windows-style backslashes; Z:\<abs path> is the
    # default mapping and is what the prefix uses everywhere.
    WIN_TMP="Z:${TMP//\//\\}"
fi

"$ADB" $S push "$TMP/src/a.txt" "$WIN_TMP\\pushed.txt" > "$TMP/push.txt" 2>&1
if grep -q "1 file pushed" "$TMP/push.txt" && cmp -s "$TMP/src/a.txt" "$TMP/pushed.txt"; then
    ok "push creates a new file (adb_open O_CREAT, patch 0012)"
else bad "push: $(tr '\n' '|' < "$TMP/push.txt" | head -c 200)"; fi

# The parent does not exist yet: file_sync_service must mkdir -p it, which on
# Windows means splitting the path on '\' (patch 0010).
"$ADB" $S push "$TMP/src/a.txt" "$WIN_TMP\\newdir\\deep\\b.txt" > "$TMP/push2.txt" 2>&1
if grep -q "1 file pushed" "$TMP/push2.txt" && cmp -s "$TMP/src/a.txt" "$TMP/newdir/deep/b.txt"; then
    ok "push creates missing parent directories"
else bad "push into a missing directory: $(tr '\n' '|' < "$TMP/push2.txt" | head -c 200)"; fi

"$ADB" $S push "$TMP/src" "$WIN_TMP\\tree" > "$TMP/push3.txt" 2>&1
if grep -q "2 files pushed" "$TMP/push3.txt" && cmp -s "$TMP/src/sub/random.bin" "$TMP/tree/sub/random.bin"; then
    ok "recursive push of a directory"
else bad "directory push: $(tr '\n' '|' < "$TMP/push3.txt" | head -c 200)"; fi

"$ADB" $S pull "$WIN_TMP\\tree" "$TMP/back" > "$TMP/pull.txt" 2>&1
if grep -q "2 files pulled" "$TMP/pull.txt" && diff -r "$TMP/src" "$TMP/back"; then
    ok "recursive pull byte-exact"
else bad "pull: $(tr '\n' '|' < "$TMP/pull.txt" | head -c 200)"; fi

# Overwrites truncate in place — the created file must not keep old bytes.
head -c 500000 /dev/urandom > "$TMP/src/sub/random.bin.old"
cp "$TMP/src/sub/random.bin.old" "$TMP/src/sub/random.bin"
"$ADB" $S push "$TMP/src/sub/random.bin" "$WIN_TMP\\tree\\sub\\random.bin" > /dev/null 2>&1
if cmp -s "$TMP/src/sub/random.bin" "$TMP/tree/sub/random.bin"; then
    ok "re-push overwrites without stale tail"
else bad "overwrite left the old bytes in place"; fi

echo "== 4. forward =="
FWD="$("$ADB" $S forward tcp:18080 tcp:18081 2>&1)"
if [ -n "$FWD" ] && "$ADB" $S forward --list 2>/dev/null | grep -q "tcp:18080"; then
    ok "forward is accepted and listed ($FWD)"
else bad "forward: $(echo "$FWD" | tr '\n' '|')"; fi
"$ADB" $S forward --remove tcp:18080 >/dev/null 2>&1

"$ADB" disconnect "localhost:$PORT" >/dev/null 2>&1
echo "== summary: $PASS passed, $FAIL failed, $SKIP skipped =="
[ "$FAIL" -eq 0 ]
