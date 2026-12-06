/* msgnames: see msgnames.h. */
#include "msgnames.h"

#include <stddef.h>

#include "msgnames_gen.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

#define IO_CONNECT 0x100u     /* _IO_CONNECT: the one type whose subtype says what the message is for */

/* Finds the row for a type, or for a connect's subtype. Sets *name and *brief; returns 0 when there is none. */
static int lookup(unsigned type, unsigned sub, const char **name, const char **brief)
{
    if (type == IO_CONNECT) {
        for (size_t i = 0; i < COUNT(CONNECT_SUBTYPES); i++) {
            if (CONNECT_SUBTYPES[i].sub == sub) {
                *name = CONNECT_SUBTYPES[i].name;
                *brief = CONNECT_SUBTYPES[i].brief;
                return 1;
            }
        }
        /* a subtype with no name is still a connect: fall through to the type itself */
    }
    for (size_t i = 0; i < COUNT(MSG_TYPES); i++) {
        if (MSG_TYPES[i].type == type) {
            *name = MSG_TYPES[i].name;
            *brief = MSG_TYPES[i].brief;
            return 1;
        }
    }
    return 0;
}

const char *msg_type_name(unsigned type, unsigned sub)
{
    const char *name, *brief;
    return lookup(type, sub, &name, &brief) ? name : NULL;
}

const char *msg_type_short(unsigned type, unsigned sub)
{
    const char *name, *brief;
    return lookup(type, sub, &name, &brief) ? brief : NULL;
}

const char *msg_errno_name(int err)
{
    for (size_t i = 0; i < COUNT(ERRNO_NAMES); i++)
        if (ERRNO_NAMES[i].num == err) return ERRNO_NAMES[i].name;
    return NULL;
}
