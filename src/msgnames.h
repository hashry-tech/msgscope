/*
 * msgnames: QNX's names for message types and error numbers.
 *
 * The first 16 bits of a QNX message are its type, by convention. Resource
 * managers and the process manager use fixed numbers, named in the QNX
 * headers. The table is src/msgnames_gen.h, made from those headers by
 * tools/gen_names.py. Plain C, no QNX header.
 */
#ifndef MSGSCOPE_MSGNAMES_H
#define MSGSCOPE_MSGNAMES_H

/* The name in the QNX header: "_IO_READ". For _IO_CONNECT the subtype picks
 * the name: "_IO_CONNECT_OPEN". NULL for a type with no name. */
const char *msg_type_name(unsigned type, unsigned sub);

/* The same, as the lines view shows it: "read", "open", "mem_map". */
const char *msg_type_short(unsigned type, unsigned sub);

/* "ETIMEDOUT" for 260. NULL for a number with no name. */
const char *msg_errno_name(int err);

#endif
