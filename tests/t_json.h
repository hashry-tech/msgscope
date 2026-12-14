/* A very small JSON checker for the tests: objects, arrays, strings, numbers, true, false and null.
 * is_json(s) is 1 when s is one whole value. */
#ifndef MSGSCOPE_T_JSON_H
#define MSGSCOPE_T_JSON_H

#include <string.h>

static const char *j_ws(const char *p) { while (*p == ' ') p++; return p; }
static const char *j_value(const char *p);
static const char *j_string(const char *p)
{
    if (*p != '"') return NULL;
    for (p++; *p != '"'; p++) {
        if (*p == '\0' || (unsigned char)*p < 0x20) return NULL;
        if (*p == '\\') {
            p++;
            if (*p == 'u') { for (int i = 0; i < 4; i++) { p++; if (!strchr("0123456789abcdefABCDEF", *p) || !*p) return NULL; } }
            else if (!*p || !strchr("\"\\/bfnrt", *p)) return NULL;
        }
    }
    return p + 1;
}
static const char *j_value(const char *p)
{
    p = j_ws(p);
    if (*p == '"') return j_string(p);
    if (strncmp(p, "null", 4) == 0) return p + 4;
    if (strncmp(p, "true", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (*p == '{') {
        p = j_ws(p + 1);
        if (*p == '}') return p + 1;
        for (;;) {
            p = j_string(j_ws(p));      if (p == NULL) return NULL;
            p = j_ws(p);                if (*p != ':') return NULL;
            p = j_value(p + 1);         if (p == NULL) return NULL;
            p = j_ws(p);
            if (*p == '}') return p + 1;
            if (*p != ',') return NULL;
            p++;
        }
    }
    if (*p == '[') {
        p = j_ws(p + 1);
        if (*p == ']') return p + 1;
        for (;;) {
            p = j_value(p);             if (p == NULL) return NULL;
            p = j_ws(p);
            if (*p == ']') return p + 1;
            if (*p != ',') return NULL;
            p++;
        }
    }
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        if (*p == '-') p++;
        if (!(*p >= '0' && *p <= '9')) return NULL;
        while (*p >= '0' && *p <= '9') p++;
        return p;
    }
    return NULL;
}
static int is_json(const char *line) { const char *e = j_value(line); return e != NULL && *j_ws(e) == '\0'; }

#endif
