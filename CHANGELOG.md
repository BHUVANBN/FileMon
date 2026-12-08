# Changelog

## Unreleased

Fixes:

- **`filemon list <file>` failed when the file's folder was deleted too** (`Error: cannot
  resolve ...`), for example after `rm -rf` of a whole folder. Only the file's direct
  parent folder was looked up; now the deepest folder that still exists is used, so the
  versions of files in a deleted folder tree can be listed again.
- **`recover --to <folder>/`** failed when the folder did not exist yet. A destination
  ending in `/` is now always a folder: it is created and the file is restored inside it.
- **A rename could be mistaken for a move out of the watched tree** when the kernel
  delivered its two halves (`MOVED_FROM`, `MOVED_TO`) in separate reads, which inotify
  does not rule out. The editor temp file of such a save then kept a stray version.
  An unmatched `MOVED_FROM` now waits up to 10 ms for its other half.
- Test suite: the de-duplication check no longer races with the backup of the previous
  test's file.

## 3.0.1

Fixes:

- **Backups of dot-files were lost.** Versions of files whose names start with a dot
  (`.env`, `.bashrc`, `.gitignore`, ...) were saved, but hidden from `list`, `stats`,
  `verify` and retention, and the hourly clean-up deleted their content, so they could
  not be restored. They are now handled like any other file. Content already deleted
  cannot be brought back; dot-files are backed up again on their next save (or with
  `--initial-backup`).
- **File names containing a line break** were silently not backed up. They are now backed
  up and restored exactly; `list`, `stats`, `recover` and the log show the line break as
  `\n`, and the backup name shows it as `?`.
- **The text log** could be split over two lines by such a name; control characters in
  names are now escaped.
- **Editor-style saves** (write a temp file, then rename it over the original) left a
  version of the temp file in `list` forever. When a file that existed only for a few
  seconds is renamed onto another watched file with the same content, its versions are
  removed (the content is kept under the real name).
- `recover` of a version whose stored content is missing now says so, instead of
  reporting a checksum mismatch.

## 3.0.0

New features:

- **Content-addressed store**: content is named by SHA-256 and stored once, however many
  files or versions share it.
- **Compression**: stored content is gzip-compressed (`compress`, `--no-compress`).
- **Integrity**: every restore is checked against its checksum, and a damaged backup never
  replaces a file. New `filemon verify` command.
- **Ransomware / mass-change alerts**: detects bursts of changes and files rewritten with
  encrypted-looking (high-entropy) content. On an alert, old versions are protected from
  clean-up, `alert_command` runs, and `status`/`stats` show the alert until
  `filemon clear-alert`.
- **Process tracking** (`--track-processes`, root): the log shows which program changed
  each file, using fanotify.
- **Config file** (`~/.config/filemon/config`, `-c`, `FILEMON_CONFIG`) with strict
  validation; new `filemon config` command.
- **Multiple folders**: `filemon start ~/a ~/b`, or several `watch =` lines.
- **Log**: JSON format (`--json-log`) and size-based rotation (`log_max_size`, `log_keep`).
- **Retention by age** (`keep_days`), **size limit** (`max_file_size`), hourly maintenance,
  `filemon gc`, `filemon stats`.
- **Packaging**: man page, systemd user and system units, example config, `make install`
  installs all of them.
- **CI**: GitHub Actions with gcc/clang × normal/ASan/TSan, cppcheck, shellcheck, valgrind.

Changes:

- `list-backups` is now `list` (old name still works).
- Builds as C11 (needed for new glibc headers with clang). Requires zlib.
- The store format changed. Backups made by 2.x are not read by 3.0.

Fixes found while building 3.0:

- Retention could delete all but the newest version when a file had fewer versions than
  `keep` (unsigned underflow).
- A dangling pointer pattern in error logging (found by cppcheck).

## 2.0.0

Fixed the problems found in a review of 1.0:

- Events in sub-folders were reported with the wrong path and never backed up.
- Watching a folder containing FileMon's own `logs/` or `backup/` caused an endless loop.
- An over-long path could hang the event loop forever.
- `stop` took 10 s and then force-killed the process.
- `recover` restored to a wrong file name in the current folder.
- Backups were made on every `write()`, never cleaned up, and collided for same-named files.
- The log recorded FileMon's own PID/UID as if it were the user who changed the file.
- Renamed or moved-in folders weren't watched; symlink loops; queue overflows ignored.
- Daemon mode problems (closed stdio, current-directory dependence, `/tmp` PID file).
- Documented environment variables weren't implemented; data races; read errors ignored;
  path traversal in backup names.

## 1.0.0

Initial version: inotify watcher, backup on create/modify, manual recovery, daemon mode.
