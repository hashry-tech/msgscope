/* Shared by demo_server, demo_relay and demo_client. */
#ifndef MSGSCOPE_DEMO_H
#define MSGSCOPE_DEMO_H

#include <stdint.h>
#include <sys/iomsg.h>

#define DEMO_NAME        "msgscope_demo"     /* demo_server */
#define DEMO_RELAY_NAME  "msgscope_relay"    /* demo_relay */
#define DEMO_MSG_TYPE    (_IO_MAX + 1)   /* above the system message types */

struct demo_msg {
    uint16_t type;      /* DEMO_MSG_TYPE */
    uint16_t subtype;   /* not used */
    uint32_t seq;       /* call number, echoed in the reply */
};

struct demo_reply {
    uint32_t seq;
};

#endif
