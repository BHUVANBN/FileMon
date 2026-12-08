# FileMon Technical Guide

How FileMon 3 works inside, which Linux and systems-programming concepts it uses, and why
it is designed the way it is. For *using* FileMon, see [README.md](README.md).

## Contents

1. [Big picture](#1-big-picture)
2. [Watching files: inotify](#2-watching-files-inotify)
3. [Who changed it: fanotify](#3-who-changed-it-fanotify)
4. [The event loop: poll and signals](#4-the-event-loop-poll-and-signals)
5. [The backup store](#5-the-backup-store)
6. [Restoring safely](#6-restoring-safely)
7. [Retention and garbage collection](#7-retention-and-garbage-collection)
8. [Detecting ransomware-like activity](#8-detecting-ransomware-like-activity)
9. [Logging: a producer/consumer queue](#9-logging-a-producerconsumer-queue)
10. [Process management: daemon, PID lock, alert commands](#10-process-management-daemon-pid-lock-alert-commands)
11. [Configuration](#11-configuration)
12. [Error handling and robustness](#12-error-handling-and-robustness)
13. [Testing and quality tooling](#13-testing-and-quality-tooling)
14. [Design decisions and trade-offs](#14-design-decisions-and-trade-offs)

---

## 1. Big picture

```text
                 ┌─────────────── main thread ────────────────┐   ┌─ logger thread ─┐
 kernel          │                                            │   │                 │
 ┌─────────┐ fd  │  watcher_run(): poll() on                  │   │  pops lines,    │
 │ inotify │────►│   • inotify fd   → handle_event()          │   │  writes file,   │
 └─────────┘     │   • fanotify fd  → handle_proc_event()     │   │  rotates        │
 ┌─────────┐ fd  │        │                                   │   │                 │
 │fanotify │────►│        ├─► backup_create()  (backup.c)     │   └───────▲─────────┘
 └─────────┘     │        ├─► detector_record_*() (detector.c)│           │
                 │        └─► logger_write() ─────────────────┼── queue ──┘
                 │   once an hour: backup_prune_all(), backup_gc()
                 └────────────────────────────────────────────┘
```

| File | Responsibility |
|---|---|
| `main.c` | Command line, merging defaults/config/env/flags, commands, daemon start-up, PID lock, signals |
| `config.c` | Config file parser, defaults, `~` expansion, size/bool parsing |
| `watcher.c` | inotify watches, wd→path table, rename tracking, event loop, fanotify glue, alerts, maintenance |
| `backup.c` | Content-addressed store: create, restore, list, verify, gc, stats, alert flag |
| `detector.c` | Sliding-window counters for alerts |
| `procwatch.c` | fanotify setup and event decoding |
| `logger.c` | Thread-safe bounded queue, text/JSON formatting, rotation |
| `sha256.c` | SHA-256 |
| `utils.c` | Path helpers, `mkdir -p`, timestamps, checked allocation |

Event handling, backups and alerts all happen on one thread, so they never need locks.
The only shared data structure is the log queue.

## 2. Watching files: inotify

`inotify` is a kernel API that delivers file-system events through a file descriptor.

```c
int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
int wd = inotify_add_watch(fd, "/home/you/Documents",
                           IN_CREATE | IN_CLOSE_WRITE | IN_DELETE |
                           IN_MOVED_FROM | IN_MOVED_TO | IN_ONLYDIR | IN_DONT_FOLLOW);
```

`read(fd, …)` then returns a packed sequence of variable-length records:

```c
struct inotify_event {
    int      wd;       /* which watch */
    uint32_t mask;     /* what happened */
    uint32_t cookie;   /* pairs MOVED_FROM with MOVED_TO */
    uint32_t len;      /* length of name[] including padding */
    char     name[];   /* file name, relative to the watched folder */
};
```

Key points FileMon handles:

- **Not recursive.** A watch covers one directory. FileMon walks the tree at start and adds
  a watch to every sub-folder, and to new ones as `IN_CREATE | IN_ISDIR` events arrive. When
  a folder appears, files may already have been written into it before its watch existed,
  so FileMon scans the new folder and backs those files up too.
- **Events carry a wd, not a path.** FileMon keeps a **wd → path table** (`watch_entry_t`).
  Without it, an event in `a/b/c/` can't be turned into a full path.
- **Renames.** `IN_MOVED_FROM` and `IN_MOVED_TO` carry the same `cookie`. For a folder
  renamed inside the tree, FileMon rewrites the stored paths of that folder and all its
  sub-folders; the watches themselves stay valid because they follow the inode. A
  `MOVED_FROM` with no matching `MOVED_TO` in the same batch means the folder left the
  tree, so its watches are removed. A `MOVED_TO` with no match means a folder came in from
  outside, so it is watched and scanned.
- **Editor-style saves.** Many editors save by writing a temp file and renaming it over
  the original. The temp file is backed up when it is closed; when it is then renamed
  onto a watched path, the new path is backed up and `backup_forget_temp()` removes the
  temp path's versions, but only if *all* of them are younger than 30 s and the newest has
  the same content as the new backup (so nothing is lost, the content stays under the
  real name). It does nothing while an alert is active.
- **`IN_CLOSE_WRITE` instead of `IN_MODIFY`.** `IN_MODIFY` fires on every `write()` call;
  a program saving a large file may call `write()` thousands of times. `IN_CLOSE_WRITE`
  fires once, when the file is closed, which is exactly "a save".
- **Iterate by real record size.** Each record is `sizeof(struct inotify_event) + len`
  bytes, so the loop always advances by that amount *before* handling the event, so no
  early `continue` can ever make it spin.
- **`IN_IGNORED`** means the kernel removed a watch (folder deleted); its table entry is
  dropped. **`IN_Q_OVERFLOW`** means events were lost; it is logged.
- **No symlinks.** `IN_DONT_FOLLOW` and `lstat()` keep FileMon out of symlink loops.
  `inotify_add_watch` returns the *same* wd for a directory already watched, which is used
  as a second guard against visiting anything twice.
- **Self-exclusion.** The backup and log folders are excluded by path. Otherwise writing
  a log line would be an event, which writes a log line, and so on forever.

Limits: each watch costs kernel memory and counts against
`/proc/sys/fs/inotify/max_user_watches`; the event queue holds
`/proc/sys/fs/inotify/max_queued_events` (16,384 by default).

## 3. Who changed it: fanotify

inotify tells *what* changed, never *who*. `fanotify` (root only) reports the PID of the
process behind each event:

```c
int fd = fanotify_init(FAN_CLASS_NOTIF | FAN_CLOEXEC | FAN_NONBLOCK, O_RDONLY | O_LARGEFILE);
fanotify_mark(fd, FAN_MARK_ADD | FAN_MARK_MOUNT, FAN_CLOSE_WRITE, AT_FDCWD, dir);
```

Each event (`struct fanotify_event_metadata`) carries `pid` and an open `fd` for the file.
FileMon turns the fd into a path with `readlink("/proc/self/fd/N")`, then closes it, and
reads the program name from `/proc/<pid>/comm` and the user from `/proc/<pid>/status`.
Notification-mode fanotify only hands over the PID, so a writer that exits immediately
after closing the file (`echo text > file`) can be gone before `/proc` is read; it is then
logged as `by pid N (process already exited)`. Getting a guaranteed name would need
*permission* events, which block every program on the filesystem until FileMon answers,
too risky for a backup tool.

A mount mark reports the *whole filesystem*, so FileMon keeps only events for files whose
parent folder is in its watch table (this also applies the exclusions). With tracking on,
inotify is asked for everything *except* `IN_CLOSE_WRITE`; that event comes from fanotify
instead, so every save is logged once, with its author.

## 4. The event loop: poll and signals

```c
while (!stop) {
    poll(fds, 2, 1000);   /* inotify fd + fanotify fd, 1-second timeout */
    …read and handle events…
}
```

- The inotify fd is **non-blocking**; `poll()` waits for data.
- `SIGINT`, `SIGTERM` and `SIGHUP` are installed with `sigaction()` **without
  `SA_RESTART`**, so a signal interrupts `poll()` with `EINTR` and the loop sees the flag
  at once. The handler only sets a `volatile sig_atomic_t`, the only thing that is safe to
  do in a signal handler (no `printf`, no `malloc`).
- The 1-second timeout is a safety net (a signal arriving just before `poll()` is noticed
  within a second) and drives the hourly maintenance.

The result is a shutdown of about 0.1 s and a process that uses no CPU while idle.

## 5. The backup store

### Layout

```text
backup/
  objects/ab/cdef…(.gz)     content, file name = SHA-256 of the *uncompressed* content
  versions/<path-id>/<name> one text record per saved version
  tmp/                      work area (same filesystem, for atomic rename)
  ALERT                     alert flag
```

A version record:

```text
version=3
time=1795718850
size=3200
mode=644
sha256=d72ce5…
object=d72ce5….gz
entropy=2.5841
path=/home/you/Documents/reports/q3.txt
```

The record is one `key=value` per line, so a path containing a control character (a
line break is legal in Linux file names) is written escaped (`\n`, `\xNN`) in `path=` and
exactly, hex-encoded, in an extra `pathhex=` line, which readers prefer. The version's
name shows such characters as `?` so it can be typed; `list`, `stats`, `recover` and the
text log show them escaped.

Every directory scan of the store includes names that start with a dot: versions of
`.env` or `.bashrc` are named `.env~<id>~<stamp>`. (Before 3.0.1 they were skipped, which
hid them from `list` and let `gc` delete their content.)

### Content addressing

Naming content by its hash gives:

- **De-duplication for free.** Identical content (two copies of a file, or a file saved back
  to an earlier state) maps to the same object, which is stored once.
- **Integrity checking.** Re-hashing an object and comparing with its name detects any
  corruption (`filemon verify`, and every restore).
- **Simple "unchanged" detection.** If the new hash equals the newest version's hash, nothing
  is recorded.

`<path-id>` is a 64-bit FNV-1a hash of the original absolute path. It groups a file's
versions in one directory, so finding "the newest version of this file" reads only that
file's versions, not the whole store.

### One pass over the file

`backup_create()` reads the source exactly once, in 64 KB chunks, and for every chunk:

1. updates the SHA-256,
2. updates a 256-entry byte histogram (for entropy),
3. writes it through zlib (`gzwrite`) into a temp file in `tmp/`.

Then:

```text
hash == newest version's hash?  → delete temp, return UNCHANGED
object already stored?          → delete temp (de-duplicated)
otherwise                       → chmod 0400, rename(temp, objects/ab/cdef….gz)
write the version record to tmp/, fsync, link() it to versions/<id>/<name>
```

- **`rename()` and `link()` are atomic.** A reader sees either nothing or a complete file,
  never a half-written one, even after a crash or power cut. That is why `tmp/` lives
  inside the store: both operations only work within one filesystem.
- **`link()` instead of `rename()` for the record** because `link()` fails with `EEXIST`,
  which makes the unique name selection race-free (retry with the next microsecond).
- **`O_NOFOLLOW | O_NONBLOCK` on open, then `fstat()` on the fd** guarantee we back up a
  regular file and not whatever a symlink points to (and never hang on a FIFO).
- `fsync()` before linking makes sure the data is on disk before it becomes visible.

### Compression

zlib's gzip format is used so that any object can be inspected with `zcat`. Reading uses
`gzdopen(fd, "rb")`, which reads uncompressed files transparently too, so stores created
with `compress = no` (or mixed) just work.

## 6. Restoring safely

`backup_restore()`:

1. validates the name (`<base>~<16 hex>~<digits/T/Z/.>`, no `/`), so a name like
   `../../etc/passwd` is rejected before any path is built;
2. refuses an existing destination unless `--force`;
3. recreates missing parent folders;
4. decompresses into a **temp file in the destination folder** (named
   `.filemon-restore-XXXXXX`, which the watcher ignores), hashing as it goes;
5. **only if the hash matches** the record: `fchmod()` to the original permissions,
   `fsync()`, then `rename()` over the destination.

A damaged backup therefore can never replace a good file: the temp file is deleted and
the command reports `damaged (checksum mismatch)`.

## 7. Retention and garbage collection

**Retention** deletes version *records*: beyond `keep` per file, or older than
`keep_days` (the age comes from the UTC timestamp in the name). The newest version is
always kept. It runs after each backup (for that file) and hourly for all files.

**Garbage collection** then deletes *objects* that no record references:

1. read every version record and collect the referenced object names (sorted array);
2. walk `objects/`, `bsearch()` each name, delete unreferenced ones;
3. delete stale files in `tmp/` left by an interrupted backup.

Two safety rules:

- objects younger than 10 minutes are kept (`--now` disables this), because a backup
  writes its object a moment *before* its record, and a concurrent `filemon gc` must not
  delete it in between;
- if **any** record can't be read, GC deletes nothing, because a damaged record must not
  cause the content it points to to be thrown away.

While an alert is active (and younger than `alert_hold` hours), retention is suspended,
so good versions survive an attack.

## 8. Detecting ransomware-like activity

### Entropy

Shannon entropy of a file's bytes, in bits per byte:

```text
H = − Σ p(b) · log2 p(b)      over byte values b = 0..255
```

English text is around 4–5, source code 4–5.5, and random or encrypted data is close to 8.0.
It is computed from the histogram gathered during the backup pass, so it costs nothing
extra. A rewrite is **suspicious** when:

```text
previous version entropy < 6.0   and   new entropy ≥ 7.2   and   size ≥ 1 KB
```

The "previous version was normal" condition is what keeps JPEGs, videos and zip files
(always high-entropy) from raising false alarms.

### Sliding window

`detector.c` keeps, for each kind of event, a ring buffer holding the timestamps of the
last *N* events (*N* = threshold). After adding an event, if the buffer is full and the
oldest of those *N* timestamps is within the window, *N* events happened inside the window:

```c
w->times[w->next] = now;  w->next = (w->next + 1) % cap;
if (filled == cap && now - w->times[w->next] < window) → alert
```

That is O(1) time and O(N) memory, with no allocation per event. Alerts are rate-limited
to one per window.

### On alert

The `ALERT` file is written atomically into the store (so the state survives restarts and
is visible to `status`), the event is logged, and `alert_command` is run (section 10).

## 9. Logging: a producer/consumer queue

Disk writes can be slow; event handling must not be. So `logger_write()` only formats the
line and appends it to a linked-list queue under a mutex, then signals a condition
variable. A dedicated thread waits on the condition variable, pops lines and writes them.

```text
main thread                     logger thread
lock; append; signal; unlock    lock; while empty: cond_wait; pop; unlock; fprintf; fflush
```

- **Bounded:** at 10,000 queued lines new lines are dropped and counted, and a note with the
  count is written later. Memory can't grow without limit under an event storm.
- **Clean shutdown:** `logger_destroy()` sets a flag, broadcasts, and joins the thread, which
  drains the queue first, so no line is lost.
- **Rotation:** the writer tracks the file size; past `log_max_size` it renames
  `filemon.log` → `.1` → `.2` … and reopens. Only the writer thread touches the file, so
  rotation needs no extra locking.
- **JSON:** strings are escaped (`"`, `\`, control characters as `\u00XX`); the timestamp
  is ISO 8601 with the UTC offset.

ThreadSanitizer runs on the whole test suite to confirm there are no data races.

## 10. Process management: daemon, PID lock, alert commands

### Starting in the background

```text
parent                                child
pipe(); fork()  ─────────────────────► setsid()            new session, no terminal
read(pipe) … waits                     acquire PID lock, start logger thread, add watches
                                       chdir("/"); stdin/out/err → /dev/null
◄───────────── "1" ─────────────────── write(pipe, "1")
print "started", exit 0               run event loop
```

- `fork()` happens **before** any thread is created (forking a multi-threaded process
  only copies the calling thread, a classic source of deadlocks).
- The **ready pipe** means `filemon start --daemon` reports real start-up errors (bad
  folder, already running, watch limit) instead of claiming success. If the child dies,
  the parent reads end-of-file and fails.
- Standard streams are redirected to `/dev/null` rather than closed. A closed fd 1 would
  be reused by the next `open()`, and a stray `printf` would then write into a backup.

### Single instance: flock()

The PID file (`$XDG_RUNTIME_DIR/filemon.pid`) holds the PID and watched folders, and the
running instance holds an exclusive **`flock()`** on it. "Is FileMon running?" means "is the
lock held?". The kernel releases the lock the moment the process dies, even on `SIGKILL`,
so a crash can never leave a stale PID file that blocks the next start, and the PID in the
file can't be a recycled number belonging to another program. `filemon stop` sends
`SIGTERM` and waits for the lock to disappear.

### Running the alert command

The daemon has two threads, and after `fork()` in a multi-threaded process only
async-signal-safe functions may be called (no `malloc`, so no `setenv`). FileMon
therefore builds the complete `envp` array (`FILEMON_ALERT=…`, `FILEMON_ALERT_PATH=…`)
**before** forking, and the child only calls `fork`, `setsid`, `execve` and `_exit`. A
double fork makes the command a child of init, so FileMon never waits for it and no
zombie processes accumulate.

## 11. Configuration

`config_t` is filled in four layers, each overriding the previous:

```text
config_defaults()  →  config_load(file)  →  config_apply_env()  →  command-line flags
```

The parser is line-based `key = value` with `#` comments and optional quotes. Unknown
keys and bad values are reported as `file:line:` errors and **stop start-up**: a typo
in a backup tool should fail loudly, not silently fall back to a default. Folders given on
the command line replace the config's `watch` list rather than adding to it.

## 12. Error handling and robustness

| Situation | Behaviour |
|---|---|
| File disappears before it can be backed up | silently skipped (temp files do this constantly) |
| Disk full / permission denied | logged as `ERROR` with the reason; FileMon keeps running |
| File larger than `max_file_size` | logged as `SKIPPED` |
| Sub-folder can't be watched | logged; the rest of the tree is still watched |
| Watch limit reached | clear message with the `sysctl` fix |
| Kernel event queue overflow | logged as `OVERFLOW` |
| Crash / power loss during a backup | at most a stale temp file (cleaned by GC); no partial objects or records |
| Damaged object | `verify` reports it; `recover` refuses it and changes nothing |
| Object missing (deleted by hand) | `verify` reports `MISSING`; `recover` says the content is missing and changes nothing |
| Allocation failure | `safe_malloc()` exits with a message instead of crashing later |
| `read()`/`write()` interrupted or partial | retried (`EINTR`) and looped until complete |

`errno` is saved immediately after a failing call, before any cleanup call can overwrite it.

## 13. Testing and quality tooling

`test_script.sh` is an end-to-end suite of about 90 checks. It runs real `filemon`
processes against real folders inside a temporary sandbox (`XDG_CONFIG_HOME`,
`XDG_RUNTIME_DIR`, `FILEMON_BACKUP_DIR`, `FILEMON_LOG_DIR` all point into it). It covers
every command, sub-folders, renames, moves, symlink loops, exclusions, de-duplication,
compression, checksums, tampering, GC, config errors, JSON validity, log rotation, both
alert types, daemon mode, and (with passwordless sudo) fanotify process tracking. It waits
for conditions rather than sleeping fixed times, so it also passes under slow sanitizer
builds.

| Tool | What it catches | How |
|---|---|---|
| `-Wall -Wextra -Werror -pedantic` (gcc and clang) | suspicious code, portability | every build |
| AddressSanitizer + UBSan | buffer overflows, use-after-free, leaks, undefined behaviour | `make asan && ./test_script.sh` |
| ThreadSanitizer | data races between the main and logger threads | `make tsan && ./test_script.sh` |
| cppcheck | static bugs (it found a dangling-pointer pattern during development) | `make static-analysis` |
| valgrind | leaks and invalid memory use in a live session | CI |
| shellcheck | shell-script mistakes in the test scripts | CI |

GitHub Actions runs gcc and clang × {normal, ASan, TSan} plus the lint job on every push.

## 14. Design decisions and trade-offs

| Decision | Why | Cost |
|---|---|---|
| Single-threaded event handling | No locks, simple reasoning, deterministic | A huge file being backed up delays other events (they queue in the kernel) |
| Plain files, no database | Inspectable with `ls`/`zcat`, copyable with `rsync`, nothing to corrupt as a whole | Listing all versions reads many small files |
| SHA-256 (own, portable implementation) | Strong content identity, no OpenSSL dependency | Measured ~260 MB/s for the whole uncompressed backup pass (hash + entropy + copy); coreutils' hardware-accelerated `sha256sum` hashes ~6× faster |
| gzip via zlib | Universal, `zcat`-able, fast enough | Lower ratio than zstd |
| Entropy heuristic for encryption | Cheap (histogram is free), effective for typical ransomware | Can be evaded by partial/slow encryption; tunable thresholds |
| Back up on close, not on every write | One version per save | A program that keeps a file open and writes for hours is backed up when it closes it |
| Keep the newest version forever | You can always get the last state of a deleted file | Deleted files' last versions stay until removed manually |
| One instance per user | Simple locking and storage ownership | Different folder sets need one config with several `watch` lines |

Ideas for the future: zstd compression, a `prune --file` command, encrypted backup
storage, a remote/off-site sync target, and fanotify FID mode (kernel ≥ 5.1) for
create/delete attribution.
