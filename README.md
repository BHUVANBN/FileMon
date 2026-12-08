# FileMon

**An automatic "undo" for your folders on Linux, with an alarm for ransomware.**

FileMon watches the folders you choose. Every time a file is saved, it quietly keeps a
copy of that version. If you delete a file by accident, overwrite it, or something
starts scrambling your files, you can bring back any earlier version with one command.

```text
$ filemon start ~/Documents --daemon
FileMon started in the background (PID 65165)
Watching: /home/you/Documents

  ... you edit, save, and accidentally delete q3.txt ...

$ filemon list ~/Documents/reports/q3.txt
/home/you/Documents/reports/q3.txt
  2026-11-27 00:57:30      2.9 KB  q3.txt~d72ce5636e9ae208~20261126T192730.549132Z
  2026-11-27 00:57:30      3.1 KB  q3.txt~d72ce5636e9ae208~20261126T192730.762788Z

$ filemon recover 'q3.txt~d72ce5636e9ae208~20261126T192730.762788Z'
Restored q3.txt~d72ce5636e9ae208~20261126T192730.762788Z
      -> /home/you/Documents/reports/q3.txt
```

FileMon is a single small C program (no services, no database, one library: zlib).
It uses about 2–3 MB of memory and no CPU while nothing is changing.

### Demo video

https://github.com/user-attachments/assets/00089a27-24ea-42b7-8fcf-535bf052c80a

A narrated 5:21 walkthrough with captions. It covers what FileMon does and how it works,
then shows real terminal output from building it, backing up and restoring files,
and catching a simulated ransomware attack.

