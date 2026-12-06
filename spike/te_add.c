/*
 * te_add: test helper. Asks the kernel to also log the entry and exit of
 * MsgSend, and nothing else of the kernel-call class, while a tracelogger
 * that was started with -F1 (no kernel calls) is running.
 *
 *   te_add            add the four events, in wide mode
 *   te_add --remove   take them out again
 *
 * The entry event holds the first 12 bytes of the message: its type.
 * The exit event holds what MsgSend returned.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/kercalls.h>
#include <sys/neutrino.h>
#include <sys/trace.h>

int main(int argc, char **argv)
{
    int remove = argc > 1 && strcmp(argv[1], "--remove") == 0;
    static const struct { unsigned cls, ev; const char *name; } e[] = {
        { _NTO_TRACE_KERCALLENTER, __KER_MSG_SENDV,   "entry of MsgSendv" },
        { _NTO_TRACE_KERCALLEXIT,  __KER_MSG_SENDV,   "exit of MsgSendv" },
        { _NTO_TRACE_KERCALLENTER, __KER_MSG_SENDVNC, "entry of MsgSendvnc" },
        { _NTO_TRACE_KERCALLEXIT,  __KER_MSG_SENDVNC, "exit of MsgSendvnc" },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof(e) / sizeof(e[0]); i++) {
        errno = 0;
        int rc = TraceEvent(remove ? _NTO_TRACE_DELEVENT : _NTO_TRACE_ADDEVENT, e[i].cls, e[i].ev);
        int e1 = errno, rc2 = 0, e2 = 0;
        if (!remove) { errno = 0; rc2 = TraceEvent(_NTO_TRACE_SETEVENTWIDE, e[i].cls, e[i].ev); e2 = errno; }
        printf("%s %-20s: %d (%s)%s", remove ? "remove" : "add", e[i].name, rc, rc == 0 ? "ok" : strerror(e1), remove ? "\n" : "");
        if (!remove) printf(", wide: %d (%s)\n", rc2, rc2 == 0 ? "ok" : strerror(e2));
        if (rc != 0 || rc2 != 0) bad = 1;
    }
    return bad;
}
