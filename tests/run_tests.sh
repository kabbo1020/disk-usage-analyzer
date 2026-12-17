#!/bin/sh
# Tests for disk-usage-analyzer.
# Builds a temporary fixture tree with known file sizes and checks the
# text report, the JSON report, and the error cases.
#
# Fixture tree (sizes in bytes):
#   root/
#     big.bin            5000
#     notes.txt          1500
#     sub/
#       medium.txt       2000
#       image.png        3000
#     space dir/
#       small.log         500
#   Total: 12000 bytes, 5 files, 3 directories (root included).
#   Extensions: .bin 5000, .txt 3500 (2 files), .png 3000, .log 500.
#   Largest file: big.bin. Largest subdirectory: sub (5000 bytes).

set -u

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
BIN="$PROJECT_DIR/disk-usage-analyzer"

if [ ! -x "$BIN" ]; then
    echo "Binary not found, building it first..."
    (cd "$PROJECT_DIR" && make >/dev/null) || {
        echo "FAIL: could not build $BIN"
        exit 1
    }
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT INT TERM

ROOT="$TMP/root"
mkdir -p "$ROOT/sub" "$ROOT/space dir"
dd if=/dev/zero of="$ROOT/big.bin" bs=1 count=5000 2>/dev/null
dd if=/dev/zero of="$ROOT/notes.txt" bs=1 count=1500 2>/dev/null
dd if=/dev/zero of="$ROOT/sub/medium.txt" bs=1 count=2000 2>/dev/null
dd if=/dev/zero of="$ROOT/sub/image.png" bs=1 count=3000 2>/dev/null
dd if=/dev/zero of="$ROOT/space dir/small.log" bs=1 count=500 2>/dev/null
# Make notes.txt clearly the oldest file.
touch -t 200001010000 "$ROOT/notes.txt"

PASS=0
FAIL=0

ok() {
    PASS=$((PASS + 1))
    echo "ok   - $1"
}

not_ok() {
    FAIL=$((FAIL + 1))
    echo "FAIL - $1"
}

# assert_contains <description> <haystack> <needle>
assert_contains() {
    case "$2" in
        *"$3"*) ok "$1" ;;
        *) not_ok "$1 (missing: $3)" ;;
    esac
}

# assert_not_contains <description> <haystack> <needle>
assert_not_contains() {
    case "$2" in
        *"$3"*) not_ok "$1 (unexpected: $3)" ;;
        *) ok "$1" ;;
    esac
}

# --- 1. Basic text report -------------------------------------------------
OUT=$("$BIN" "$ROOT")
STATUS=$?
if [ "$STATUS" -eq 0 ]; then ok "scan exits with status 0"; else not_ok "scan exits with status 0 (got $STATUS)"; fi
assert_contains "total size is 12000 bytes" "$OUT" "Total size: 11.72 KB (12000 bytes)"
assert_contains "file count is 5" "$OUT" "Files: 5"
assert_contains "directory count is 3 (root included)" "$OUT" "Directories: 3"
assert_contains "human-readable size shown for largest file" "$OUT" "4.88 KB"
assert_contains "largest file is big.bin" "$OUT" "big.bin"
assert_contains "path with spaces is scanned (space dir/small.log)" "$OUT" "space dir/small.log"
assert_contains "extension breakdown lists .txt total" "$OUT" ".txt"
assert_contains "largest subdirectory is sub" "$OUT" "$ROOT/sub (2 files)"

# --- 2. Oldest file --------------------------------------------------------
OLDEST_SECTION=$(printf '%s\n' "$OUT" | sed -n '/Oldest files/,$p')
FIRST_OLDEST=$(printf '%s\n' "$OLDEST_SECTION" | sed -n '2p')
assert_contains "oldest file is notes.txt (year 2000)" "$FIRST_OLDEST" "notes.txt"

# --- 3. JSON report ---------------------------------------------------------
JSON_OUT=$("$BIN" --json "$ROOT")
if printf '%s' "$JSON_OUT" | python3 -m json.tool >/dev/null 2>&1; then
    ok "JSON output is valid (python3 -m json.tool)"
else
    not_ok "JSON output is valid (python3 -m json.tool)"
fi