[![CI](https://github.com/BHUVANBN/FileMon/actions/workflows/ci.yml/badge.svg)](https://github.com/BHUVANBN/FileMon/actions/workflows/ci.yml)

---

## Contents

- [What it does](#what-it-does)
- [How it works](#how-it-works)
- [Install](#install)
- [Quick start](#quick-start)
- [Commands](#commands)
- [Restoring files](#restoring-files)
- [Ransomware and mass-change alerts](#ransomware-and-mass-change-alerts)
- [Configuration](#configuration)
- [Running it permanently (systemd)](#running-it-permanently-systemd)
- [The log](#the-log)
- [Where data is stored](#where-data-is-stored)
- [Performance](#performance)
- [Limitations: please read](#limitations-please-read)
- [Troubleshooting](#troubleshooting)
- [For developers](#for-developers)

---

## What it does

| Feature | What it means for you |
|---|---|
| **Watches whole folder trees** | One or more folders, including every sub-folder, also ones created, renamed or moved in later. |
| **One backup per save** | A copy is made when a file is *closed after writing*, so a save is one backup even for a 1 GB file. |
| **Stores each content once** | Content is stored under its SHA-256 checksum. Ten identical files, or a file saved back to an earlier state, cost the space of one. |
| **Compressed** | Stored content is gzip-compressed (typically 40–90% smaller). |
| **Keeps N versions** | 10 per file by default, plus an optional age limit. The newest version of a file is never deleted. |
| **Safe restores** | `recover` checks the content against its checksum, restores atomically with the original permissions, recreates deleted folders, and never overwrites an existing file unless you say `--force`. |
| **Ransomware alarm** | Raises an alert when many files change at once or files suddenly turn into encrypted-looking data. Old versions are then protected from clean-up, and your own alert command (desktop notification, e-mail…) runs. |
| **Knows who did it** *(optional, root)* | With `--track-processes` the log shows which program changed each file, e.g. `by vim (pid 4242, uid 1000)`. |
| **Integrity checks** | `filemon verify` re-checks every stored backup against its checksum. |
| **Production plumbing** | Config file, systemd units, rotating text or JSON log, single-instance lock, man page. |

## How it works

```text
 you save a file
       │
       ▼
 ┌──────────────┐  "q3.txt was written     ┌─────────────────────────────────────────────┐
 │ Linux kernel │   and closed"            │ FileMon                                     │
 │  inotify     │ ───────────────────────► │  watcher ─► backup store                    │
 │ (fanotify)   │   (+ "by vim, pid 4242") │     │        • SHA-256 + gzip, one pass     │
 └──────────────┘                          │     │        • objects/ (content, once)     │
                                           │     │        • versions/ (one record/save)  │
                                           │     ├──────► detector: too many changes?    │
                                           │     │        encrypted-looking content?     │
                                           │     │        → ALERT, keep old versions     │
                                           │     └──────► logger thread → filemon.log    │
                                           └─────────────────────────────────────────────┘
```

1. FileMon asks the Linux kernel (**inotify**) to report changes in every watched folder,
   so there is no polling and no CPU use while nothing happens.
2. When a file has been **written and closed**, FileMon reads it once, and in that single
   pass computes its **SHA-256**, measures how random its bytes are (**entropy**) and
   **compresses** it into the store. If that content is already stored, nothing is
   written except a small version record.
3. The **detector** counts changes in a sliding time window and watches for files whose
   content goes from normal (text, documents) to random-looking (encrypted).
4. A separate **logger thread** writes the log, so slow disks never delay event handling.
5. Once an hour, old versions beyond your limits are cleaned up and unused content is deleted.

## Install

**Requirements:** Linux (kernel 2.6.37+; 5.x or newer recommended), a C compiler (gcc or
clang), `make`, and the zlib development headers.

```bash
# Debian / Ubuntu
sudo apt install build-essential zlib1g-dev
# Fedora / RHEL
sudo dnf install gcc make zlib-devel
# Arch
sudo pacman -S base-devel zlib

git clone https://github.com/BHUVANBN/FileMon.git
cd FileMon
make                 # builds ./filemon
make test            # optional: ~90 end-to-end checks, about 1 minute
sudo make install    # binary, man page (man filemon), example config and systemd units
```

No root? Install into your home directory instead:

```bash
make install PREFIX=~/.local      # -> ~/.local/bin/filemon
```

## Quick start

```bash
# 1. Start watching (foreground; Ctrl+C stops it)
filemon start ~/Documents

#    ...or in the background, several folders, skipping junk
filemon start ~/Documents ~/code --daemon --exclude node_modules --exclude '*.swp'

# 2. Check it
filemon status

# 3. Work normally. Later, see what versions exist
filemon list                            # everything
filemon list ~/Documents/report.txt     # one file (even if it's been deleted)

# 4. Restore one (copy the name from "list")
filemon recover 'report.txt~f90ca9d20dcd91c0~20261127T053212.741095Z'

# 5. Stop
filemon stop
```

> **Tip:** backup names contain `~`, so put them in single quotes in the shell.

To start it automatically at login, see [Running it permanently](#running-it-permanently-systemd).

## Commands

| Command | What it does |
|---|---|
| `filemon start [folder...]` | Start watching. With no folders, uses the `watch` lines of the config file. One FileMon runs per user. |
| `filemon stop` | Stop it (takes ~0.1 s). |
| `filemon status` | Running? Which folders? Where are backups and the log? Any alert? Exits `0` if running, `3` if not (handy in scripts). |
| `filemon list [file]` | All backups grouped by file, oldest first, or the versions of one file. |
| `filemon recover <backup-name>` | Restore a version to where the file was. |
| `filemon stats` | Files protected, versions, space used and saved, alert state, most-changed files. |
| `filemon verify` | Re-check every stored backup against its checksum. Exits `1` if anything is damaged or missing. |
| `filemon gc` | Apply the retention limits now and delete stored content no version needs. (FileMon also does this hourly by itself.) |
| `filemon clear-alert` | Clear an alert after you've checked your files. |
| `filemon config` | Show the settings actually in effect. |

`list-backups` and `restore` also work as aliases for `list` and `recover`.

### Options

| Option | For | Meaning |
|---|---|---|
| `-d`, `--daemon` | start | Run in the background. |
| `-k N`, `--keep N` | start | Versions kept per file. Default `10`; `0` = unlimited. |
| `--keep-days N` | start | Also delete versions older than N days (newest version is always kept). Default `0` = never. |
| `-e PAT`, `--exclude PAT` | start | Ignore files/folders whose **name** matches, e.g. `'*.swp'`, `node_modules`, `.git`. Repeatable. |
| `-i`, `--initial-backup` | start | Back up every existing file at start (otherwise a file is first backed up on its next save). |
| `--no-compress` | start | Store content uncompressed. |
| `--json-log` | start | Write the log as JSON lines. |
| `--track-processes` | start | Record which program changed each file. Needs root. |
| `-t PATH`, `--to PATH` | recover | Restore somewhere else; if PATH is a folder the file goes inside it. |
| `-f`, `--force` | recover | Allow overwriting an existing file. |
| `--now` | gc | Skip the 10-minute safety period (only while FileMon is stopped). |
| `-c FILE`, `--config FILE` | all | Use this config file. |
| `-h`, `--help` / `-V`, `--version` | | Help / version. |

## Restoring files

**"I deleted a file."**

```bash
filemon list ~/Documents/report.txt     # pick the newest line
filemon recover '<backup-name>'         # puts it back where it was
```

If the whole folder was deleted, it is recreated.

**"I saved over a file and want an older version."** FileMon won't overwrite the current
file unless you ask. Either keep both:

```bash
filemon recover '<backup-name>' --to ~/Desktop/
```

or replace the current file (its current content is itself already backed up, so this is safe):

```bash
filemon recover '<backup-name>' --force
```

**"A backup is damaged."** `recover` refuses and changes nothing:

```text
Error: this backup is damaged (checksum mismatch); nothing was changed.
Try an older version, and run 'filemon verify'.
```

### Backup names

```text
q3.txt~d72ce5636e9ae208~20261126T192730.762788Z
└─┬──┘ └──────┬───────┘ └──────────┬──────────┘
file name   id of the        when it was saved
            original path    (UTC, to the microsecond)
```

The path id keeps files with the same name in different folders apart. `list` shows
times in your local time zone.

## Ransomware and mass-change alerts

Ransomware and runaway scripts don't look like normal work. Many files get rewritten,
renamed or deleted within seconds, and rewritten files turn from ordinary content into
random-looking bytes, which is what encryption produces. FileMon watches for both:

| Trigger (defaults) | Setting |
|---|---|
| 500 files modified, renamed or deleted within 60 s | `alert_mass_changes`, `alert_window` |
| 10 files rewritten with encrypted-looking content within 60 s | `alert_encrypted_files` |

A file counts as "encrypted-looking" when its previous version had normal randomness
(below 6 bits per byte, typical of text and documents) and the new one is near-random
(above 7.2 bits per byte) and at least 1 KB. Requiring a *normal* previous version
avoids false alarms from photos, videos and zip files, which are always random-looking.

When an alert fires:

1. The log gets `SUSPICIOUS` lines for each file and an `ALERT` line:
   ```text
   [2026-11-27 00:57:32] SUSPICIOUS /home/you/Documents/d1.txt (content now looks encrypted (randomness 2.6 -> 7.9 bits/byte))
   [2026-11-27 00:57:32] ALERT      /home/you/Documents/d10.txt (10 files were rewritten with encrypted-looking content within 60 seconds)
   ```
2. **Old versions stop being cleaned up** for `alert_hold` hours (default 24), so your good
   copies are not pushed out by encrypted ones. Your `keep` limit is ignored meanwhile.
3. Your `alert_command` runs, if set, for example a desktop notification or an e-mail:
   ```ini
   alert_command = notify-send -u critical "FileMon alert" "$FILEMON_ALERT"
   ```
4. `filemon status` and `filemon stats` show the alert until you run `filemon clear-alert`.

> FileMon **detects and preserves**; it does not stop the attack. Disconnect the machine,
> find the culprit (`--track-processes` helps), then restore from the versions before the
> alert time. Ransomware running as *your* user can also delete FileMon's backups. For
> real protection, keep `backup_dir` on storage that user can't write to (see the
> system-wide setup below), plus an off-site backup.

## Configuration

Settings are read from, in increasing priority: built-in defaults → config file →
environment variables → command line. The config file is
`~/.config/filemon/config` (or `$FILEMON_CONFIG`, or `-c FILE`):

```ini
# ~/.config/filemon/config
watch = ~/Documents
watch = ~/code
exclude = .git
exclude = node_modules
exclude = *.swp
keep = 20
keep_days = 90
backup_dir = /mnt/backupdisk/filemon
alert_command = notify-send -u critical "FileMon" "$FILEMON_ALERT"
```

Every setting, with its default:

| Setting | Default | Meaning |
|---|---|---|
| `watch` | – | Folder to watch (repeatable). Used when `start` gets no folders. |
| `exclude` | – | Name pattern to ignore (repeatable). |
| `initial_backup` | `no` | Back up existing files at start. |
| `track_processes` | `no` | Record the program behind each change (root only). |
| `backup_dir` | `~/.local/state/filemon/backup` | Backup store. |
| `log_dir` | `~/.local/state/filemon/logs` | Log folder. |
| `keep` | `10` | Versions per file (`0` = unlimited). |
| `keep_days` | `0` | Max age of versions in days (`0` = forever). |
| `compress` | `yes` | gzip stored content. |
| `max_file_size` | `1G` | Larger files are skipped and logged (`0` = no limit). |
| `log_format` | `text` | `text` or `json`. |
| `log_max_size` | `10M` | Rotate the log at this size (`0` = never). |
| `log_keep` | `5` | Rotated logs kept. |
| `alerts` | `yes` | Enable the detector. |
| `alert_window` | `60` | Seconds. |
| `alert_mass_changes` | `500` | Changes per window that trigger an alert (`0` = off). |
| `alert_encrypted_files` | `10` | Encrypted-looking rewrites per window that trigger an alert (`0` = off). |
| `alert_hold` | `24` | Hours old versions are protected after an alert. |
| `alert_command` | – | Shell command run on an alert; gets `$FILEMON_ALERT` and `$FILEMON_ALERT_PATH`. |

A fully commented example is in [`contrib/config.example`](contrib/config.example).
`filemon config` prints what's in effect, and FileMon refuses to start on an unknown or
invalid setting, naming the file and line.

Environment variables: `FILEMON_CONFIG`, `FILEMON_BACKUP_DIR`, `FILEMON_LOG_DIR`.

## Running it permanently (systemd)

**For your user** (starts at login; folders from your config file):

```bash
mkdir -p ~/.config/systemd/user ~/.config/filemon
cp contrib/config.example ~/.config/filemon/config      # edit the "watch =" lines
cp contrib/filemon.service ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now filemon
systemctl --user status filemon
sudo loginctl enable-linger "$USER"      # optional: keep running when logged out
```

**System-wide as root** (protects shared folders, records which program made each change,
and keeps backups in `/var/lib/filemon` where normal users and ransomware running as
them **cannot delete them**):

```bash
sudo mkdir -p /etc/filemon
sudo cp contrib/config.example /etc/filemon/config        # use absolute paths in "watch ="
sudo cp contrib/filemon-system.service /etc/systemd/system/filemon.service
sudo systemctl daemon-reload
sudo systemctl enable --now filemon
# restoring then needs root:
sudo FILEMON_CONFIG=/etc/filemon/config FILEMON_BACKUP_DIR=/var/lib/filemon/backup filemon list
```

## The log

Text (default), one line per event:

```text
[2026-11-27 00:57:30] STARTED    /home/you/Documents (pid 65165, version 3.0.1, 2 folder(s) in total, keep 10 version(s))
[2026-11-27 00:57:30] CREATE     /home/you/Documents/todo.txt
[2026-11-27 00:57:30] MODIFY     /home/you/Documents/todo.txt
[2026-11-27 00:57:30] BACKUP     /home/you/Documents/todo.txt (saved as todo.txt~5d1c…~20261126T192730.981154Z)
[2026-11-27 00:58:02] MODIFY     /home/you/Documents/todo.txt (by vim (pid 4242, uid 1000))     ← with --track-processes
```

or JSON (`--json-log` / `log_format = json`), ready for jq, Loki, Elasticsearch, etc.:

```json
{"time":"2026-11-27T00:57:30+05:30","event":"BACKUP","path":"/home/you/Documents/todo.txt","backup":"todo.txt~5d1c…","pid":4242,"uid":1000,"process":"vim"}
```

| Event | Meaning |
|---|---|
| `STARTED` / `STOPPED` | FileMon started or stopped. |
| `CREATE` | A file or folder appeared (new folders are watched at once). |
| `MODIFY` | A file was written and closed. |
| `BACKUP` | A new version was stored (not logged when the content didn't change). |
| `DELETE` | A file or folder was removed (its backups stay). |
| `MOVED_FROM` / `MOVED_TO` | Rename or move. Files moved in are backed up; folders moved in are watched. |
| `SKIPPED` | A file larger than `max_file_size` was not backed up. |
| `SUSPICIOUS` | A file was rewritten with encrypted-looking content. |
| `ALERT` | An alert fired (see above). |
| `CLEANUP` | Hourly maintenance removed old versions / unused content. |
| `ERROR` | Something failed, e.g. disk full, or a folder can't be read. |
| `OVERFLOW` | The kernel dropped events because too many happened at once. |

The log rotates at 10 MB (`filemon.log.1` … `.5`). Follow it live with
`tail -f ~/.local/state/filemon/logs/filemon.log`.

## Where data is stored

| What | Default | Change with |
|---|---|---|
| Config | `~/.config/filemon/config` | `-c`, `FILEMON_CONFIG` |
| Backups | `~/.local/state/filemon/backup/` | `backup_dir`, `FILEMON_BACKUP_DIR` |
| Log | `~/.local/state/filemon/logs/filemon.log` | `log_dir`, `FILEMON_LOG_DIR` |
| PID / lock | `$XDG_RUNTIME_DIR/filemon.pid` | `XDG_RUNTIME_DIR` |

Folders are created private (`700`); stored content is read-only (`400`). Inside the
backup folder:

```text
backup/
  objects/d7/2ce563…e9.gz     content, named by SHA-256, gzip'd (zcat works on it)
  versions/<path-id>/<name>   one small text record per saved version
  tmp/                        work area
  ALERT                       present while an alert is active
```

The backup folder is plain files: you can copy it to another disk with `rsync -a`, and
inspect any version with `zcat`.

## Performance

Measured on a laptop (NVMe SSD, Linux 7.0, default settings):

| Test | Result |
|---|---|
| 2,000 small files written in a burst | all backed up within 15 ms of the last write |
| 250 MB text file | backed up in ~6 s (stored at a fraction of the size) |
| 200 MB random (incompressible) file | backed up in ~4.6 s |
| Memory while running | ~2.5 MB |
| CPU while idle | none (blocked in the kernel) |

Large files are copied in the main event loop, so while a big file is being backed up,
other events wait in the kernel queue (they are not lost unless the queue of 16,384
events overflows, which is logged as `OVERFLOW`).

## Limitations: please read

FileMon is a strong safety net for everyday mistakes and an early warning for attacks.
It is **not a complete backup strategy**.

- **Same machine.** If the disk dies or the machine is lost, the backups go with it. Put
  `backup_dir` on another disk, and still keep an off-site/cloud backup.
- **Same user = same permissions.** In per-user mode, anything running as you (including
  ransomware) can delete the backup folder. The [system-wide setup](#running-it-permanently-systemd)
  avoids this.
- **Only changes while it runs.** Edits made while FileMon is stopped aren't captured.
  Existing files are first backed up on their next save unless you use `--initial-backup`.
- **The alarm is a heuristic.** Ransomware that encrypts slowly (below the thresholds), or
  only part of each file, may not trigger it; big legitimate jobs (e.g. re-encrypting a
  folder yourself, a huge `git checkout`) may. Tune the thresholds for your use.
- **Very short-lived files** (created and deleted within milliseconds) may be missed.
- **Process tracking** needs root, and only covers files written on filesystems that
  support fanotify mount marks (all common local ones do). The program name is read from
  `/proc` when the event is handled; a very short-lived writer (e.g. `echo text > file`)
  may already have exited, and is then logged as `by pid 1234 (process already exited)`.
- **Big trees need a higher watch limit**: one inotify watch per folder.
- **Local filesystems only.** Changes made by other machines on NFS/SMB shares aren't seen.
- **Symlinks aren't followed**; **Linux only**; one running instance per user.

## Troubleshooting

| Problem | Fix |
|---|---|
| `inotify watch limit reached` | `echo fs.inotify.max_user_watches=524288 \| sudo tee /etc/sysctl.d/90-filemon.conf && sudo sysctl --system` |
| `FileMon is already running` | One instance per user. `filemon status` shows it; `filemon stop` stops it. |
| `the destination already exists` | `recover … --force` to overwrite, or `--to <folder>` to restore elsewhere. |
| `is not a valid backup name` | Copy the exact name from `filemon list`, inside single quotes. |
| `list` shows nothing | Use the same config/`FILEMON_BACKUP_DIR` as the running FileMon (`filemon status` shows its folder). |
| `--track-processes needs root` | Run it as root (see system-wide setup), or turn it off. |
| `unknown setting` at start | The config file has a typo; the message shows file and line. `filemon config` shows what's in effect. |
| An `ALERT` you didn't expect | Look at the `SUSPICIOUS`/`MODIFY` lines before it in the log. If it was you, `filemon clear-alert`, and raise the thresholds if needed. |
| `verify` reports problems | Disk or file-system damage. Restore affected files from another version; consider moving `backup_dir` to healthier storage. |

---

## For developers

### Layout

```text
src/
  main.c       command line, config merge, start/stop/status/…, daemon, PID lock
  config.c     config file parser, defaults, environment
  watcher.c    inotify, recursive watching, wd→path table, renames, event loop,
               fanotify integration, alerts, hourly maintenance
  backup.c     content-addressed store: SHA-256 + gzip in one pass, versions,
               dedup, retention, restore with verification, verify, gc, stats, alert flag
  detector.c   sliding-window detector for mass changes / encrypted-looking rewrites
  procwatch.c  fanotify: which process wrote a file (root only)
  logger.c     bounded queue + writer thread, text/JSON, size-based rotation
  sha256.c     SHA-256 (FIPS 180-4), dependency-free
  utils.c      paths, timestamps, mkdir -p, safe allocation
contrib/       example config, systemd user and system units
docs/          man page (filemon.1)
test_script.sh end-to-end tests (isolated sandbox; fanotify test runs with passwordless sudo)
.github/workflows/ci.yml   gcc + clang × normal/ASan/TSan, cppcheck, shellcheck, valgrind
```

[TECHNICAL_GUIDE.md](TECHNICAL_GUIDE.md) explains the Linux concepts and design decisions in
depth; [CHANGELOG.md](CHANGELOG.md) lists what changed in each version.

### Build targets

```bash
make                 # build (C11, -Wall -Wextra -Werror -pedantic)
make test            # end-to-end tests
make asan / tsan     # sanitizer builds (then: ./test_script.sh)
make static-analysis # cppcheck
make memcheck        # valgrind
make release         # optimised build
make install PREFIX=…  /  make uninstall
```

The test suite passes with gcc and clang, and under AddressSanitizer + UBSan and
ThreadSanitizer. cppcheck, shellcheck and valgrind are clean. CI runs all of it on every push.

## License

Educational software. Feel free to use, modify and share it.
