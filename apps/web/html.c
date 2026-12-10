/* html.c — reading a web page (Edition 8 V5): HTML in, text with links out.

   Tags are dropped (the block ones start new lines or paragraphs), scripts,
   styles and hidden parts skipped, &entities; decoded, spaces squeezed.
   Characters come in as UTF-8 (or, if that's not what they are, Windows'
   Western European, which older pages use) and go out in code page 437,
   the PC's own characters that Crimson OS's font draws: "ñ", "é", "ü",
   "£" and the rest of Western Europe's letters show as themselves; others
   lose their accent ("ã" becomes "a"), and anything else becomes "?".

   Parts that are plainly adverts (class or id "ad", "ad-...", "advert...",
   "sponsor...") are left out and counted. */
#include <string.h>
#include <stdlib.h>
#include "web.h"

/* ---------- Characters ---------- */
/* Code page 437's characters 0x80-0xFF, as Unicode. */
static const unsigned short cp437_high[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0 };
/* ... and the pictures in 0x02-0x1F (0x01 and 0x0A are kept for lines). */
static const unsigned short cp437_low[32] = {
    0,0,0x263B,0x2665,0x2666,0x2663,0x2660,0x2022,0x25D8,0x25CB,0,0x2642,0x2640,0x266A,0x266B,0x263C,
    0x25BA,0x25C4,0x2195,0x203C,0x00B6,0x00A7,0x25AC,0x21A8,0x2191,0x2193,0x2192,0x2190,0x221F,0x2194,0x25B2,0x25BC };

unsigned char web_cp437(unsigned cp) {
    if (cp >= 0x20 && cp < 0x7F) return (unsigned char)cp;
    if (cp < 0x80 || cp == 0xA0) return 0;
    for (int i = 0; i < 128; i++) if (cp437_high[i] == cp) return (unsigned char)(0x80 + i);
    for (int i = 2; i < 32; i++) if (cp437_low[i] == cp) return (unsigned char)i;
    return 0;
}

