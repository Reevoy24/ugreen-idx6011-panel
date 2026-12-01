#ifndef CHANGELOG_H
#define CHANGELOG_H

#include <stddef.h>

/* CHANGELOG.md, built into the binary at compile time (see the Makefile), so
 * `ug-paneld --changelog` and GET /api/changelog work on every install without
 * a file on disk. */
const char *changelog_text(void);

/* The section for one version, from its "## vX.Y.Z" heading up to the next
 * heading. A pre-release ("1.7.9-beta1") maps to the section of the version it
 * leads to ("## v1.7.9"). Returns NULL if CHANGELOG.md has no such section. */
const char *changelog_section(const char *version, size_t *len);

#endif
