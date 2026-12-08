#!/usr/bin/env bash
#
# FileMon end-to-end test suite.
#
# Everything runs inside a throw-away temporary folder: FileMon's config,
# backups, logs and PID file are redirected there, so your real data and any
# FileMon you have running are never touched.
#
# Usage: ./test_script.sh        (or: make test)
# The fanotify (--track-processes) test runs only if "sudo -n" works.

set -u

GREEN='\033[0;32m'
RED='\033[0;31m'
YELLOW='\033[1;33m'
NC='\033[0m'

PASSED=0
FAILED=0

pass() { echo -e "${GREEN}[PASS]${NC} $1"; PASSED=$((PASSED + 1)); }
fail() {
    echo -e "${RED}[FAIL]${NC} $1"
    FAILED=$((FAILED + 1))
    # On GitHub Actions, also report the failure as a (publicly visible)
    # annotation, with the end of FileMon's log for context.
    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        local ctx=""
        if [ -n "${LOG:-}" ]; then
            ctx=$( { cat "$LOG" 2>/dev/null || sudo -n cat "$LOG" 2>/dev/null; } | tail -n 6)
        fi
        [ -f "${SANDBOX:-}/fg.out" ] && ctx="$ctx"$'\n'"--- fg.out:"$'\n'"$(tail -n 4 "$SANDBOX/fg.out")"
        ctx=${ctx//'%'/'%25'}; ctx=${ctx//$'\n'/'%0A'}; ctx=${ctx//$'\r'/}
        echo "::error title=FAIL: $1::$ctx"
    fi
}
info() { echo -e "${YELLOW}[INFO]${NC} $1"; }
quiet() { "$@" >/dev/null 2>&1; }

check() { # check "description" command...
    local desc=$1; shift
    if "$@"; then pass "$desc"; else fail "$desc"; fi
}

wait_for() { # retry a command for up to 5 s
    for _ in $(seq 1 50); do
        if "$@" >/dev/null 2>&1; then return 0; fi
        sleep 0.1
    done
    return 1
}

wait_idle() { # wait (up to 60 s) until the log stops growing for 1 s
    local prev=-1 cur
    for _ in $(seq 1 60); do
        cur=$(wc -l < "$LOG" 2>/dev/null || echo 0)
        [ "$cur" -eq "$prev" ] && return 0
        prev=$cur
        sleep 1
    done
    return 1
}

FILEMON="$(cd "$(dirname "$0")" && pwd)/filemon"
SANDBOX="$(mktemp -d "${TMPDIR:-/tmp}/filemon-test.XXXXXX")"
export XDG_CONFIG_HOME="$SANDBOX/config"     # no user config file is read
export XDG_RUNTIME_DIR="$SANDBOX/run"
unset FILEMON_CONFIG
mkdir -p "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME"
FG_PID=""

# Each phase gets its own storage.
use_storage() {
    export FILEMON_BACKUP_DIR="$SANDBOX/$1/backup"
    export FILEMON_LOG_DIR="$SANDBOX/$1/logs"
    LOG="$FILEMON_LOG_DIR/filemon.log"
    STORE="$FILEMON_BACKUP_DIR"
}

start_fg() { # start_fg <args...>: run FileMon in the foreground in the background
    "$FILEMON" start "$@" >"$SANDBOX/fg.out" 2>&1 &
    FG_PID=$!
    wait_for "$FILEMON" status
}

stop_fg() {
    "$FILEMON" stop >/dev/null 2>&1
    [ -n "$FG_PID" ] && wait "$FG_PID" 2>/dev/null
    FG_PID=""
}

cleanup() {
    stop_fg
    if [ -n "${SUDO_OK:-}" ]; then sudo -n -E "$FILEMON" stop >/dev/null 2>&1; fi
    rm -rf "$SANDBOX" 2>/dev/null || { [ -n "${SUDO_OK:-}" ] && sudo -n rm -rf "$SANDBOX"; }
}
trap cleanup EXIT

versions_of() { "$FILEMON" list "$1" | grep -c '~'; }
# versions FILE OP N: compare the version count *each time it is called*
# (so it can be retried by wait_for; "$(...)" in the arguments would be
# evaluated only once).
versions_at_least() { [ "$(versions_of "$1")" -ge "$2" ]; }
versions_exactly()  { [ "$(versions_of "$1")" -eq "$2" ]; }
records_at_least()  { [ "$(find "$STORE/versions" -type f | wc -l)" -ge "$1" ]; }
log_has()     { grep -qF -- "$1" "$LOG"; }
objects()     { find "$STORE/objects" -type f 2>/dev/null | wc -l; }
newest()      { "$FILEMON" list "$1" | grep '~' | tail -1 | awk '{print $NF}'; }

echo "=========================================="
echo " FileMon test suite"
echo " sandbox: $SANDBOX"
echo "=========================================="

info "Building..."
make -C "$(dirname "$FILEMON")" >/dev/null || { echo "Build failed"; exit 1; }

WATCH="$SANDBOX/watched"
OUTSIDE="$SANDBOX/outside"
mkdir -p "$WATCH/existing_sub" "$OUTSIDE"
use_storage main

# ==========================================================================
info "Basic commands"
check "--help works"                     quiet "$FILEMON" --help
check "--version works"                  quiet "$FILEMON" --version
check "unknown command is rejected"      bash -c "! '$FILEMON' bogus >/dev/null 2>&1"
"$FILEMON" status >/dev/null; rc=$?
check "status exits 3 when not running"  [ "$rc" -eq 3 ]
check "start rejects missing folder"     bash -c "! '$FILEMON' start /nonexistent/dir >/dev/null 2>&1"
check "start without a folder or config fails clearly" \
      bash -c "'$FILEMON' start 2>&1 | grep -q 'no folder to watch'"
mkdir -p "$FILEMON_BACKUP_DIR"
check "start refuses to watch its own backup folder" \
      bash -c "! '$FILEMON' start '$FILEMON_BACKUP_DIR' >/dev/null 2>&1"

# ==========================================================================
info "Watching and backups (keep 3, exclude *.swp)"
check "FileMon starts"                   start_fg "$WATCH" --keep 3 --exclude '*.swp'
check "status shows the watched folder"  bash -c "'$FILEMON' status | grep -qF '$WATCH'"
check "second instance is refused"       bash -c "! '$FILEMON' start '$OUTSIDE' >/dev/null 2>&1"

echo "hello" > "$WATCH/top.txt"
check "file in root is backed up"        wait_for versions_at_least "$WATCH/top.txt" 1
check "  ...log shows CREATE"            log_has "CREATE     $WATCH/top.txt"
echo "deep" > "$WATCH/existing_sub/deep.txt"
check "file in sub-folder has its real path" wait_for log_has "$WATCH/existing_sub/deep.txt"
check "file in sub-folder is backed up"  wait_for versions_at_least "$WATCH/existing_sub/deep.txt" 1
mkdir -p "$WATCH/new/inner"; echo "fresh" > "$WATCH/new/inner/f.txt"
check "file in a new folder tree is backed up" wait_for versions_at_least "$WATCH/new/inner/f.txt" 1
mv "$WATCH/new" "$WATCH/renamed"; sleep 0.3
echo "after rename" > "$WATCH/renamed/inner/g.txt"
check "renamed folder reports its new path" wait_for log_has "$WATCH/renamed/inner/g.txt"
mkdir -p "$OUTSIDE/incoming"; echo "moved in" > "$OUTSIDE/incoming/m.txt"
mv "$OUTSIDE/incoming" "$WATCH/incoming"
check "folder moved in is watched and backed up" wait_for versions_at_least "$WATCH/incoming/m.txt" 1
echo "x" > "$WATCH/ignored.swp"; sleep 0.5
check "--exclude pattern is ignored"     bash -c "! grep -q ignored.swp '$LOG'"
ln -s "$WATCH" "$WATCH/loop_link"; echo "alive" > "$WATCH/after_link.txt"
check "symlink loop does not hang FileMon" wait_for versions_at_least "$WATCH/after_link.txt" 1

# ==========================================================================
info "Content-addressed, compressed, verified storage"
obj_count=$(objects)
echo "hello" > "$WATCH/same_as_top.txt"
check "identical content in another file is backed up" wait_for versions_at_least "$WATCH/same_as_top.txt" 1
check "  ...but stored only once (de-duplication)" [ "$(objects)" -eq "$obj_count" ]
sum=$(sha256sum "$WATCH/top.txt" | cut -c1-64)
obj=$(find "$STORE/objects" -name "${sum:2}*" | head -1)
check "stored object is named by the file's SHA-256" [ -n "$obj" ]
check "stored object is gzip-compressed" bash -c "[ \"\$(head -c2 '$obj' | od -An -tx1 | tr -d ' ')\" = 1f8b ]"
check "  ...and readable with zcat"     bash -c "zcat '$obj' | grep -qx hello"
check "stored objects are read-only"    [ "$(stat -c %a "$obj")" = "400" ]
before=$(versions_of "$WATCH/top.txt")
echo "hello" > "$WATCH/top.txt"; sleep 0.5; wait_idle
check "saving identical content adds no version" [ "$(versions_of "$WATCH/top.txt")" -eq "$before" ]
for i in 1 2 3 4 5; do echo "version $i" > "$WATCH/top.txt"; sleep 0.2; done
check "--keep 3 limits versions per file" wait_for versions_exactly "$WATCH/top.txt" 3
dd if=/dev/urandom of="$WATCH/big.bin" bs=1M count=8 status=none
wait_for versions_at_least "$WATCH/big.bin" 1; wait_idle
check "a big file written in many chunks is backed up once" [ "$(versions_of "$WATCH/big.bin")" -eq 1 ]
check "verify reports everything OK"   quiet "$FILEMON" verify
check "stats shows a summary"          bash -c "'$FILEMON' stats | grep -q 'Files protected'"

# ==========================================================================
info "No feedback loop"
wait_idle
lines1=$(wc -l < "$LOG"); sleep 2; lines2=$(wc -l < "$LOG")
check "log does not grow while idle"   [ "$lines1" -eq "$lines2" ]

# ==========================================================================
info "Recovery"
latest=$(newest "$WATCH/top.txt")
rm "$WATCH/top.txt"
check "recover restores to the original location" \
      bash -c "'$FILEMON' recover '$latest' >/dev/null && grep -qx 'version 5' '$WATCH/top.txt'"
check "recover refuses to overwrite without --force" bash -c "! '$FILEMON' recover '$latest' >/dev/null 2>&1"
check "recover --force overwrites"     quiet "$FILEMON" recover "$latest" --force
check "recover --to <folder> works"    bash -c "'$FILEMON' recover '$latest' --to '$OUTSIDE' >/dev/null && test -f '$OUTSIDE/top.txt'"
check "recover --to <new folder>/ creates the folder" \
    bash -c "'$FILEMON' recover '$latest' --to '$OUTSIDE/new/sub/' >/dev/null && test -f '$OUTSIDE/new/sub/top.txt'"
check "path traversal in a backup name is rejected" bash -c "! '$FILEMON' recover '../../etc/passwd' >/dev/null 2>&1"
check "unknown backup name is rejected" bash -c "! '$FILEMON' recover 'x~0123456789abcdef~20260101T000000.000000Z' >/dev/null 2>&1"
chmod 700 "$WATCH/existing_sub/deep.txt"; echo "deep v2" > "$WATCH/existing_sub/deep.txt"
wait_for versions_at_least "$WATCH/existing_sub/deep.txt" 2
deep=$(newest "$WATCH/existing_sub/deep.txt")
rm -rf "$WATCH/existing_sub"; sleep 0.3
check "list works for a file whose folder was deleted" \
    bash -c "'$FILEMON' list '$WATCH/existing_sub/deep.txt' | grep -qF '$deep'"
check "  ...also with '..' in the missing part" \
    bash -c "'$FILEMON' list '$WATCH/existing_sub/gone/../deep.txt' | grep -qF '$deep'"
check "recover recreates a deleted folder" bash -c "'$FILEMON' recover '$deep' >/dev/null && test -f '$WATCH/existing_sub/deep.txt'"
check "recover keeps file permissions"  [ "$(stat -c %a "$WATCH/existing_sub/deep.txt")" = "700" ]

# ==========================================================================
info "Stopping"
t0=$(date +%s%N)
check "stop succeeds"                  quiet "$FILEMON" stop
ms=$(( ($(date +%s%N) - t0) / 1000000 ))
check "stop is quick (${ms} ms)"       [ "$ms" -lt 3000 ]
wait "$FG_PID" 2>/dev/null; FG_PID=""
"$FILEMON" status >/dev/null; rc=$?
check "status says not running after stop" [ "$rc" -eq 3 ]

# ==========================================================================
info "Integrity: damaged backups are detected"
victim=$(newest "$WATCH/renamed/inner/g.txt")
vobj=$(find "$STORE/objects" -type f -name "$(sha256sum "$WATCH/renamed/inner/g.txt" | cut -c3-64)*" | head -1)
chmod 600 "$vobj"; printf 'garbage' > "$vobj"
check "verify detects a damaged object" bash -c "! '$FILEMON' verify >/dev/null 2>&1"
cp "$WATCH/renamed/inner/g.txt" "$SANDBOX/g.orig"
check "recover refuses a damaged backup" bash -c "! '$FILEMON' recover '$victim' --force >/dev/null 2>&1"
check "  ...and leaves the current file untouched" cmp -s "$WATCH/renamed/inner/g.txt" "$SANDBOX/g.orig"

info "Garbage collection"
rm -f "$vobj"
objs_before=$(objects)
check "gc --now succeeds"              quiet "$FILEMON" gc --now
check "gc removed content of pruned versions" [ "$(objects)" -lt "$objs_before" ]
check "verify reports the missing object" bash -c "'$FILEMON' verify | grep -q MISSING"

# ==========================================================================
info "Config file, multiple folders, JSON log, log rotation, size limit"
use_storage cfg
A="$SANDBOX/multi/a"; B="$SANDBOX/multi/b"; mkdir -p "$A" "$B"
cat > "$XDG_CONFIG_HOME/bad.conf" <<EOF
watch = $A
nonsense = 1
EOF
check "unknown config setting is reported with its line" \
      bash -c "'$FILEMON' -c '$XDG_CONFIG_HOME/bad.conf' config 2>&1 | grep -q 'bad.conf:2: unknown setting'"
mkdir -p "$XDG_CONFIG_HOME/filemon"
cat > "$XDG_CONFIG_HOME/filemon/config" <<EOF
# test config
watch = $A
watch = $B
log_format = json
log_max_size = 4K
log_keep = 2
max_file_size = 1K
keep = 0
EOF
check "the shipped example config is valid" quiet "$FILEMON" -c "$(dirname "$FILEMON")/contrib/config.example" config
check "config command shows config-file values" bash -c "'$FILEMON' config | grep -q 'max_file_size *= 1K'"
check "start uses the folders from the config file" start_fg
echo "in a" > "$A/a.txt"; echo "in b" > "$B/b.txt"
check "both folders are watched"       wait_for bash -c "test \$('$FILEMON' list | grep -c '~') -ge 2"
head -c 4096 /dev/urandom > "$A/too_big.bin"
check "files over max_file_size are skipped and logged" wait_for bash -c "grep -q '\"SKIPPED\".*too_big' '$LOG'"
for i in $(seq 1 40); do echo "line $i" > "$A/f$i.txt"; done
check "log is rotated at log_max_size"  wait_for test -f "$LOG.1"
check "every log line is valid JSON"    python3 -c "
import json,sys
for f in ['$LOG','$LOG.1']:
    for line in open(f):
        json.loads(line)
"
stop_fg
rm -f "$XDG_CONFIG_HOME/filemon/config"

# ==========================================================================
info "Suspicious-activity alerts"
use_storage alert
V="$SANDBOX/victim"; mkdir -p "$V"
MARK="$SANDBOX/alert_ran"
cat > "$XDG_CONFIG_HOME/alert.conf" <<EOF
keep = 1
alert_encrypted_files = 5
alert_mass_changes = 0
alert_command = echo "\$FILEMON_ALERT" > '$MARK'
EOF
check "FileMon starts with alerts" start_fg -c "$XDG_CONFIG_HOME/alert.conf" "$V"
for i in $(seq 1 6); do yes "plain text document number $i" | head -c 4000 > "$V/doc$i.txt"; done
check "documents are backed up"        wait_for records_at_least 6
for i in $(seq 1 6); do head -c 4000 /dev/urandom > "$V/doc$i.txt"; done
check "encrypted-looking rewrites are flagged SUSPICIOUS" wait_for log_has "SUSPICIOUS"
check "an ALERT is raised"             wait_for log_has "ALERT"
check "alert_command runs with the reason" wait_for grep -q "encrypted-looking" "$MARK"
check "status shows the alert"         bash -c "'$FILEMON' status | grep -q ALERT"
check "old versions are kept during the alert (keep=1 ignored)" \
      [ "$(versions_of "$V/doc6.txt")" -ge 2 ]
check "clear-alert clears it"          bash -c "'$FILEMON' clear-alert | grep -q 'Alert cleared' && ! '$FILEMON' status | grep -q ALERT"
stop_fg

use_storage mass
cat > "$XDG_CONFIG_HOME/mass.conf" <<EOF
alert_mass_changes = 30
alert_window = 60
EOF
M="$SANDBOX/mass"; mkdir -p "$M"
check "FileMon starts (mass-change threshold 30)" start_fg -c "$XDG_CONFIG_HOME/mass.conf" "$M"
for i in $(seq 1 35); do echo "$i" > "$M/f$i"; done
for i in $(seq 1 35); do rm "$M/f$i"; done
check "mass deletion raises an ALERT"  wait_for log_has "files changed, renamed or deleted"
stop_fg

# ==========================================================================
info "Initial backup and daemon mode with storage inside the watched folder"
use_storage daemon
export FILEMON_BACKUP_DIR="$WATCH/.filemon/backup"
export FILEMON_LOG_DIR="$WATCH/.filemon/logs"
LOG="$FILEMON_LOG_DIR/filemon.log"; STORE="$FILEMON_BACKUP_DIR"
check "start --daemon --initial-backup returns" quiet "$FILEMON" start "$WATCH" --daemon --initial-backup
check "daemon is running"              quiet "$FILEMON" status
check "--initial-backup saved existing files" wait_for versions_at_least "$WATCH/after_link.txt" 1
echo "daemon" > "$WATCH/d.txt"
check "daemon backs files up"          wait_for versions_at_least "$WATCH/d.txt" 1
wait_idle
lines1=$(wc -l < "$LOG"); sleep 2; lines2=$(wc -l < "$LOG")
check "own storage inside the watched folder is ignored (no loop)" [ "$lines1" -eq "$lines2" ]
check "no backups of backups"          bash -c "! '$FILEMON' list | grep -q '^/.*/\.filemon/'"
check "daemon stops"                   quiet "$FILEMON" stop

# ==========================================================================
info "Dot-files, unusual names and editor-style saves"
use_storage names
N="$SANDBOX/names"; mkdir -p "$N"
NL="$N/two"$'\n'"lines.txt"
check "FileMon starts"                 start_fg "$N"
echo "SECRET=1" > "$N/.env"
check "a dot-file is backed up and listed" wait_for versions_at_least "$N/.env" 1
printf 'odd\n' > "$NL"
check "a name with a line break is backed up" wait_for versions_at_least "$NL" 1
check "  ...shown escaped in list"     bash -c "'$FILEMON' list | grep -qxF '$N/two\\nlines.txt'"
check "  ...and the log stays one line per event" \
      bash -c "grep -F 'BACKUP' '$LOG' | grep -qF 'two\\nlines.txt (saved as two?lines.txt~'"
echo "v1" > "$N/doc.txt"; wait_for versions_at_least "$N/doc.txt" 1
echo "v2" > "$N/.doc.txt.tmp" && mv "$N/.doc.txt.tmp" "$N/doc.txt"
check "an editor-style save (temp file + rename) is backed up" wait_for versions_at_least "$N/doc.txt" 2
wait_idle
check "  ...and the temp file leaves no version behind" \
      bash -c "! '$FILEMON' list | grep -qF '.doc.txt.tmp'"
echo "v3" > "$N/doc.txt.save-1234" && mv "$N/doc.txt.save-1234" "$N/doc.txt"
check "  ...also when the temp file is not hidden" wait_for versions_at_least "$N/doc.txt" 3
wait_idle
check "  ...which leaves no version behind either" \
      bash -c "! '$FILEMON' list | grep -qF 'doc.txt.save-1234'"
echo "long-lived" > "$N/kept.txt"; wait_for versions_at_least "$N/kept.txt" 1
stop_fg
check "gc keeps the content of dot-file backups" quiet "$FILEMON" gc --now
dotname=$(newest "$N/.env"); rm "$N/.env"
check "  ...so a dot-file can still be restored" \
      bash -c "'$FILEMON' recover '$dotname' >/dev/null && grep -qx 'SECRET=1' '$N/.env'"
nlname=$(newest "$NL"); rm "$NL"
check "a name with a line break is restored exactly" \
      bash -c "'$FILEMON' recover '$nlname' >/dev/null && [ \"\$(cat \"\$1\")\" = odd ]" _ "$NL"
check "verify reports everything OK"   quiet "$FILEMON" verify
gone=$(newest "$N/kept.txt")
find "$STORE/objects" -type f -name "$(sha256sum "$N/kept.txt" | cut -c3-64)*" -delete
check "restoring a version whose content is gone says so" \
      bash -c "'$FILEMON' recover '$gone' --force 2>&1 | grep -q 'content of this backup is missing'"

# ==========================================================================
if sudo -n true 2>/dev/null; then
    SUDO_OK=1
    info "Process tracking (fanotify, running with sudo)"
    use_storage fan
    P="$SANDBOX/procs"; mkdir -p "$P"
    check "start --track-processes as root" sudo -n -E "$FILEMON" start "$P" --track-processes --daemon
    sleep 0.5
    # A writer that stays alive briefly after closing the file, so its name
    # can still be read from /proc (see README: short-lived processes are
    # logged by PID only).
    python3 -c "f = open('$P/who.txt', 'w'); f.write('who wrote me'); f.close(); import time; time.sleep(3)" &
    check "log names the program that wrote the file" wait_for sudo -n grep -q "by python3 (pid" "$LOG"
    sh -c 'echo short-lived > "$1"' _ "$P/quick.txt"
    check "a short-lived writer is still logged with its PID" \
          wait_for sudo -n grep -qE "MODIFY .*quick.txt.*by .*pid [0-9]+" "$LOG"
    check "file was backed up"         wait_for bash -c "sudo -n -E '$FILEMON' list '$P/who.txt' | grep -q '~'"
    check "root daemon stops"          quiet sudo -n -E "$FILEMON" stop
else
    info "Skipping fanotify test (needs passwordless sudo)"
    check "--track-processes without root fails clearly" \
          bash -c "'$FILEMON' start '$WATCH' --track-processes 2>&1 | grep -q 'needs root'"
fi

# ==========================================================================
echo
echo "=========================================="
if [ "$FAILED" -eq 0 ]; then
    echo -e " ${GREEN}All $PASSED tests passed${NC}"
else
    echo -e " ${RED}$FAILED failed${NC}, $PASSED passed"
fi
echo "=========================================="
[ "$FAILED" -eq 0 ]