/* Letters without a place in code page 437, without their accents. */
static const char latin1_base[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   /* U+00C0-00FF */
static const char latin_a_base[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlL"
                                   "lLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";   /* U+0100-017F */
/* Windows' Western European characters 0x80-0x9F, as Unicode. */
static const unsigned short win1252[32] = {
    0x20AC,0,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0160,0x2039,0x0152,0,0x017D,0,
    0,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x02DC,0x2122,0x0161,0x203A,0x0153,0,0x017E,0x0178 };

/* How a character is written in code page 437: "" = not at all. */
static const char *spell(unsigned cp, char *one) {
    unsigned char b = web_cp437(cp);
    one[1] = 0;
    if (cp == 0xA0) { one[0] = (char)0xFF; return one; }       /* (Ed8 V8) &nbsp;: a blank that doesn't break */
    if (b) { one[0] = (char)b; return one; }
    if ((cp >= 0x300 && cp < 0x370) || (cp >= 0x200B && cp <= 0x200F) || cp == 0x00AD || cp == 0x2060 ||
        cp == 0xFEFF || (cp >= 0xFE00 && cp <= 0xFE0F) || cp >= 0x1F000 || (cp >= 0x80 && cp < 0xA0)) return "";
    if (cp >= 0xC0 && cp <= 0xFF) { one[0] = latin1_base[cp - 0xC0]; return one; }
    if (cp >= 0x100 && cp <= 0x17F) {
        if (cp == 0x152) return "OE";
        if (cp == 0x153) return "oe";
        one[0] = latin_a_base[cp - 0x100]; return one;
    }
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: case 0x00B4: case 0x02BC: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: case 0x00A8: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212: case 0x00AF: return "-";
    case 0x2026: return "...";
    case 0x00A9: return "(c)";
    case 0x00AE: return "(R)";
    case 0x2122: return "TM";
    case 0x20AC: return "EUR";
    case 0x2039: return "<";
    case 0x203A: return ">";
    case 0x02C6: return "^";
    case 0x02DC: return "~";
    case 0x00A6: return "|";
    case 0x00B8: return ",";
    case 0x00B9: return "1";
    case 0x00B3: return "3";
    case 0x00BE: return "3/4";
    case 0x00A4: return "o";
    case 0x2030: return "%o";
    case 0x2020: case 0x2021: return "+";
    case 0x2044: case 0x2215: return "/";
    case 0x25CF: case 0x25E6: case 0x2043: case 0x2219: one[0] = 0x07; return one;
    case 0x2715: case 0x2716: case 0x2717: case 0x2718: return "x";
    case 0x2713: case 0x2714: return "v";
    }
    if (cp >= 0x2000 && cp <= 0x200A) return " ";
    if (cp >= 0x2600 && cp <= 0x27BF) return "";                  /* symbols and dingbats, mostly emoji */
    return "?";
}

/* The next character of the page, as Unicode: UTF-8 if it is UTF-8,
   otherwise one byte of Windows' Western European. */
static unsigned next_char(const unsigned char **ps, const unsigned char *end) {
    const unsigned char *s = *ps;
    unsigned c = *s;
    if (c < 0x80) { *ps = s + 1; return c; }
    int n = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (n && s + n <= end) {
        unsigned cp = c & (0x7F >> n);
        int ok = 1;
        for (int i = 1; i < n; i++) {
            if ((s[i] & 0xC0) != 0x80) { ok = 0; break; }
            cp = (cp << 6) | (s[i] & 0x3F);
        }
        if (ok && cp >= 0x80) { *ps = s + n; return cp; }
    }
    *ps = s + 1;
    return c < 0xA0 ? win1252[c - 0x80] : c;
}

/* ---------- &entities; ---------- */
static const char *const latin1_names[96] = {
    "nbsp","iexcl","cent","pound","curren","yen","brvbar","sect","uml","copy","ordf","laquo","not","shy","reg","macr",
    "deg","plusmn","sup2","sup3","acute","micro","para","middot","cedil","sup1","ordm","raquo","frac14","frac12","frac34","iquest",
    "Agrave","Aacute","Acirc","Atilde","Auml","Aring","AElig","Ccedil","Egrave","Eacute","Ecirc","Euml","Igrave","Iacute","Icirc","Iuml",
    "ETH","Ntilde","Ograve","Oacute","Ocirc","Otilde","Ouml","times","Oslash","Ugrave","Uacute","Ucirc","Uuml","Yacute","THORN","szlig",
    "agrave","aacute","acirc","atilde","auml","aring","aelig","ccedil","egrave","eacute","ecirc","euml","igrave","iacute","icirc","iuml",
    "eth","ntilde","ograve","oacute","ocirc","otilde","ouml","divide","oslash","ugrave","uacute","ucirc","uuml","yacute","thorn","yuml" };
static const struct { const char *name; unsigned short cp; } other_names[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "AMP", '&' }, { "LT", '<' }, { "GT", '>' },
    { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "sbquo", 0x201A },
    { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "bdquo", 0x201E }, { "hellip", 0x2026 }, { "bull", 0x2022 },
    { "trade", 0x2122 }, { "euro", 0x20AC }, { "larr", 0x2190 }, { "uarr", 0x2191 }, { "rarr", 0x2192 }, { "darr", 0x2193 },
    { "harr", 0x2194 }, { "hearts", 0x2665 }, { "diams", 0x2666 }, { "clubs", 0x2663 }, { "spades", 0x2660 },
    { "OElig", 0x152 }, { "oelig", 0x153 }, { "Scaron", 0x160 }, { "scaron", 0x161 }, { "Yuml", 0x178 }, { "fnof", 0x192 },
    { "alpha", 0x3B1 }, { "beta", 0xDF }, { "pi", 0x3C0 }, { "Sigma", 0x3A3 }, { "sigma", 0x3C3 }, { "mu", 0xB5 },
    { "infin", 0x221E }, { "le", 0x2264 }, { "ge", 0x2265 }, { "asymp", 0x2248 }, { "radic", 0x221A }, { "minus", 0x2212 },
    { "thinsp", 0x2009 }, { "ensp", 0x2002 }, { "emsp", 0x2003 }, { "zwj", 0x200D }, { "zwnj", 0x200C }, { "lrm", 0x200E },
    { "rlm", 0x200F }, { "prime", 0x2032 }, { "Prime", 0x2033 }, { "dagger", 0x2020 }, { "Dagger", 0x2021 }, { "permil", 0x2030 },
    { "lsaquo", 0x2039 }, { "rsaquo", 0x203A }, { "frasl", 0x2044 }, { "circ", 0x2C6 }, { "tilde", 0x2DC } };

