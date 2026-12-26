#ifndef FAND_CONFIG_H
#define FAND_CONFIG_H

/* Setting one key in ug-fand's config file, shared by ug-fand (web dashboard)
 * and ug-paneld (display + web dashboard). Header-only so neither build needs
 * an extra input and test/fand_config_check.c can drive it directly.
 *
 * Every other line is kept as it is, whatever the file's size or line length. */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* 1 when `line` sets `key`, with the spacing ug-fand's parser accepts:
 * "key=v", "key = v", leading blanks. A commented-out key never matches. */
static inline int fand_config_line_is(const char *line, const char *key) {
    size_t klen = strlen(key);
    line += strspn(line, " \t");
    if (strncmp(line, key, klen) != 0) return 0;
    line += klen;
    line += strspn(line, " \t");
    return *line == '=';
}

/* The content of `path` with key=value set (replaced in place, or appended when
 * missing). A missing file counts as empty; one that exists but cannot be read
 * is an error, so it is never replaced by a one-line file. malloc'd or NULL. */
static inline char *fand_config_render(const char *path, const char *key,
                                       const char *value, size_t *len) {
    FILE *f = fopen(path, "r");
    if (!f && errno != ENOENT) return NULL;
    char *out = NULL;
    FILE *m = open_memstream(&out, len);
    if (!m) { if (f) fclose(f); return NULL; }

    int found = 0, bad = 0, open_line = 0;
    if (f) {
        char *line = NULL;
        size_t cap = 0;
        ssize_t n;
        while ((n = getline(&line, &cap, f)) > 0) {
            if (fand_config_line_is(line, key)) {
                fprintf(m, "%s=%s\n", key, value);
                found = 1;
                open_line = 0;
            } else {
                fwrite(line, 1, (size_t)n, m);
                open_line = line[n - 1] != '\n';
            }
        }
        bad = ferror(f) || !feof(f);
        free(line);
        fclose(f);
    }
    if (!found) fprintf(m, "%s%s=%s\n", open_line ? "\n" : "", key, value);
    if (ferror(m)) bad = 1;
    if (fclose(m) != 0) bad = 1;
    if (bad) { free(out); return NULL; }
    return out;
}

/* Replace `path` atomically (temp file + rename), so the daemon's mtime
 * hot-reload never sees a torn file. Keeps the file's permissions: the config
 * may hold api_password. */
static inline int fand_config_replace(const char *path, const char *text, size_t len) {
    char tmp[512];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;
    FILE *w = fopen(tmp, "w");
    if (!w) return -1;
    struct stat st;
    if (stat(path, &st) == 0 && fchmod(fileno(w), st.st_mode & 07777) != 0) {
        /* FAT flash drive (Unraid): no permissions to keep */
    }
    int ok = fwrite(text, 1, len, w) == len;
    if (fclose(w) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* Set key=value in `path` and, when `persist` is set, write the same content
 * there too. Returns 0, -1 when `path` could not be updated, or 1 when only
 * the persistent copy failed. Callers serialize. */
static inline int fand_config_update(const char *path, const char *persist,
                                     const char *key, const char *value) {
    size_t len = 0;
    char *text = fand_config_render(path, key, value, &len);
    if (!text) return -1;
    int rc = fand_config_replace(path, text, len);
    if (rc == 0 && persist && *persist && fand_config_replace(persist, text, len) != 0)
        rc = 1;
    free(text);
    return rc;
}

/* 1 when the file changed since the last call. Whole-second timestamps are not
 * enough: two saves within a second would look like one. */
static inline int fand_config_changed(const struct stat *st, struct stat *seen)
{
    int changed = st->st_ino != seen->st_ino ||
                  st->st_mtim.tv_sec != seen->st_mtim.tv_sec ||
                  st->st_mtim.tv_nsec != seen->st_mtim.tv_nsec;
    *seen = *st;
    return changed;
}

#endif
