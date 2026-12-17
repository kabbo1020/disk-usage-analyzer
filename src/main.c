/*
 * disk-usage-analyzer - scan a folder and report where disk space goes.
 *
 * Read-only by design: this program never creates, modifies, or deletes
 * anything inside the scanned tree. Symbolic links found inside the tree
 * are counted but not followed by default, which prevents infinite loops
 * from cyclic links.
 *
 * C17 + POSIX, no external libraries.
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PROGRAM_NAME "disk-usage-analyzer"
#define PROGRAM_VERSION "1.0.0"
#define DEFAULT_TOP 10
#define MAX_TOP 10000

/* ------------------------------------------------------------------ */
/* Data types                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    char *path;
    long long size;
    time_t modified;
} FileEntry;

typedef struct {
    char *path;
    long long size;       /* aggregate size of everything below it */
    long long file_count; /* aggregate file count below it */
} DirEntry;

typedef struct {
    char *extension; /* lower-case, with leading dot, or "(no extension)" */
    long long size;
    long long file_count;
} ExtEntry;

typedef struct {
    FileEntry *files;
    size_t file_len;
    size_t file_cap;

    DirEntry *dirs;
    size_t dir_len;
    size_t dir_cap;

    ExtEntry *exts;
    size_t ext_len;
    size_t ext_cap;

    long long total_size;
    long long file_count;
    long long directory_count; /* directories visited, including the root */
    long long symlink_count;
    long long error_count; /* entries that could not be read */
    bool follow_symlinks;
} Scan;

/* Aggregate returned by scanning one directory subtree. */
typedef struct {
    long long size;
    long long file_count;
} SubtreeTotals;

/* ------------------------------------------------------------------ */
/* Small utilities                                                     */
/* ------------------------------------------------------------------ */

static void *xmalloc(size_t n)
{
    void *p = malloc(n == 0 ? 1 : n);
    if (p == NULL) {
        fprintf(stderr, "Error: out of memory\n");
        exit(1);
    }
    return p;
}