/* At '&': the character it stands for, or 0 if it isn't an entity. */
static unsigned entity(const char **ps, const char *end) {
    const char *s = *ps + 1;
    if (s < end && *s == '#') {
        s++;
        unsigned v = 0;
        int hex = s < end && (*s == 'x' || *s == 'X'), digits = 0;
        if (hex) s++;
        for (; s < end && digits < 8; s++, digits++) {
            char c = *s;
            if (c >= '0' && c <= '9') v = v * (hex ? 16 : 10) + (unsigned)(c - '0');
            else if (hex && ((c | 32) >= 'a' && (c | 32) <= 'f')) v = v * 16 + (unsigned)((c | 32) - 'a' + 10);
            else break;
        }
        if (!digits) return 0;
        if (s < end && *s == ';') s++;
        *ps = s;
        if (v >= 0x80 && v < 0xA0) v = win1252[v - 0x80];          /* what pages mean by &#150; and friends */
        return v ? v : '?';
    }
    char name[12];
    int n = 0;
    while (s < end && n < 11 && ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9'))) name[n++] = *s++;
    name[n] = 0;
    if (!n) return 0;
    int semi = s < end && *s == ';';
    unsigned cp = 0;
    for (int i = 0; i < 96 && !cp; i++) if (!strcmp(name, latin1_names[i])) cp = 0xA0 + (unsigned)i;
    for (unsigned i = 0; i < sizeof other_names / sizeof other_names[0] && !cp; i++)
        if (!strcmp(name, other_names[i].name)) cp = other_names[i].cp;
    if (!cp) return 0;
    if (!semi && cp != '&' && cp != '<' && cp != '>' && cp != '"' && cp != 0xA0) return 0;   /* old pages skip the ';' only on these */
    *ps = s + semi;
    return cp;
}

/* ---------- Building the page ---------- */
static struct web_doc *D;
static int style_now, link_now, newlines = 2, col, space, pre;
static long item_start = -1;      /* just after a list item's bullet: no new line there */

static int grow(void) {
    long room = D->room ? D->room * 2 : 65536;
    unsigned char *t = realloc(D->text, (size_t)room), *s;
    if (!t) return -1;
    D->text = t;
    if (!(s = realloc(D->style, (size_t)room))) return -1;
    D->style = s;
    unsigned short *l = realloc(D->link, (size_t)room * sizeof *l);
    if (!l) return -1;
    D->link = l;
    D->room = room;
    return 0;
}

static int oom;
static void put(unsigned char c, int style) {
    if (D->len + 1 >= D->room && grow()) { oom = 1; return; }
    D->text[D->len] = c;
    D->style[D->len] = (unsigned char)style;
    D->link[D->len] = (unsigned short)link_now;
    D->len++;
    if (c == '\n') { newlines++; col = 0; } else { newlines = 0; col++; }
}

static void line_break(void) { if (newlines == 0 && D->len != item_start) put('\n', 0); space = 0; }
static void paragraph(void) { if (D->len == item_start) return; while (newlines < 2) put('\n', 0); space = 0; }

/* One character of the page's text. */
static void text_cp(unsigned cp, int style) {
    if (pre) {
        if (cp == '\r') return;
        if (cp == '\n') { put('\n', 0); return; }
        if (cp == '\t') { do put(' ', style); while (col % 8); return; }
    } else if (cp == ' ' || cp == '\n' || cp == '\r' || cp == '\t' || cp == '\f' || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A)) {
        if (newlines == 0 && D->len != item_start) space = 1;
        return;
    }
    if (cp < 0x20) return;
    char one[2];
    const char *s = spell(cp, one);
    if (!*s) return;
    if (space) {
        /* The space belongs to a link only if the link started before it. */
        int l = link_now;
        if (!D->len || D->link[D->len - 1] != link_now) link_now = 0;
        put(' ', style);
        link_now = l;
        space = 0;
    }
    for (; *s; s++) put((unsigned char)*s, style);
}

static void text_str(const char *s, int style) { while (*s) text_cp((unsigned char)*s++, style); }

/* ---------- Tags ---------- */
static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int starts_ci(const char *s, const char *end, const char *p) {
    while (*p) { if (s >= end || lc(*s++) != lc(*p++)) return 0; }
    return 1;
}
static int is_name(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == ':' || c == '_'; }

struct tag {
    char name[16];
    int closing, self_closing, hidden, size, checked, selected, refresh;
    char href[1100], alt[200], classid[300], type[24];   /* href: also a form's action */
    char aname[64], value[256], hint[64], method[8];     /* name=, value= (or a meta's content=), placeholder= */
};

/* Reads one attribute value, entities decoded (as ASCII where they're ASCII). */
static void attr_value(const char **ps, const char *end, char *out, int max) {
    const char *s = *ps;
    char q = 0;
    if (s < end && (*s == '"' || *s == '\'')) q = *s++;
    int n = 0;
    while (s < end && (q ? *s != q : (*s != ' ' && *s != '>' && *s != '\t' && *s != '\n' && *s != '\r'))) {
        if (*s == '&') {
            const char *t = s;
            unsigned cp = entity(&t, end);
            if (cp && cp < 0x80) { if (n < max - 1) out[n++] = (char)cp; s = t; continue; }
            if (cp) { char one[2]; const char *sp = spell(cp, one); while (*sp && n < max - 1) out[n++] = *sp++; s = t; continue; }
        }
        if (n < max - 1 && *s != '\n' && *s != '\r' && *s != '\t') out[n++] = *s;
        s++;
    }
    if (q && s < end) s++;
    out[n] = 0;
    *ps = s;
}

