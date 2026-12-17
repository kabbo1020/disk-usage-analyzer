# disk-usage-analyzer

A fast **disk usage analyzer** written in C: a small **C CLI** tool that scans any folder recursively, shows the total **folder size**, lists the **largest files** and largest subdirectories, breaks usage down by file extension, and finds the oldest files — everything you need for **storage cleanup** when a disk is getting full. It is completely read-only: it never modifies or deletes anything, so it is safe to run anywhere.

## Features

- **Total folder size** with file and directory counts, in human-readable units (B / KB / MB / GB / TB) plus exact bytes
- **Largest files** (top N) so you immediately see what is eating your disk
- **Largest subdirectories** with aggregate sizes (including everything nested inside them)
- **Size by file extension** — see whether videos, photos, logs, or backups dominate
- **Oldest files** — forgotten files that are often safe cleanup candidates
- **JSON output** (`--json`) for scripts, dashboards, and other tools
- **Minimum-size filter** (`--min-size 10MB`) to focus on files that matter
- **Safe by default**: read-only scan, symbolic links inside the tree are counted but not followed (no infinite loops from cyclic links), unreadable folders produce a warning and the scan continues
- Handles paths with spaces, empty folders, and single files; a missing path gives a clear error and a nonzero exit code
- Single C17 source file, POSIX only, **no external libraries** — builds anywhere with `gcc` or `clang`

## Build / Setup

Requirements: a C compiler (`gcc` or `clang`) and `make`. Nothing else.

```sh
git clone https://github.com/kabbo1020/disk-usage-analyzer.git
cd disk-usage-analyzer
make
```

This produces the `./disk-usage-analyzer` binary. To run the test suite:

```sh
make test
```

## Usage

Scan a folder (defaults to the current directory if no path is given):

```sh
./disk-usage-analyzer ~/Downloads
```

Show the 20 largest entries and only list files of at least 10 MB:

```sh
./disk-usage-analyzer --top 20 --min-size 10MB /var/log
```

Get machine-readable JSON for a script:

```sh
./disk-usage-analyzer --json . > report.json
```

Sample output:

```text
$ ./disk-usage-analyzer --top 3 /tmp/disk-demo
Disk Usage Report
=================
Path: /tmp/disk-demo
Total size: 2.75 MB (2887680 bytes)
Files: 4
Directories: 3
Symlinks (not followed): 0
Unreadable entries: 0

Largest files (top 3):
  1.    2.00 MB  /tmp/disk-demo/videos/holiday.mp4
  2.  512.00 KB  /tmp/disk-demo/photos/beach.jpg
  3.  256.00 KB  /tmp/disk-demo/photos/family.jpg

Largest subdirectories (top 3):
  1.    2.00 MB  /tmp/disk-demo/videos (1 file)
  2.  768.00 KB  /tmp/disk-demo/photos (2 files)

Size by extension:
  .mp4                2.00 MB  (1 file)
  .jpg              768.00 KB  (2 files)
  .txt                4.00 KB  (1 file)

Oldest files (top 3):
  1. 2023-01-15 09:30     4.00 KB  /tmp/disk-demo/notes.txt
  2. 2026-12-17 05:26   512.00 KB  /tmp/disk-demo/photos/beach.jpg
  3. 2026-12-17 05:26   256.00 KB  /tmp/disk-demo/photos/family.jpg
```

Notes:

- `Directories` counts every directory visited, including the scanned root folder itself.
- Sizes are apparent file sizes (the sum of file lengths), 1024-based units.
- `--min-size` filters the largest-files and oldest-files lists; totals always cover the whole tree.
- The explicitly named path may itself be a symlink to a folder; links found *inside* the tree are not followed unless you pass `--follow-symlinks`.

See [examples/usage.txt](examples/usage.txt) for more copy-paste examples.

## Options

| Option | Description |
| --- | --- |
| `PATH` | Folder (or single file) to scan. Default: current directory (`.`) |
| `--top N` | Show the top N entries in each list (default: `10`) |
| `--min-size SIZE` | Only list files at least `SIZE` large in the largest/oldest lists, e.g. `1024`, `500KB`, `1.5MB`, `2GB` (default: `0`) |
| `--json` | Print machine-readable JSON instead of the text report |
| `--follow-symlinks` | Follow symbolic links inside the tree (default: count them, do not follow; beware of cyclic links) |
| `-h`, `--help` | Show help and exit |
| `--version` | Show version and exit |

Exit codes: `0` on success, `1` if the path cannot be accessed, `2` for invalid command-line options.

## Who is it for?

Anyone whose disk is filling up: find the huge video hiding in a subfolder, check whether old logs or backups dominate a server directory, audit a Downloads folder before cleanup, or feed `--json` output into a monitoring script — without installing heavy tools or risking accidental deletions.

## Keywords

disk usage analyzer, folder size calculator, largest files finder, find big files, storage cleanup, free up disk space, directory size, disk space report, du alternative, C command line tool, cli, linux, macos, json output, file extension breakdown, oldest files

## License

MIT — see [LICENSE](LICENSE).