static void *xrealloc(void *ptr, size_t n)
{
    void *p = realloc(ptr, n == 0 ? 1 : n);
    if (p == NULL) {
        fprintf(stderr, "Error: out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrdup(const char *s)
{
    char *copy = strdup(s);
    if (copy == NULL) {
        fprintf(stderr, "Error: out of memory\n");
        exit(1);
    }
    return copy;
}

/* Join "dir" and "name" with exactly one '/'. Caller frees the result. */
static char *join_path(const char *dir, const char *name)
{
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    bool need_slash = dir_len > 0 && dir[dir_len - 1] != '/';
    char *out = xmalloc(dir_len + (need_slash ? 1 : 0) + name_len + 1);
    memcpy(out, dir, dir_len);
    size_t pos = dir_len;
    if (need_slash) {
        out[pos++] = '/';
    }
    memcpy(out + pos, name, name_len + 1);
    return out;
}

/* Format bytes as B / KB / MB / GB / TB (1024-based) into buf. */
static void format_size(long long bytes, char *buf, size_t buf_size)
{
    static const char *units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double value = (double)bytes;
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0) {
        snprintf(buf, buf_size, "%lld B", bytes);
    } else {
        snprintf(buf, buf_size, "%.2f %s", value, units[unit]);
    }
}

/* Parse sizes such as "1024", "500KB", "1.5MB", "2G". Returns -1 on error. */
static long long parse_size(const char *text)
{
    if (text == NULL || *text == '\0') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    double value = strtod(text, &end);
    if (errno != 0 || end == text || value < 0.0) {
        return -1;
    }
    while (*end != '\0' && isspace((unsigned char)*end)) {
        end++;
    }
    double multiplier = 1.0;
    if (*end != '\0') {
        char suffix[4];
        size_t i = 0;
        while (end[i] != '\0' && i + 1 < sizeof(suffix)) {
            suffix[i] = (char)toupper((unsigned char)end[i]);
            i++;
        }
        suffix[i] = '\0';
        if (end[i] != '\0') {
            return -1; /* suffix too long */
        }
        if (strcmp(suffix, "B") == 0) {
            multiplier = 1.0;
        } else if (strcmp(suffix, "K") == 0 || strcmp(suffix, "KB") == 0) {
            multiplier = 1024.0;
        } else if (strcmp(suffix, "M") == 0 || strcmp(suffix, "MB") == 0) {
            multiplier = 1024.0 * 1024.0;
        } else if (strcmp(suffix, "G") == 0 || strcmp(suffix, "GB") == 0) {
            multiplier = 1024.0 * 1024.0 * 1024.0;
        } else if (strcmp(suffix, "T") == 0 || strcmp(suffix, "TB") == 0) {
            multiplier = 1024.0 * 1024.0 * 1024.0 * 1024.0;
        } else {
            return -1;
        }
    }
    return (long long)(value * multiplier);
}

/* Lower-case extension of a path (".txt"), or "(no extension)".
 * Caller frees the result. Hidden files like ".gitignore" count as
 * having no extension. */
static char *file_extension(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base != NULL ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    if (dot == NULL || dot == base || dot[1] == '\0') {
        return xstrdup("(no extension)");
    }
    char *ext = xmalloc(strlen(dot) + 1);
    size_t i;
    for (i = 0; dot[i] != '\0'; i++) {
        ext[i] = (char)tolower((unsigned char)dot[i]);
    }
    ext[i] = '\0';
    return ext;
}

/* ------------------------------------------------------------------ */
/* Collecting results                                                  */
/* ------------------------------------------------------------------ */

static void scan_add_file(Scan *scan, const char *path, long long size,
                          time_t modified)
{
    if (scan->file_len == scan->file_cap) {
        scan->file_cap = scan->file_cap == 0 ? 128 : scan->file_cap * 2;
        scan->files = xrealloc(scan->files,
                               scan->file_cap * sizeof(*scan->files));
    }
    scan->files[scan->file_len].path = xstrdup(path);
    scan->files[scan->file_len].size = size;
    scan->files[scan->file_len].modified = modified;
    scan->file_len++;

    char *ext = file_extension(path);
    size_t i;
    for (i = 0; i < scan->ext_len; i++) {
        if (strcmp(scan->exts[i].extension, ext) == 0) {
            break;
        }
    }
    if (i == scan->ext_len) {
        if (scan->ext_len == scan->ext_cap) {
            scan->ext_cap = scan->ext_cap == 0 ? 32 : scan->ext_cap * 2;
            scan->exts = xrealloc(scan->exts,
                                  scan->ext_cap * sizeof(*scan->exts));
        }
        scan->exts[i].extension = ext; /* take ownership */
        scan->exts[i].size = 0;
        scan->exts[i].file_count = 0;
        scan->ext_len++;
    } else {
        free(ext);
    }
    scan->exts[i].size += size;
    scan->exts[i].file_count++;
}

static void scan_add_dir(Scan *scan, const char *path, SubtreeTotals totals)
{
    if (scan->dir_len == scan->dir_cap) {
        scan->dir_cap = scan->dir_cap == 0 ? 64 : scan->dir_cap * 2;
        scan->dirs = xrealloc(scan->dirs, scan->dir_cap * sizeof(*scan->dirs));
    }
    scan->dirs[scan->dir_len].path = xstrdup(path);
    scan->dirs[scan->dir_len].size = totals.size;
    scan->dirs[scan->dir_len].file_count = totals.file_count;
    scan->dir_len++;
}

static void scan_free(Scan *scan)
{
    size_t i;
    for (i = 0; i < scan->file_len; i++) {
        free(scan->files[i].path);
    }
    free(scan->files);
    for (i = 0; i < scan->dir_len; i++) {
        free(scan->dirs[i].path);
    }
    free(scan->dirs);
    for (i = 0; i < scan->ext_len; i++) {
        free(scan->exts[i].extension);
    }
    free(scan->exts);
}

/* ------------------------------------------------------------------ */
/* Scanning                                                            */
/* ------------------------------------------------------------------ */

/*
 * Recursively scan one directory. Unreadable entries produce a warning on
 * stderr and are skipped; scanning always continues with the rest.
 * When is_root is false, the directory is recorded (with its aggregate
 * size) in the largest-subdirectories list.
 */
static SubtreeTotals scan_directory(Scan *scan, const char *path, bool is_root)
{
    SubtreeTotals totals = {0, 0};

    DIR *dir = opendir(path);
    if (dir == NULL) {
        fprintf(stderr, "Warning: cannot open directory '%s': %s\n",
                path, strerror(errno));
        scan->error_count++;
        return totals;
    }
    scan->directory_count++;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char *child = join_path(path, entry->d_name);
        struct stat st;
        if (lstat(child, &st) != 0) {
            fprintf(stderr, "Warning: cannot stat '%s': %s\n",
                    child, strerror(errno));
            scan->error_count++;
            free(child);
            continue;
        }

        if (S_ISLNK(st.st_mode) && !scan->follow_symlinks) {
            scan->symlink_count++;
            free(child);
            continue;
        }
        if (S_ISLNK(st.st_mode) && scan->follow_symlinks) {
            if (stat(child, &st) != 0) {
                fprintf(stderr, "Warning: cannot follow symlink '%s': %s\n",
                        child, strerror(errno));
                scan->error_count++;
                free(child);
                continue;
            }
        }

        if (S_ISDIR(st.st_mode)) {
            SubtreeTotals sub = scan_directory(scan, child, false);
            totals.size += sub.size;
            totals.file_count += sub.file_count;
        } else if (S_ISREG(st.st_mode)) {
            long long size = (long long)st.st_size;
            scan_add_file(scan, child, size, st.st_mtime);
            scan->total_size += size;
            scan->file_count++;
            totals.size += size;
            totals.file_count++;
        }
        /* Sockets, devices, FIFOs etc. contribute no regular file size
         * and are intentionally ignored. */
        free(child);
    }
    closedir(dir);

    if (!is_root) {
        scan_add_dir(scan, path, totals);
    }
    return totals;
}

/* ------------------------------------------------------------------ */
/* Sorting                                                             */
/* ------------------------------------------------------------------ */

static int cmp_file_size_desc(const void *a, const void *b)
{
    const FileEntry *fa = a;
    const FileEntry *fb = b;
    if (fa->size != fb->size) {
        return fa->size < fb->size ? 1 : -1;
    }
    return strcmp(fa->path, fb->path);
}

static int cmp_file_oldest(const void *a, const void *b)
{
    const FileEntry *fa = a;
    const FileEntry *fb = b;
    if (fa->modified != fb->modified) {
        return fa->modified > fb->modified ? 1 : -1;
    }
    return strcmp(fa->path, fb->path);
}

static int cmp_dir_size_desc(const void *a, const void *b)
{
    const DirEntry *da = a;
    const DirEntry *db = b;
    if (da->size != db->size) {
        return da->size < db->size ? 1 : -1;
    }
    return strcmp(da->path, db->path);
}

static int cmp_ext_size_desc(const void *a, const void *b)
{
    const ExtEntry *ea = a;
    const ExtEntry *eb = b;
    if (ea->size != eb->size) {
        return ea->size < eb->size ? 1 : -1;
    }
    return strcmp(ea->extension, eb->extension);
}

/* Sorted shallow copy of the file list (paths are shared, do not free
 * the individual entries). Caller frees the array only. */
static FileEntry *sorted_files(const Scan *scan,
                               int (*cmp)(const void *, const void *))
{
    if (scan->file_len == 0) {
        return NULL;
    }
    FileEntry *copy = xmalloc(scan->file_len * sizeof(*copy));
    memcpy(copy, scan->files, scan->file_len * sizeof(*copy));
    qsort(copy, scan->file_len, sizeof(*copy), cmp);
    return copy;
}

/* ------------------------------------------------------------------ */
/* Text report                                                         */
/* ------------------------------------------------------------------ */

static void print_text_report(const Scan *scan, const char *root_path,
                              long top, long long min_size)
{
    char size_buf[64];
    format_size(scan->total_size, size_buf, sizeof(size_buf));

    printf("Disk Usage Report\n");
    printf("=================\n");
    printf("Path: %s\n", root_path);
    printf("Total size: %s (%lld bytes)\n", size_buf, scan->total_size);
    printf("Files: %lld\n", scan->file_count);
    printf("Directories: %lld\n", scan->directory_count);
    printf("Symlinks (not followed): %lld\n", scan->symlink_count);
    printf("Unreadable entries: %lld\n", scan->error_count);

    /* Largest files */
    printf("\nLargest files (top %ld):\n", top);
    FileEntry *by_size = sorted_files(scan, cmp_file_size_desc);
    long shown = 0;
    size_t i;
    for (i = 0; by_size != NULL && i < scan->file_len && shown < top; i++) {
        if (by_size[i].size < min_size) {
            continue;
        }
        format_size(by_size[i].size, size_buf, sizeof(size_buf));
        printf("  %ld. %10s  %s\n", shown + 1, size_buf, by_size[i].path);
        shown++;
    }
    if (shown == 0) {
        printf("  (none)\n");
    }
    free(by_size);

    /* Largest subdirectories */
    printf("\nLargest subdirectories (top %ld):\n", top);
    if (scan->dir_len == 0) {
        printf("  (none)\n");
    } else {
        DirEntry *dirs = xmalloc(scan->dir_len * sizeof(*dirs));
        memcpy(dirs, scan->dirs, scan->dir_len * sizeof(*dirs));
        qsort(dirs, scan->dir_len, sizeof(*dirs), cmp_dir_size_desc);
        long limit = top < (long)scan->dir_len ? top : (long)scan->dir_len;
        long j;
        for (j = 0; j < limit; j++) {
            format_size(dirs[j].size, size_buf, sizeof(size_buf));
            printf("  %ld. %10s  %s (%lld %s)\n", j + 1, size_buf,
                   dirs[j].path, dirs[j].file_count,
                   dirs[j].file_count == 1 ? "file" : "files");
        }
        free(dirs);
    }

    /* Size by extension */
    printf("\nSize by extension:\n");
    if (scan->ext_len == 0) {
        printf("  (none)\n");
    } else {
        ExtEntry *exts = xmalloc(scan->ext_len * sizeof(*exts));
        memcpy(exts, scan->exts, scan->ext_len * sizeof(*exts));
        qsort(exts, scan->ext_len, sizeof(*exts), cmp_ext_size_desc);
        for (i = 0; i < scan->ext_len; i++) {
            format_size(exts[i].size, size_buf, sizeof(size_buf));
            printf("  %-16s %10s  (%lld %s)\n", exts[i].extension, size_buf,
                   exts[i].file_count,
                   exts[i].file_count == 1 ? "file" : "files");
        }
        free(exts);
    }

    /* Oldest files */
    printf("\nOldest files (top %ld):\n", top);
    FileEntry *by_age = sorted_files(scan, cmp_file_oldest);
    shown = 0;
    for (i = 0; by_age != NULL && i < scan->file_len && shown < top; i++) {
        if (by_age[i].size < min_size) {
            continue;
        }
        char date_buf[32] = "unknown date";
        struct tm tm_value;
        if (localtime_r(&by_age[i].modified, &tm_value) != NULL) {
            strftime(date_buf, sizeof(date_buf), "%Y-%m-%d %H:%M", &tm_value);
        }
        format_size(by_age[i].size, size_buf, sizeof(size_buf));
        printf("  %ld. %s  %10s  %s\n", shown + 1, date_buf, size_buf,
               by_age[i].path);
        shown++;
    }
    if (shown == 0) {
        printf("  (none)\n");
    }
    free(by_age);
}

/* ------------------------------------------------------------------ */
/* JSON report                                                         */
/* ------------------------------------------------------------------ */

static void print_json_string(const char *s)
{
    putchar('"');
    const unsigned char *p = (const unsigned char *)s;
    for (; *p != '\0'; p++) {
        switch (*p) {
        case '"': fputs("\\\"", stdout); break;
        case '\\': fputs("\\\\", stdout); break;
        case '\n': fputs("\\n", stdout); break;
        case '\r': fputs("\\r", stdout); break;
        case '\t': fputs("\\t", stdout); break;
        case '\b': fputs("\\b", stdout); break;
        case '\f': fputs("\\f", stdout); break;
        default:
            if (*p < 0x20) {
                printf("\\u%04x", *p);
            } else {
                putchar(*p);
            }
            break;
        }
    }
    putchar('"');
}

static void print_json_files(const FileEntry *files, size_t count,
                             long top, long long min_size)
{
    char size_buf[64];
    long shown = 0;
    size_t i;
    printf("[");
    for (i = 0; files != NULL && i < count && shown < top; i++) {
        if (files[i].size < min_size) {
            continue;
        }
        format_size(files[i].size, size_buf, sizeof(size_buf));
        printf("%s\n    {\"path\": ", shown == 0 ? "" : ",");
        print_json_string(files[i].path);
        printf(", \"size_bytes\": %lld, \"size_human\": ", files[i].size);
        print_json_string(size_buf);
        printf(", \"modified_unix\": %lld}", (long long)files[i].modified);
        shown++;
    }
    printf("%s]", shown == 0 ? "" : "\n  ");
}

static void print_json_report(const Scan *scan, const char *root_path,
                              long top, long long min_size)
{
    char size_buf[64];
    format_size(scan->total_size, size_buf, sizeof(size_buf));

    printf("{\n");
    printf("  \"path\": ");
    print_json_string(root_path);
    printf(",\n");
    printf("  \"total_size_bytes\": %lld,\n", scan->total_size);
    printf("  \"total_size_human\": ");
    print_json_string(size_buf);
    printf(",\n");
    printf("  \"file_count\": %lld,\n", scan->file_count);
    printf("  \"directory_count\": %lld,\n", scan->directory_count);
    printf("  \"symlink_count\": %lld,\n", scan->symlink_count);
    printf("  \"error_count\": %lld,\n", scan->error_count);

    FileEntry *by_size = sorted_files(scan, cmp_file_size_desc);
    printf("  \"largest_files\": ");
    print_json_files(by_size, scan->file_len, top, min_size);
    printf(",\n");
    free(by_size);

    printf("  \"largest_directories\": [");
    if (scan->dir_len > 0) {
        DirEntry *dirs = xmalloc(scan->dir_len * sizeof(*dirs));
        memcpy(dirs, scan->dirs, scan->dir_len * sizeof(*dirs));
        qsort(dirs, scan->dir_len, sizeof(*dirs), cmp_dir_size_desc);
        long limit = top < (long)scan->dir_len ? top : (long)scan->dir_len;
        long j;
        for (j = 0; j < limit; j++) {
            format_size(dirs[j].size, size_buf, sizeof(size_buf));
            printf("%s\n    {\"path\": ", j == 0 ? "" : ",");
            print_json_string(dirs[j].path);
            printf(", \"size_bytes\": %lld, \"size_human\": ", dirs[j].size);
            print_json_string(size_buf);
            printf(", \"file_count\": %lld}", dirs[j].file_count);
        }
        printf("\n  ");
        free(dirs);
    }
    printf("],\n");

    printf("  \"extensions\": [");
    if (scan->ext_len > 0) {
        ExtEntry *exts = xmalloc(scan->ext_len * sizeof(*exts));
        memcpy(exts, scan->exts, scan->ext_len * sizeof(*exts));
        qsort(exts, scan->ext_len, sizeof(*exts), cmp_ext_size_desc);
        size_t i;
        for (i = 0; i < scan->ext_len; i++) {
            format_size(exts[i].size, size_buf, sizeof(size_buf));
            printf("%s\n    {\"extension\": ", i == 0 ? "" : ",");
            print_json_string(exts[i].extension);
            printf(", \"size_bytes\": %lld, \"size_human\": ", exts[i].size);
            print_json_string(size_buf);
            printf(", \"file_count\": %lld}", exts[i].file_count);
        }
        printf("\n  ");
        free(exts);
    }
    printf("],\n");

    FileEntry *by_age = sorted_files(scan, cmp_file_oldest);
    printf("  \"oldest_files\": ");
    print_json_files(by_age, scan->file_len, top, min_size);
    printf("\n");
    free(by_age);

    printf("}\n");
}

/* ------------------------------------------------------------------ */
/* Command line                                                        */
/* ------------------------------------------------------------------ */

static void print_help(FILE *out)
{
    fprintf(out,
        "Usage: %s [OPTIONS] [PATH]\n"
        "\n"
        "Scan a folder recursively and report where disk space goes:\n"
        "total size, largest files, largest subdirectories, size by\n"
        "file extension, and oldest files. The scan is read-only and\n"
        "never modifies or deletes anything.\n"
        "\n"
        "Arguments:\n"
        "  PATH               Folder (or single file) to scan.\n"
        "                     Default: current directory (.)\n"
        "\n"
        "Options:\n"
        "  --top N            Show the top N entries in each list\n"
        "                     (default: %d)\n"
        "  --min-size SIZE    Only list files at least SIZE large in the\n"
        "                     largest/oldest lists, e.g. 1024, 500KB,\n"
        "                     1.5MB, 2GB (default: 0)\n"
        "  --json             Print machine-readable JSON instead of text\n"
        "  --follow-symlinks  Follow symbolic links inside the tree\n"
        "                     (default: count them, do not follow;\n"
        "                     beware of cyclic links)\n"
        "  -h, --help         Show this help and exit\n"
        "      --version      Show version and exit\n"
        "\n"
        "Examples:\n"
        "  %s ~/Downloads\n"
        "  %s --top 20 --min-size 10MB /var/log\n"
        "  %s --json . > report.json\n",
        PROGRAM_NAME, DEFAULT_TOP, PROGRAM_NAME, PROGRAM_NAME, PROGRAM_NAME);
}

int main(int argc, char **argv)
{
    const char *root_path = ".";
    bool have_path = false;
    long top = DEFAULT_TOP;
    long long min_size = 0;
    bool json = false;
    bool follow_symlinks = false;
    bool options_done = false;

    int i;
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!options_done && strcmp(arg, "--") == 0) {
            options_done = true;
        } else if (!options_done && (strcmp(arg, "-h") == 0 ||
                                     strcmp(arg, "--help") == 0)) {
            print_help(stdout);
            return 0;
        } else if (!options_done && strcmp(arg, "--version") == 0) {
            printf("%s %s\n", PROGRAM_NAME, PROGRAM_VERSION);
            return 0;
        } else if (!options_done && strcmp(arg, "--json") == 0) {
            json = true;
        } else if (!options_done && strcmp(arg, "--follow-symlinks") == 0) {
            follow_symlinks = true;
        } else if (!options_done && strcmp(arg, "--top") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: --top needs a number, e.g. --top 20\n");
                return 2;
            }
            char *end = NULL;
            errno = 0;
            long value = strtol(argv[++i], &end, 10);
            if (errno != 0 || end == argv[i] || *end != '\0' ||
                value < 1 || value > MAX_TOP) {
                fprintf(stderr,
                        "Error: --top must be a whole number between 1 and %d\n",
                        MAX_TOP);
                return 2;
            }
            top = value;
        } else if (!options_done && strcmp(arg, "--min-size") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr,
                        "Error: --min-size needs a size, e.g. --min-size 10MB\n");
                return 2;
            }
            min_size = parse_size(argv[++i]);
            if (min_size < 0) {
                fprintf(stderr,
                        "Error: invalid --min-size value '%s' "
                        "(try 1024, 500KB, 1.5MB, 2GB)\n",
                        argv[i]);
                return 2;
            }
        } else if (!options_done && arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "Error: unknown option '%s'\n", arg);
            fprintf(stderr, "Run '%s --help' for usage.\n", PROGRAM_NAME);
            return 2;
        } else {
            if (have_path) {
                fprintf(stderr,
                        "Error: only one PATH can be scanned at a time\n");
                return 2;
            }
            root_path = arg;
            have_path = true;
        }
    }

    /* The explicitly named root may itself be a symlink; follow that one.
     * Links discovered inside the tree are not followed by default. */
    struct stat root_st;
    if (stat(root_path, &root_st) != 0) {
        fprintf(stderr, "Error: cannot access '%s': %s\n",
                root_path, strerror(errno));
        return 1;
    }

    Scan scan;
    memset(&scan, 0, sizeof(scan));
    scan.follow_symlinks = follow_symlinks;

    if (S_ISDIR(root_st.st_mode)) {
        scan_directory(&scan, root_path, true);
    } else if (S_ISREG(root_st.st_mode)) {
        long long size = (long long)root_st.st_size;
        scan_add_file(&scan, root_path, size, root_st.st_mtime);
        scan.total_size = size;
        scan.file_count = 1;
    } else {
        fprintf(stderr, "Error: '%s' is not a regular file or directory\n",
                root_path);
        scan_free(&scan);
        return 1;
    }

    if (json) {
        print_json_report(&scan, root_path, top, min_size);
    } else {
        print_text_report(&scan, root_path, top, min_size);
    }

    scan_free(&scan);
    return 0;
}
