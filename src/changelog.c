#include "changelog.h"

#include <stdio.h>
#include <string.h>

/* build/changelog.inc is CHANGELOG.md turned into C string literals by the
 * Makefile, one per line. */
static const char changelog_md[] =
#include "../build/changelog.inc"
    ;

const char *changelog_text(void) { return changelog_md; }

const char *changelog_section(const char *version, size_t *len)
{
    char base[32], head[40];
    size_t n = strcspn(version, "-");
    if (n == 0 || n >= sizeof(base)) return NULL;
    memcpy(base, version, n);
    base[n] = '\0';
    int hl = snprintf(head, sizeof(head), "## v%s", base);

    /* the heading must start a line and end the version number: "## v1.7.8"
     * must not match "## v1.7.80" */
    const char *p = changelog_md;
    while ((p = strstr(p, head)) != NULL) {
        char after = p[hl];
        if ((p == changelog_md || p[-1] == '\n') &&
            (after == ' ' || after == '\n' || after == '\0'))
            break;
        p += hl;
    }
    if (!p) return NULL;

    const char *end = strstr(p + hl, "\n## ");
    *len = end ? (size_t)(end - p) + 1 : strlen(p);
    return p;
}