JSON_CHECK=$(printf '%s' "$JSON_OUT" | python3 -c '
import json, sys
data = json.load(sys.stdin)
ext = {e["extension"]: e for e in data["extensions"]}
checks = [
    data["total_size_bytes"] == 12000,
    data["file_count"] == 5,
    data["directory_count"] == 3,
    data["largest_files"][0]["path"].endswith("big.bin"),
    data["largest_files"][0]["size_bytes"] == 5000,
    data["largest_directories"][0]["size_bytes"] == 5000,
    ext[".txt"]["size_bytes"] == 3500 and ext[".txt"]["file_count"] == 2,
    ext[".bin"]["size_bytes"] == 5000,
    data["oldest_files"][0]["path"].endswith("notes.txt"),
]
print("all-json-fields-ok" if all(checks) else "json-fields-mismatch")
')
assert_contains "JSON fields match fixture (totals, top file/dir, extensions, oldest)" \
    "$JSON_CHECK" "all-json-fields-ok"

# --- 4. --top limits the lists ----------------------------------------------
TOP_OUT=$("$BIN" --top 1 "$ROOT")
LARGEST_SECTION=$(printf '%s\n' "$TOP_OUT" | sed -n '/Largest files/,/Largest subdirectories/p')
assert_contains "--top 1 shows the largest file" "$LARGEST_SECTION" "big.bin"
assert_not_contains "--top 1 hides the second-largest file" "$LARGEST_SECTION" "image.png"

# --- 5. --min-size filters the file lists -----------------------------------
MIN_OUT=$("$BIN" --min-size 4KB "$ROOT")
MIN_SECTION=$(printf '%s\n' "$MIN_OUT" | sed -n '/Largest files/,/Largest subdirectories/p')
assert_contains "--min-size 4KB keeps big.bin (5000 bytes)" "$MIN_SECTION" "big.bin"
assert_not_contains "--min-size 4KB hides image.png (3000 bytes)" "$MIN_SECTION" "image.png"

# --- 6. Symlinks are not followed by default --------------------------------
ln -s "$ROOT/big.bin" "$ROOT/link-to-big.bin"
LINK_OUT=$("$BIN" "$ROOT")
assert_contains "symlink counted but total unchanged (still 12000)" \
    "$LINK_OUT" "Total size: 11.72 KB (12000 bytes)"
assert_contains "symlink count is 1" "$LINK_OUT" "Symlinks (not followed): 1"
rm "$ROOT/link-to-big.bin"

# --- 7. Empty directory -------------------------------------------------------
mkdir -p "$TMP/empty"
EMPTY_OUT=$("$BIN" "$TMP/empty")
STATUS=$?
if [ "$STATUS" -eq 0 ]; then ok "empty directory exits with status 0"; else not_ok "empty directory exits with status 0 (got $STATUS)"; fi
assert_contains "empty directory reports 0 bytes" "$EMPTY_OUT" "Total size: 0 B (0 bytes)"
assert_contains "empty directory lists (none)" "$EMPTY_OUT" "(none)"

# --- 8. Missing path ------------------------------------------------------------
MISSING_OUT=$("$BIN" "$TMP/does-not-exist" 2>&1)
STATUS=$?
if [ "$STATUS" -ne 0 ]; then ok "missing path exits nonzero"; else not_ok "missing path exits nonzero (got 0)"; fi
assert_contains "missing path prints a clear error" "$MISSING_OUT" "Error: cannot access"

# --- 9. Help and bad options -----------------------------------------------------
HELP_OUT=$("$BIN" --help)
STATUS=$?
if [ "$STATUS" -eq 0 ]; then ok "--help exits with status 0"; else not_ok "--help exits with status 0 (got $STATUS)"; fi
assert_contains "--help documents --json" "$HELP_OUT" "--json"
assert_contains "--help documents --min-size" "$HELP_OUT" "--min-size"

"$BIN" --no-such-option "$ROOT" >/dev/null 2>&1
STATUS=$?
if [ "$STATUS" -ne 0 ]; then ok "unknown option exits nonzero"; else not_ok "unknown option exits nonzero (got 0)"; fi

# --- 10. Single file scan ---------------------------------------------------------
FILE_OUT=$("$BIN" "$ROOT/big.bin")
assert_contains "single file scan reports its size" "$FILE_OUT" "Total size: 4.88 KB (5000 bytes)"

echo
echo "Passed: $PASS, Failed: $FAIL"
[ "$FAIL" -eq 0 ]