/* At '<': reads the whole tag. 0 = it isn't one ("a < b"). */
static int read_tag(const char **ps, const char *end, struct tag *t) {
    const char *s = *ps + 1;
    t->name[0] = 0;
    t->closing = t->self_closing = t->hidden = t->size = t->checked = t->selected = t->refresh = 0;
    t->href[0] = t->alt[0] = t->classid[0] = t->type[0] = 0;
    t->aname[0] = t->value[0] = t->hint[0] = t->method[0] = 0;
    if (s < end && *s == '/') { t->closing = 1; s++; }
    int n = 0;
    if (s >= end || !((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
    while (s < end && is_name(*s)) { if (n < 15) t->name[n++] = lc(*s); s++; }
    t->name[n] = 0;
    int cl = 0;
    while (s < end && *s != '>') {
        if (*s == '/' && s + 1 < end && s[1] == '>') { t->self_closing = 1; s++; continue; }
        if (!is_name(*s)) { s++; continue; }
        char an[24];
        int k = 0;
        while (s < end && is_name(*s)) { if (k < 23) an[k++] = lc(*s); s++; }
        an[k] = 0;
        while (s < end && (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t')) s++;
        char val[1100];
        val[0] = 0;
        if (s < end && *s == '=') {
            s++;
            while (s < end && (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t')) s++;
            attr_value(&s, end, val, sizeof val);
        }
#define KEEP(f) do { strncpy(t->f, val, sizeof t->f - 1); t->f[sizeof t->f - 1] = 0; } while (0)
        if (!strcmp(an, "href") || !strcmp(an, "action")) strcpy(t->href, val);
        else if (!strcmp(an, "name")) KEEP(aname);
        else if (!strcmp(an, "value") || !strcmp(an, "content")) KEEP(value);
        else if (!strcmp(an, "placeholder")) KEEP(hint);
        else if (!strcmp(an, "method")) KEEP(method);
        else if (!strcmp(an, "size")) t->size = atoi(val);
        else if (!strcmp(an, "checked")) t->checked = 1;
        else if (!strcmp(an, "selected")) t->selected = 1;
        else if (!strcmp(an, "http-equiv")) t->refresh = !strcmp(val, "refresh") || !strcmp(val, "Refresh");
        else if (!strcmp(an, "alt")) { strncpy(t->alt, val, sizeof t->alt - 1); t->alt[sizeof t->alt - 1] = 0; }
        else if (!strcmp(an, "type")) { strncpy(t->type, val, sizeof t->type - 1); t->type[sizeof t->type - 1] = 0; }
        else if (!strcmp(an, "hidden")) t->hidden = 1;
        else if (!strcmp(an, "aria-hidden") && !strcmp(val, "true")) t->hidden = 1;
        else if (!strcmp(an, "style")) {
            /* display:none */
            char *ve = val + strlen(val);
            for (char *v = val; *v; v++)
                if ((*v == 'd' || *v == 'D') && starts_ci(v, ve, "display")) {
                    char *w = v + 7;
                    while (*w == ' ' || *w == ':') w++;
                    if (starts_ci(w, ve, "none")) t->hidden = 1;
                }
        } else if ((!strcmp(an, "class") || !strcmp(an, "id")) && cl < (int)sizeof t->classid - 2) {
            int l = (int)strlen(val);
            if (l > (int)sizeof t->classid - 2 - cl) l = (int)sizeof t->classid - 2 - cl;
            memcpy(t->classid + cl, val, (size_t)l);
            cl += l;
            t->classid[cl++] = ' ';
            t->classid[cl] = 0;
        }
    }
    if (s < end) s++;
    *ps = s;
    return 1;
}

static int is(const struct tag *t, const char *const *list) {
    for (; *list; list++) if (!strcmp(t->name, *list)) return 1;
    return 0;
}
static const char *const void_tags[] = { "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta",
                                         "param", "source", "track", "wbr", 0 };
static const char *const raw_tags[] = { "script", "style", "textarea", "xmp", 0 };   /* textarea: skipped (no forms yet) */
static const char *const skip_tags[] = { "svg", "math", "select", "template", "iframe", "object", "canvas", "audio",
                                         "video", "noscript", "button", "dialog", 0 };
static const char *const para_tags[] = { "p", "h1", "h2", "h3", "h4", "h5", "h6", "pre", "blockquote", "table", "dl",
                                         "figure", "hr", 0 };
static const char *const line_tags[] = { "div", "li", "dt", "dd", "tr", "section", "article", "header", "footer", "nav",
                                         "main", "aside", "figcaption", "fieldset", "address", "details", "summary",
                                         "caption", "center", "ul", "ol", "menu", "label", "picture", 0 };

/* Words in class="..." / id="..." that mean "this is an advert". */
static int looks_like_ad(const char *c) {
    while (*c) {
        while (*c == ' ') c++;
        const char *w = c;
        while (*c && *c != ' ') c++;
        int n = (int)(c - w);
        char word[40];
        if (!n || n > 39) continue;
        for (int i = 0; i < n; i++) word[i] = lc(w[i]);
        word[n] = 0;
        if (!strcmp(word, "ad") || !strcmp(word, "ads") || !strcmp(word, "advert") || !strcmp(word, "advertisement") ||
            !strncmp(word, "ad-", 3) || !strncmp(word, "ad_", 3) || !strncmp(word, "ads-", 4) || !strncmp(word, "ads_", 4) ||
            !strncmp(word, "advert", 6) || !strncmp(word, "sponsor", 7) || !strncmp(word, "dfp-", 4) ||
            !strncmp(word, "gpt-ad", 6) || !strncmp(word, "google-ad", 9) || !strncmp(word, "adslot", 6) ||
            !strncmp(word, "adunit", 6) || !strncmp(word, "ad-slot", 7) || !strcmp(word, "promo-ad"))
            return 1;
    }
    return 0;
}

/* Skips to after the end of element `name` (the same kind inside it are
   counted). 0 = its end wasn't found, and nothing was skipped. */
static int skip_element(const char **ps, const char *end, const char *name) {
    const char *s = *ps;
    int depth = 1;
    struct tag t;
    while (s < end) {
        if (*s != '<') { s++; continue; }
        if (starts_ci(s, end, "<!--")) {
            const char *e = s + 4;
            while (e + 2 < end && !(e[0] == '-' && e[1] == '-' && e[2] == '>')) e++;
            s = e + 3;
            continue;
        }
        const char *at = s;
        if (!read_tag(&s, end, &t)) { s = at + 1; continue; }
        if (!t.closing && is(&t, raw_tags)) {             /* a script inside: its text isn't tags */
            char close[20] = "</";
            memcpy(close + 2, t.name, strlen(t.name) + 1);
            while (s < end && !starts_ci(s, end, close)) s++;
            continue;
        }
        if (strcmp(t.name, name)) continue;
        if (t.closing) { if (--depth == 0) { *ps = s; return 1; } }
        else if (!t.self_closing) depth++;
    }
    return 0;
}

static int add_link(const char *href) {
    if (D->nlinks >= WEB_FIELD - 1) return 0;
    if (D->nlinks == D->links_room) {
        int room = D->links_room ? D->links_room * 2 : 256;
        char **l = realloc(D->links, (size_t)room * sizeof *l);
        if (!l) return 0;
        D->links = l;
        D->links_room = room;
    }
    size_t n = strlen(href);
    char *c = malloc((long)n + 1);
    if (!c) return 0;
    memcpy(c, href, n + 1);
    D->links[D->nlinks++] = c;
    return D->nlinks;
}

/* ---------- Forms ---------- */
int web_hide_ads = 1;
static int form_now = -1;

static int add_form(const char *action, int post) {
    if (D->nforms == D->forms_room) {
        int room = D->forms_room ? D->forms_room * 2 : 8;
        struct web_form *f = realloc(D->forms, (size_t)room * sizeof *f);
        if (!f) return -1;
        D->forms = f; D->forms_room = room;
    }
    struct web_form *f = &D->forms[D->nforms];
    strncpy(f->action, action, sizeof f->action - 1);
    f->action[sizeof f->action - 1] = 0;
    f->post = post;
    return D->nforms++;
}

static struct web_field *add_field(int type, const char *name, const char *value) {
    if (form_now < 0 || D->nfields >= 0x7FFF) return 0;
    if (D->nfields == D->fields_room) {
        int room = D->fields_room ? D->fields_room * 2 : 16;
        struct web_field *f = realloc(D->fields, (size_t)room * sizeof *f);
        if (!f) return 0;
        D->fields = f; D->fields_room = room;
    }
    struct web_field *f = &D->fields[D->nfields++];
    memset(f, 0, sizeof *f);
    f->form = form_now;
    f->type = type;
    f->start = -1;
    strncpy(f->name, name, sizeof f->name - 1);
    strncpy(f->value, value, sizeof f->value - 1);
    return f;
}

/* A field's place in the text: a box of `size` blanks, or "[ label ]". */
static void field_cells(struct web_field *f, const char *label, int size) {
    if (space && newlines == 0) put(' ', style_now);
    space = 0;
    int keep = link_now;
    link_now = WEB_FIELD + (int)(f - D->fields);
    f->start = D->len;
    if (label) {
        put('[', 0); put(WEB_BLANK, 0);                  /* (blanks that aren't spaces: a button isn't split over lines) */
        for (const char *c = label; *c; c++) put(*c == ' ' ? WEB_BLANK : (unsigned char)*c, 0);
        put(WEB_BLANK, 0); put(']', 0);
    } else {
        if (size < 4) size = 4;
        if (size > 40) size = 40;
        f->size = size;
        for (int i = 0; i < size; i++) put(WEB_BLANK, 0);
    }
    link_now = keep;
    space = 1;
}

/* The text up to </name> (tags dropped, spaces squeezed): a button's
   label or a text area's contents. */
static void inner_text(const char *s, const char *end, const char *close, char *out, int max) {
    int n = 0, sp = 0;
    while (s < end && !starts_ci(s, end, close)) {
        if (*s == '<') { while (s < end && *s != '>') s++; s++; continue; }
        unsigned cp;
        if (*s == '&') { const char *e = s; cp = entity(&e, end); if (cp) s = e; else { cp = '&'; s++; } }
        else cp = next_char((const unsigned char **)&s, (const unsigned char *)end);
        if (cp == ' ' || cp == '\n' || cp == '\r' || cp == '\t' || cp == 0xA0) { sp = n > 0; continue; }
        char one[2];
        const char *c = spell(cp, one);
        if (*c && sp && n < max - 1) { out[n++] = ' '; sp = 0; }
        for (; *c && n < max - 1; c++) out[n++] = *c;
    }
    out[n] = 0;
}

static const char *find_ci(const char *s, const char *end, const char *what) {
    while (s < end && !starts_ci(s, end, what)) s++;
    return s;
}

/* <select>: the chosen option (or the first) is sent, as if hidden. */
static void read_select(const char *s, const char *end, const char *name) {
    const char *stop = find_ci(s, end, "</select");
    char first[256] = "", chosen[256] = "";
    int have_first = 0, have_chosen = 0;
    struct tag o;
    while (s < stop) {
        if (*s != '<') { s++; continue; }
        const char *at = s;
        if (!read_tag(&s, stop, &o)) { s = at + 1; continue; }
        if (o.closing || strcmp(o.name, "option")) continue;
        char v[256];
        if (o.value[0]) strcpy(v, o.value);
        else inner_text(s, stop, "<", v, sizeof v);
        if (!have_first) { strcpy(first, v); have_first = 1; }
        if (o.selected && !have_chosen) { strcpy(chosen, v); have_chosen = 1; }
    }
    if (name[0]) add_field(WF_HIDDEN, name, have_chosen ? chosen : first);
}

/* <title>: the text until </title>, squeezed. */
static void read_title(const char **ps, const char *end) {
    const unsigned char *s = (const unsigned char *)*ps;
    int n = 0, sp = 0;
    while ((const char *)s < end && !starts_ci((const char *)s, end, "</title")) {
        unsigned cp;
        if (*s == '&') {
            const char *t = (const char *)s;
            cp = entity(&t, end);
            if (cp) s = (const unsigned char *)t; else { cp = '&'; s++; }
        } else cp = next_char(&s, (const unsigned char *)end);
        if (cp == ' ' || cp == '\n' || cp == '\r' || cp == '\t' || cp == 0xA0) { sp = n > 0; continue; }
        char one[2];
        const char *c = spell(cp, one);
        if (*c && sp && n < (int)sizeof D->title - 1) { D->title[n++] = ' '; sp = 0; }
        for (; *c && n < (int)sizeof D->title - 1; c++) D->title[n++] = *c;
    }
    D->title[n] = 0;
    *ps = (const char *)s;
}

int web_read_html(const char *src, long len, int html, struct web_doc *d) {
    memset(d, 0, sizeof *d);
    D = d;
    style_now = link_now = col = space = pre = oom = 0;
    item_start = -1;
    form_now = -1;
    newlines = 2;
    const char *s = src, *end = src + len;
    if (!html) {
        pre = 1;
        while (s < end && !oom) text_cp(next_char((const unsigned char **)&s, (const unsigned char *)end), WS_PRE);
        return oom ? -1 : 0;
    }
    int head = 0, bold = 0, list_depth = 0, have_title = 0;
    int counters[8] = { 0 }, ordered[8] = { 0 };
    struct tag t;
    while (s < end && !oom) {
        if (*s == '<') {
            if (starts_ci(s, end, "<!--")) {
                const char *e = s + 4;
                while (e + 2 < end && !(e[0] == '-' && e[1] == '-' && e[2] == '>')) e++;
                s = e + 3;
                continue;
            }
            if (s + 1 < end && (s[1] == '!' || s[1] == '?')) {    /* <!DOCTYPE ...>, <?xml ...?> */
                while (s < end && *s != '>') s++;
                s++;
                continue;
            }
            const char *at = s;
            if (!read_tag(&s, end, &t)) { s = at + 1; text_cp('<', style_now); continue; }
            /* Things not shown at all. */
            if (!t.closing && !strcmp(t.name, "title")) {
                if (!have_title) { read_title(&s, end); have_title = 1; }
                else while (s < end && !starts_ci(s, end, "</title")) s++;
                continue;
            }
            /* Forms: text boxes and buttons; the rest is sent as it is. */
            if (!strcmp(t.name, "form")) {
                line_break();
                form_now = t.closing ? -1 : add_form(t.href, !strcmp(t.method, "post") || !strcmp(t.method, "POST"));
                continue;
            }
            if (!t.closing && form_now >= 0 && !t.hidden) {
                const char *ty = t.type;
                if (!strcmp(t.name, "input")) {
                    struct web_field *f;
                    if (!strcmp(ty, "hidden")) add_field(WF_HIDDEN, t.aname, t.value);
                    else if (!strcmp(ty, "checkbox") || !strcmp(ty, "radio")) { if (t.checked && t.aname[0]) add_field(WF_HIDDEN, t.aname, t.value[0] ? t.value : "on"); }
                    else if (!strcmp(ty, "submit") || !strcmp(ty, "image")) {
                        if ((f = add_field(WF_SUBMIT, t.aname, t.value))) field_cells(f, t.value[0] ? t.value : "Submit", 0);
                    } else if (!ty[0] || !strcmp(ty, "text") || !strcmp(ty, "search") || !strcmp(ty, "email") || !strcmp(ty, "url") ||
                               !strcmp(ty, "tel") || !strcmp(ty, "number") || !strcmp(ty, "password")) {
                        if ((f = add_field(strcmp(ty, "password") ? WF_TEXT : WF_PASSWORD, t.aname, t.value))) {
                            strncpy(f->hint, t.hint, sizeof f->hint - 1);
                            field_cells(f, 0, t.size ? t.size : 24);
                        }
                    }
                    continue;
                }
                if (!strcmp(t.name, "button") && strcmp(ty, "button") && strcmp(ty, "reset")) {
                    char label[64];
                    inner_text(s, end, "</button", label, sizeof label);
                    struct web_field *f = add_field(WF_SUBMIT, t.aname, t.value);
                    if (f) field_cells(f, label[0] ? label : "Submit", 0);
                    s = find_ci(s, end, "</button");
                    continue;
                }
                if (!strcmp(t.name, "textarea")) {
                    char text[256];
                    inner_text(s, end, "</textarea", text, sizeof text);
                    struct web_field *f = add_field(WF_TEXT, t.aname, text);
                    if (f) { strncpy(f->hint, t.hint, sizeof f->hint - 1); field_cells(f, 0, 32); }
                    s = find_ci(s, end, "</textarea");
                    continue;
                }
                if (!strcmp(t.name, "select")) {
                    read_select(s, end, t.aname);
                    s = find_ci(s, end, "</select");
                    continue;
                }
            }
            /* <meta http-equiv="refresh" content="0; url=...">: a page that sends you on. */
            if (!strcmp(t.name, "meta") && t.refresh && !d->refresh[0]) {
                const char *u = t.value;
                while (*u && !starts_ci(u, u + strlen(u), "url=")) u++;
                if (*u) {
                    u += 4;
                    while (*u == ' ' || *u == '\'' || *u == '"') u++;
                    int k = 0;
                    while (u[k] && u[k] != '\'' && u[k] != '"' && k < (int)sizeof d->refresh - 1) { d->refresh[k] = u[k]; k++; }
                    d->refresh[k] = 0;
                }
                continue;
            }
            if (!t.closing && is(&t, raw_tags)) {
                char close[20] = "</";
                memcpy(close + 2, t.name, strlen(t.name) + 1);
                const char *from = s;
                while (s < end && !starts_ci(s, end, close)) s++;
                if (!strcmp(t.name, "script")) d->script_bytes += s - from;
                continue;
            }
            if (!t.closing && !t.self_closing && !is(&t, void_tags)) {
                int ad = web_hide_ads && looks_like_ad(t.classid);
                if (ad || t.hidden || is(&t, skip_tags)) {
                    const char *after = s;
                    if (skip_element(&after, end, t.name)) { s = after; if (ad) d->ads_hidden++; continue; }
                }
            }
            /* Lines and paragraphs. */
            int was_pre = pre;
            if (is(&t, para_tags) || ((!strcmp(t.name, "ul") || !strcmp(t.name, "ol")) && list_depth == (t.closing ? 1 : 0)))
                paragraph();
            else if (is(&t, line_tags)) line_break();
            const char *n = t.name;
            if (!strcmp(n, "br")) { put('\n', 0); if (newlines > 2) D->len--, newlines--; space = 0; }
            else if (!strcmp(n, "hr")) { put(WEB_RULE, 0); put('\n', 0); }
            else if (n[0] == 'h' && n[1] >= '1' && n[1] <= '6' && !n[2]) head = !t.closing;
            else if (!strcmp(n, "b") || !strcmp(n, "strong")) bold += t.closing ? (bold > 0 ? -1 : 0) : 1;
            else if (!strcmp(n, "pre") || !strcmp(n, "listing")) pre = !t.closing;
            else if (!strcmp(n, "ul") || !strcmp(n, "ol") || !strcmp(n, "menu")) {
                if (!t.closing) { if (list_depth < 8) { counters[list_depth] = 0; ordered[list_depth] = n[0] == 'o'; } list_depth++; }
                else if (list_depth > 0) list_depth--;
            } else if (!strcmp(n, "li") && !t.closing) {
                int lv = list_depth > 0 ? list_depth - 1 : 0;
                if (lv > 7) lv = 7;
                for (int i = 0; i < 2 * lv + 1; i++) put(' ', 0);
                if (ordered[lv]) {
                    char num[12];
                    int k = 0, v = ++counters[lv];
                    char rev[12]; int r = 0;
                    do rev[r++] = (char)('0' + v % 10); while ((v /= 10) && r < 10);
                    while (r) num[k++] = rev[--r];
                    num[k++] = '.'; num[k] = 0;
                    for (char *c = num; *c; c++) put((unsigned char)*c, 0);
                } else put(WEB_BULLET, 0);
                put(' ', 0);
                space = 0;
                item_start = D->len;
            } else if (!strcmp(n, "dd") && !t.closing) { put(' ', 0); put(' ', 0); put(' ', 0); put(' ', 0); item_start = D->len; }
            else if ((!strcmp(n, "td") || !strcmp(n, "th")) && !t.closing) { if (newlines == 0) { put(' ', 0); space = 1; } }
            else if (!strcmp(n, "a")) {
                if (t.closing) link_now = 0;
                else {
                    link_now = 0;
                    if (space && newlines == 0) { put(' ', style_now); space = 0; }   /* the space before isn't part of it */
                    if (t.href[0] && t.href[0] != '#' && !starts_ci(t.href, t.href + strlen(t.href), "javascript:"))
                        link_now = add_link(t.href);
                }
            } else if (!strcmp(n, "img") && t.alt[0]) {
                if (space && newlines == 0) { put(' ', 0); space = 0; }
                text_cp('[', WS_DIM); text_str(t.alt, WS_DIM); text_cp(']', WS_DIM);
                space = 1;
            }
            if (was_pre && !pre) line_break();
            style_now = (head ? WS_HEAD : 0) | (bold ? WS_BOLD : 0) | (pre ? WS_PRE : 0);
            continue;
        }
        if (*s == '&') {
            const char *e = s;
            unsigned cp = entity(&e, end);
            if (cp) { s = e; text_cp(cp, style_now); continue; }
            s++;
            text_cp('&', style_now);
            continue;
        }
        text_cp(next_char((const unsigned char **)&s, (const unsigned char *)end), style_now);
    }
    while (d->len && (d->text[d->len - 1] == '\n' || d->text[d->len - 1] == ' ')) d->len--;
    return oom ? -1 : 0;
}

void web_doc_free(struct web_doc *d) {
    free(d->text); free(d->style); free(d->link);
    free(d->fields); free(d->forms);
    for (int i = 0; i < d->nlinks; i++) free(d->links[i]);
    free(d->links);
    memset(d, 0, sizeof *d);
}

/* "  * " or " 12. " at the start of a line: how wide (0 = not a list item). */
static int item_width(const unsigned char *t, long at, long len) {
    long i = at;
    while (i < len && t[i] == ' ') i++;
    if (i < len && t[i] == WEB_BULLET) i++;
    else {
        long d = i;
        while (i < len && t[i] >= '0' && t[i] <= '9') i++;
        if (i == d || i >= len || t[i] != '.') return 0;
        i++;
    }
    if (i >= len || t[i] != ' ') return 0;
    return (int)(i + 1 - at);
}

long web_wrap(const struct web_doc *d, int cols, struct web_line **lines) {
    if (cols < 8) cols = 8;
    long room = 1024, n = 0;
    struct web_line *l = malloc(room * (long)sizeof *l);
    if (!l) { *lines = 0; return 0; }
    long pos = 0;
    const unsigned char *t = d->text;
    int hang = 0, indent = 0;                   /* a list item's next lines start under its text */
    while (pos < d->len) {
        if (pos == 0 || t[pos - 1] == '\n') {
            hang = item_width(t, pos, d->len);
            if (hang > cols / 2) hang = 0;
            indent = 0;
        }
        int width = cols - indent;
        long s = pos, i = pos, last_space = -1;
        while (i < d->len && t[i] != '\n' && i - s < width) { if (t[i] == ' ' && i - s > hang - indent) last_space = i; i++; }
        long len, next;
        if (i >= d->len || t[i] == '\n') { len = i - s; next = i + 1; }
        else if (t[i] == ' ') { len = i - s; next = i + 1; }
        else if (last_space > s) { len = last_space - s; next = last_space + 1; }
        else { len = width; next = i; }
        if (n == room) {
            struct web_line *m = realloc(l, (size_t)(room * 2) * sizeof *l);
            if (!m) break;
            l = m; room *= 2;
        }
        l[n].start = s; l[n].len = (int)len; l[n].indent = indent;
        n++;
        pos = next;
        indent = hang;
    }
    *lines = l;
    return n;
}

/* (Ed8 V8) The character helpers, for the page tree (dom.c). */
unsigned web_next_char(const unsigned char **ps, const unsigned char *end) { return next_char(ps, end); }
unsigned web_entity(const char **ps, const char *end) { return entity(ps, end); }
const char *web_spell(unsigned cp, char one[2]) { return spell(cp, one); }
int web_looks_like_ad(const char *classid) { return looks_like_ad(classid); }
