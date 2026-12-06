/* ktrace: see ktrace.h. */
#include "ktrace.h"

#include <errno.h>

#ifdef __QNXNTO__

#include <stddef.h>
#include <sys/kercalls.h>
#include <sys/neutrino.h>
#include <sys/trace.h>

int ktrace_send_events_on(void)
{
    static const struct { unsigned cls, ev; } want[] = {
        { _NTO_TRACE_KERCALLENTER, __KER_MSG_SENDV },
        { _NTO_TRACE_KERCALLEXIT,  __KER_MSG_SENDV },
        { _NTO_TRACE_KERCALLENTER, __KER_MSG_SENDVNC },
        { _NTO_TRACE_KERCALLEXIT,  __KER_MSG_SENDVNC },
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        if (TraceEvent(_NTO_TRACE_ADDEVENT, want[i].cls, want[i].ev) == -1) return -1;
        /* wide: the entry then holds 12 bytes of the message, not 4 */
        if (TraceEvent(_NTO_TRACE_SETEVENTWIDE, want[i].cls, want[i].ev) == -1) return -1;
    }
    return 0;
}

#else

int ktrace_send_events_on(void)
{
    errno = ENOSYS;                      /* not QNX: there is no kernel trace to ask */
    return -1;
}

#endif
