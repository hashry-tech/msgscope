/* view_chains: one tree per top call. See view.h. */
#include "view.h"
#include "fmt.h"

#include <string.h>

#define CALL_WIDTH 40   /* the CALL column, with the indent; the same number is in the header's format string */
#define SIDE_LEAST 8    /* a name is never cut shorter than this, even deep in a tree */
#define MAX_LEVELS 32   /* levels the view keeps track of; the tracker cuts a chain at 16 */

void view_chains_header(FILE *out)
{
    fprintf(out, "%-12s  %-40s  %-13s  %8s  %8s  %s\n", "TIME", "CALL", "TYPE", "TOTAL", "OWN", "RESULT");
    fflush(out);
}

static uint64_t total_ns(const struct ms_call *c)
{
    return c->t_end > c->t_send ? c->t_end - c->t_send : 0;
}

/* OWN: the call's time less the calls made directly inside it. A call inside
 * can run on after the call it was made inside has timed out: never below 0. */
static uint64_t own_ns(const struct chain_node *nd)
{
    uint64_t total = total_ns(&nd->call);
    return total > nd->inner_ns ? total - nd->inner_ns : 0;
}

/* "client/tid > server/tid" in at most `room` characters. When it is too
 * long the names are cut and the thread ids are kept; a short side leaves
 * its room to the long one. */
static void put_call(struct buf *b, const struct ms_call *c, const struct names *nm, int room)
{
    char client[96], server[96];
    fmt_who(client, sizeof(client), nm, c->cpid, c->ctid);
    fmt_who(server, sizeof(server), nm, c->spid, c->stid);
    int lc = (int)strlen(client), ls = (int)strlen(server);

    room -= 3;                                       /* " > " */
    if (room < 2 * SIDE_LEAST) room = 2 * SIDE_LEAST;
    if (lc + ls > room) {
        int half = room / 2;
        if (lc <= half)             ls = room - lc;
        else if (ls <= room - half) lc = room - ls;
        else                        { lc = half; ls = room - half; }
        fmt_who_fit(client, sizeof(client), nm, c->cpid, c->ctid, lc);
        fmt_who_fit(server, sizeof(server), nm, c->spid, c->stid, ls);
    }
    buf_printf(b, "%s > %s", client, server);
}

/* One line. depth is how far in it stands; a marked line has "? " where its
 * indent ends. tail is what follows RESULT, or NULL. */
static void put_line(struct buf *b, const struct chain_node *nd, int show_time, int depth, int marked,
                     const char *tail, const struct names *nm, const struct ms_trace_info *info)
{
    const struct ms_call *c = &nd->call;
    char tod[24] = "", type[32], total[16], own[16], outcome[32];

    if (show_time) fmt_tod(tod, sizeof(tod), info, c->t_end, 1);
    fmt_type(type, sizeof(type), c);
    fmt_outcome(outcome, sizeof(outcome), c);
    fmt_dur(total, sizeof(total), total_ns(c));
    fmt_dur(own, sizeof(own), own_ns(nd));

    buf_printf(b, "%-12s  ", tod);
    size_t at = b->len;
    int    indent = 2 * depth;
    if (marked && indent == 0) indent = 2;           /* a call alone: the mark still needs its place */
    for (int i = 0; i < indent - 2; i++) buf_puts(b, " ");
    if (indent > 0) buf_puts(b, marked ? "? " : "  ");
    put_call(b, c, nm, CALL_WIDTH - indent);
    for (size_t used = b->len - at; used < CALL_WIDTH; used++) buf_puts(b, " ");

    buf_printf(b, "  %-13.13s  %8s  %8s  ", type, total, own);
    if (tail != NULL) buf_printf(b, "%-9s  %s\n", outcome, tail);
    else              buf_printf(b, "%s\n", outcome);
}

void view_chains_tree(FILE *out, const struct chain_node *node, size_t n, enum chain_mark mark,
                      const struct names *nm, const struct ms_trace_info *info)
{
    static struct buf text;                          /* kept between calls: one tree is built at a time */

    if (n == 0) return;
    buf_reset(&text);

    if (mark != CHAIN_TREE) {                        /* one call alone, and the word why */
        const char *why = mark == CHAIN_LATE ? "late" : mark == CHAIN_ORPHAN ? "orphan" : "early";
        put_line(&text, &node[0], 1, 0, node[0].call.guess, why, nm, info);
    } else if (n == 1) {
        put_line(&text, &node[0], 1, 0, 0, NULL, nm, info);
    } else {
        uint64_t top = total_ns(&node[0].call);
        size_t   most = 0;                           /* the line with the largest OWN; the first of them */
        for (size_t i = 1; i < n; i++)
            if (own_ns(&node[i]) > own_ns(&node[most])) most = i;

        /* The last call seen on each level: the parent of a call is the last one a level above it. */
        size_t level[MAX_LEVELS + 1];
        int    known[MAX_LEVELS + 1] = { 0 };

        for (size_t i = 0; i < n; i++) {
            const struct ms_call *c = &node[i].call;
            int depth = i == 0 ? 0 : c->depth < 1 ? 1 : c->depth > MAX_LEVELS ? MAX_LEVELS : c->depth;

            /* A link is a guess when the tracker said so at the call's start,
             * or when another thread answered the call it was made inside. */
            int marked = i > 0 && c->guess;
            if (i > 0 && known[depth - 1] && node[level[depth - 1]].call.id == c->parent_id &&
                node[level[depth - 1]].call.handed)
                marked = 1;
            level[depth] = i;
            known[depth] = 1;

            unsigned long long share = top > 0 ? (unsigned long long)((own_ns(&node[i]) * 100 + top / 2) / top) : 0;
            char tail[32];
            snprintf(tail, sizeof(tail), "%3llu%%%s", share, i == most ? " <" : "");
            put_line(&text, &node[i], i == 0, depth, marked, tail, nm, info);
        }
    }
    if (buf_ok(&text)) fwrite(text.p, 1, text.len, out);
    /* No flush here: the caller flushes once per batch of events. */
}
