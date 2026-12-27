/* truepath.h — where a path really leads, worked out on its own (a plain stack
   of names, as myfs.c follows them), so that the pretend disk doesn't agree
   with security_absolute() when that is wrong. */
#ifndef TRUEPATH_H
#define TRUEPATH_H
#include <stdio.h>
#include <string.h>
static bool true_path(const char *cwd, const char *path, char *out, size_t max) {
    char all[1024]; const char *part[256]; size_t len[256]; int n = 0;
    if (snprintf(all, sizeof all, "%s/%s", *path == '/' ? "" : cwd, path) >= (int)sizeof all) return false;
    for (const char *p = all; *p; ) {
        size_t l = strcspn(p, "/");
        if (l == 2 && !strncmp(p, "..", 2)) { if (n) n--; }
        else if (l && !(l == 1 && *p == '.')) { part[n] = p; len[n++] = l; }
        p += l; if (*p) p++;
    }
    size_t o = 0;
    for (int i = 0; i < n; i++) { if (o + len[i] + 2 > max) return false; out[o++] = '/'; memcpy(out + o, part[i], len[i]); o += len[i]; }
    if (!n) out[o++] = '/';
    out[o] = 0;
    return true;
}
#endif
