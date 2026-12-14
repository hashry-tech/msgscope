/* view_table: the live table. See view.h. */
#include "view.h"
#include "fmt.h"

#include <stdlib.h>

void view_table_draw(FILE *out, const struct view_table *v, int max_rows, int ansi)
{
    if (max_rows < 0) max_rows = 0;
    struct stats_row *row = max_rows > 0 ? malloc((size_t)max_rows * sizeof(*row)) : NULL;
    size_t rows = stats_rows(v->stats, v->tracker, v->names, v->filter, row, row != NULL ? (size_t)max_rows : 0);
    const struct ms_counts *cnt = tracker_counts(v->tracker);

    if (ansi) fputs("\x1b[H\x1b[J", out);                 /* cursor home, clear the screen */

    /* the top line: what is traced, the totals, and "now" on the trace clock */
    char pairs[24], calls[24], lost[24], partial[24], clock[24];
    fmt_count(pairs, sizeof(pairs), rows);
    fmt_count(calls, sizeof(calls), stats_calls(v->stats));
    fmt_count(lost, sizeof(lost), cnt->lost);
    fmt_count(partial, sizeof(partial), cnt->partial);
    fmt_tod(clock, sizeof(clock), v->info, tracker_now(v->tracker), 0);
    if (v->info != NULL) fprintf(out, "msgscope  QNX %s %s  ", v->info->release, v->info->machine);
    else                 fprintf(out, "msgscope  waiting for the trace  ");
    fprintf(out, "pairs %s  calls %s  lost %s  partial %s  %s\n", pairs, calls, lost, partial, clock);

    /* While a deadlock is on: one line that names its calls, and for how long nothing has moved. */
    if (v->deadlock != NULL) {
        struct dl_event ev[VIEW_TABLE_ALARMS];
        size_t on = deadlock_current(v->deadlock, ev, VIEW_TABLE_ALARMS, tracker_now(v->tracker));
        for (size_t i = 0; i < on && i < VIEW_TABLE_ALARMS; i++) {
            char path[400], line[480];
            unsigned long long tenths = (ev[i].lasted_ns + 50000000ULL) / 100000000ULL;
            view_alarm_path(path, sizeof(path), &ev[i], v->names);
            int len = snprintf(line, sizeof(line), "DEADLOCK  %s  (%llu.%llus)", path, tenths / 10, tenths % 10);
            if (len >= (int)sizeof(line)) len = (int)sizeof(line) - 1;
            if (v->width > 0 && len > v->width) len = v->width;         /* a narrow screen: cut, never wrapped */
            fprintf(out, "%.*s\n", len, line);
        }
    }

    fprintf(out, "%-19s  %-19s  %8s  %8s  %8s  %9s  %s\n",
            "CLIENT", "SERVER", "CALLS", "AVG", "MAX", "UNBLOCKED", "BLOCKED NOW");

    size_t shown = rows < (size_t)max_rows ? rows : (size_t)max_rows;
    if (row == NULL) shown = 0;
    for (size_t i = 0; i < shown; i++) {
        char n[24], avg[16] = "-", max[16] = "-", unb[24], blocked[40] = "-";
        fmt_count(n, sizeof(n), row[i].calls);
        fmt_count(unb, sizeof(unb), row[i].unblocked);
        if (row[i].calls > 0) {
            fmt_dur(avg, sizeof(avg), row[i].total_ns / row[i].calls);
            fmt_dur(max, sizeof(max), row[i].max_ns);
        }
        if (row[i].blocked > 0) {                          /* how many are open, and for how long the oldest */
            char age[16];
            fmt_dur(age, sizeof(age), row[i].oldest_ns);
            snprintf(blocked, sizeof(blocked), "%u (%s)", row[i].blocked, age);
        }
        fprintf(out, "%-19.19s  %-19.19s  %8s  %8s  %8s  %9s  %s\n",
                row[i].client, row[i].server, n, avg, max, unb, blocked);
    }
    if (rows > shown) {
        char more[24];
        fmt_count(more, sizeof(more), rows - shown);
        fprintf(out, "... and %s more\n", more);
    }
    fflush(out);
    free(row);
}
