# Changelog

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
