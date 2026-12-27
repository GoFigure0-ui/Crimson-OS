/* decodetest.c — tries aidecode.c with a pretend model that says what it's
   told, one letter at a time. Run it with tests/ai/run.sh check. */
#include <stdio.h>
#include <string.h>
#include "../../aitools.h"
#define EOS 300
static const char *says; static int at, stop_at; static float f;
const char *llm_token(const struct llm *m, int t, int *l) { static char c[256][2]; (void)m; if (t < 1 || t > 255) { *l = 0; return ""; } c[t][0] = (char)t; *l = 1; return c[t]; }
static int next(void) { return at < (int)strlen(says) && says[at] ? (unsigned char)says[at] : EOS; }
int llm_argmax(const struct llm *m, const float *l) { (void)m; (void)l; return next(); }
int llm_argmax_if(const struct llm *m, const float *l, bool (*ok)(int, void *), void *c) { (void)m; (void)l; int t = next(); return ok(t, c) ? t : '#'; }
static const float *step(int t, void *c) { (void)t; (void)c; return ++at == stop_at ? NULL : &f; }
int main(void) {
    char big[400] = "write_script tidy echo ", cut[400];
    while (strlen(big) < AI_TOOL_TOKENS - 15) strcat(big, "-");
    strcat(big, "\\ndelete /docs/plan-old.txt");
    char fits[400] = "say "; while (strlen(fits) < AI_TOOL_TOKENS - 1) strcat(fits, "a");
    snprintf(cut, sizeof cut, "%sa", fits);
    const struct { const char *says; int max, stop; enum ai_decoded want; const char *line; } t[] = {
        { "delete /docs/plan.txt", 512, 0, AI_DECODED, "delete /docs/plan.txt" },
        { "say hi  ", 512, 0, AI_DECODED, "say hi" },
        { "list_folder", 512, 0, AI_DECODED, "list_folder" },
        { "say hi\ndelete x", 512, 0, AI_DECODED, "say hi" },
        { "delete pl\xE4n.txt", 512, 0, AI_DECODED, "delete pl?n.txt" },
        { "say hello", 512, 3, AI_STOPPED, 0 },
        { fits, 512, 0, AI_DECODED, fits },
        { cut, 512, 0, AI_TOO_LONG, 0 },
        { big, 512, 0, AI_TOO_LONG, 0 },
        { "delete /docs/plan-old.txt", 18, 0, AI_TOO_LONG, 0 },
        { "delete /docs/plan", 18, 0, AI_DECODED, "delete /docs/plan" },
        { "format yes", 512, 0, AI_TOO_LONG, 0 },          /* never starts: only tools are allowed ('#' here) */
    };
    int bad = 0, n = (int)(sizeof t / sizeof t[0]);
    for (int i = 0; i < n; i++) {
        struct llm_header h = { .eos = EOS }; struct llm m = { .h = &h }; char line[512];
        says = t[i].says; at = 0; stop_at = t[i].stop;
        enum ai_decoded d = ai_tool_decode(&m, &f, step, 0, line, t[i].max);
        if (i == n - 1) { if (d == AI_DECODED && !strncmp(line, t[i].says, strlen(t[i].says))) { bad++; printf("WRONG  allowed: %s\n", line); } continue; }
        if (d != t[i].want || (t[i].line && strcmp(line, t[i].line))) { bad++; printf("WRONG  \"%s\": %d, \"%s\"\n", t[i].says, d, line); }
    }
    printf("answers: %d checks, %d wrong\n", n, bad);
    return bad != 0;
}
