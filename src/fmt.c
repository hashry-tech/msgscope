/* fmt: see fmt.h. */
#include "fmt.h"
#include "msgnames.h"

#include <stdio.h>
#include <string.h>

void fmt_dur(char *out, size_t max, uint64_t ns)
{
    if (ns < 999500ULL) {                                /* below a millisecond: whole microseconds */
        snprintf(out, max, "%lluus", (unsigned long long)((ns + 500) / 1000));
    } else if (ns < 9999950000ULL) {                     /* below ten seconds: milliseconds, one decimal */
        unsigned long long tenths = (ns + 50000) / 100000;
        snprintf(out, max, "%llu.%llums", tenths / 10, tenths % 10);
    } else {                                             /* seconds, one decimal */
        unsigned long long tenths = (ns + 50000000ULL) / 100000000ULL;
        snprintf(out, max, "%llu.%llus", tenths / 10, tenths % 10);
    }
}

void fmt_tod(char *out, size_t max, const struct ms_trace_info *info, uint64_t t_ns, int millis)
{
    unsigned long long sec = t_ns / 1000000000ULL, ms = t_ns % 1000000000ULL / 1000000ULL;

    if (info == NULL || info->boot_tod_s < 0) {          /* we do not know when the system booted */
        if (millis) snprintf(out, max, "%llu.%03llu", sec, ms);
        else        snprintf(out, max, "%llu", sec);
        return;
    }
    unsigned long long tod = ((unsigned long long)info->boot_tod_s + sec) % 86400ULL;
    if (millis) snprintf(out, max, "%02llu:%02llu:%02llu.%03llu", tod / 3600, tod / 60 % 60, tod % 60, ms);
    else        snprintf(out, max, "%02llu:%02llu:%02llu", tod / 3600, tod / 60 % 60, tod % 60);
}

void fmt_name(char *out, size_t max, const struct names *nm, int pid)
{
    const char *n = nm != NULL ? names_get(nm, pid) : NULL;
    if (n != NULL) snprintf(out, max, "%s", n);
    else           snprintf(out, max, "pid %d", pid);
}

void fmt_who(char *out, size_t max, const struct names *nm, int pid, int tid)
{
    char name[64];
    fmt_name(name, sizeof(name), nm, pid);
    if (tid != 0) snprintf(out, max, "%s/%d", name, tid);
    else          snprintf(out, max, "%s", name);
}

void fmt_who_fit(char *out, size_t max, const struct names *nm, int pid, int tid, int width)
{
    char name[64], id[16] = "";

    if (max == 0) return;
    fmt_name(name, sizeof(name), nm, pid);
    if (tid != 0) snprintf(id, sizeof(id), "/%d", tid);

    size_t room = width > 0 ? (size_t)width : 0;
    if (room > max - 1) room = max - 1;                  /* never more than the buffer holds */
    size_t id_len = strlen(id);
    if (id_len > room) id_len = room;                    /* a column too narrow even for the id */
    size_t name_len = strlen(name);
    if (name_len > room - id_len) name_len = room - id_len;   /* the name gives way, not the id */
    snprintf(out, max, "%.*s%.*s", (int)name_len, name, (int)id_len, id);
}

void fmt_count(char *out, size_t max, uint64_t n)
{
    char   digits[24], buf[32];
    int    len = snprintf(digits, sizeof(digits), "%llu", (unsigned long long)n);
    size_t o = 0;
    for (int i = 0; i < len; i++) {
        if (i > 0 && (len - i) % 3 == 0) buf[o++] = ',';
        buf[o++] = digits[i];
    }
    buf[o] = '\0';
    snprintf(out, max, "%s", buf);
}

const char *fmt_result(enum ms_result r)
{
    switch (r) {
    case MS_REPLIED:   return "reply";
    case MS_STATUS:    return "status";
    case MS_UNBLOCKED: return "unblocked";
    }
    return "?";
}

void fmt_type(char *out, size_t max, const struct ms_call *c)
{
    if (!c->has_type) { snprintf(out, max, "-"); return; }        /* no entry event: we do not know */
    const char *n = msg_type_short(c->mtype, c->msub);
    if (n != NULL) snprintf(out, max, "%s", n);
    else           snprintf(out, max, "0x%x", c->mtype);          /* a program's own type: just the number */
}

void fmt_outcome(char *out, size_t max, const struct ms_call *c)
{
    if (!c->has_code) { snprintf(out, max, "%s", fmt_result(c->result)); return; }   /* no exit event */
    if (c->err == 0)  { snprintf(out, max, "ok"); return; }
    const char *n = msg_errno_name(c->err);
    if (n != NULL) snprintf(out, max, "%s", n);
    else           snprintf(out, max, "errno %d", c->err);
}
