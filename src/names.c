/* names: see names.h. A small hash table from pid to process name. */
#include "names.h"

#include <stdlib.h>
#include <string.h>

#define BUCKETS 256

struct node {
    struct node *next;
    int          pid;
    char        *name;
};

struct names {
    struct node *bucket[BUCKETS];
};

static struct node **find_slot(const struct names *n, int pid)
{
    struct node **pp = (struct node **)&n->bucket[(unsigned)pid % BUCKETS];
    while (*pp != NULL && (*pp)->pid != pid)
        pp = &(*pp)->next;
    return pp;
}

struct names *names_new(void)
{
    return calloc(1, sizeof(struct names));
}

void names_free(struct names *n)
{
    if (n == NULL) return;
    for (int b = 0; b < BUCKETS; b++) {
        struct node *x = n->bucket[b];
        while (x != NULL) {
            struct node *next = x->next;
            free(x->name);
            free(x);
            x = next;
        }
    }
    free(n);
}

void names_set(struct names *n, int pid, const char *path)
{
    if (path == NULL) return;
    const char *slash = strrchr(path, '/');
    const char *base = slash != NULL ? slash + 1 : path;

    size_t len = strlen(base);
    char  *copy = malloc(len + 1);
    if (copy == NULL) return;
    memcpy(copy, base, len + 1);

    struct node **pp = find_slot(n, pid);
    if (*pp != NULL) {
        free((*pp)->name);
        (*pp)->name = copy;
        return;
    }
    struct node *x = calloc(1, sizeof(*x));
    if (x == NULL) { free(copy); return; }
    x->pid = pid;
    x->name = copy;
    *pp = x;
}

const char *names_get(const struct names *n, int pid)
{
    struct node *x = *find_slot(n, pid);
    return x != NULL ? x->name : NULL;
}

void names_forget(struct names *n, int pid)
{
    struct node **pp = find_slot(n, pid);
    struct node  *x = *pp;
    if (x == NULL) return;
    *pp = x->next;
    free(x->name);
    free(x);
}

void names_feed(struct names *n, const struct ms_event *ev)
{
    if (ev->type == MS_PROC_NAME) {
        names_set(n, ev->pid, ev->name);
    } else if (ev->type == MS_PROC_GONE) {
        names_forget(n, ev->pid);
    } else if (ev->type == MS_PROC_NEW) {
        /* A new process is a copy of its parent until it runs another
         * program, and that logs a name of its own. Until then it goes by
         * the parent's name: a shell's child is still "sh". */
        const char *parent = names_get(n, ev->tid);
        if (parent != NULL && names_get(n, ev->pid) == NULL) names_set(n, ev->pid, parent);
    }
}
