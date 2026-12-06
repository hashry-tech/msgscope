/*
 * Tests for the names of message types and error numbers. The numbers
 * checked here were seen in real traces.
 *
 * Runs on any machine, from the top of the repo: make host-test
 */
#include "t.h"
#include "../src/msgnames.h"

static void test_type_names(void)
{
    CHECK_STR(msg_type_name(0x101, 0), "_IO_READ");
    CHECK_STR(msg_type_name(0x102, 0), "_IO_WRITE");
    CHECK_STR(msg_type_name(0x106, 0), "_IO_DEVCTL");
    CHECK_STR(msg_type_name(0x113, 0), "_IO_MSG");
    CHECK_STR(msg_type_name(0x116, 0), "_IO_CLOSE");
    CHECK_STR(msg_type_name(0x000, 0), "_SYS_CONF");
    CHECK_STR(msg_type_name(0x010, 0), "_PROC_SPAWN");
    CHECK_STR(msg_type_name(0x040, 0), "_MEM_MAP");
    CHECK_STR(msg_type_name(0x041, 0), "_MEM_CTRL");
    CHECK_STR(msg_type_name(0x070, 0), "_PATH_RESOLVE");

    /* the lines view's names: lower case, no _IO_, no leading _ */
    CHECK_STR(msg_type_short(0x101, 0), "read");
    CHECK_STR(msg_type_short(0x102, 0), "write");
    CHECK_STR(msg_type_short(0x116, 0), "close");
    CHECK_STR(msg_type_short(0x040, 0), "mem_map");
    CHECK_STR(msg_type_short(0x010, 0), "proc_spawn");

    /* the subtype only counts for a connect */
    CHECK_STR(msg_type_name(0x101, 2), "_IO_READ");
    CHECK_STR(msg_type_short(0x101, 2), "read");
}

static void test_connect_subtypes(void)   /* edge case: an _IO_CONNECT message is named by its subtype */
{
    CHECK_STR(msg_type_name(0x100, 2), "_IO_CONNECT_OPEN");
    CHECK_STR(msg_type_short(0x100, 2), "open");
    CHECK_STR(msg_type_short(0x100, 3), "unlink");
    CHECK_STR(msg_type_short(0x100, 4), "rename");
    CHECK_STR(msg_type_short(0x100, 0), "combine");
    CHECK_STR(msg_type_name(0x100, 1), "_IO_CONNECT_COMBINE_CLOSE");
    CHECK_STR(msg_type_short(0x100, 9), "mount");

    /* a subtype nobody knows: still a connect */
    CHECK_STR(msg_type_name(0x100, 77), "_IO_CONNECT");
    CHECK_STR(msg_type_short(0x100, 77), "connect");
}

static void test_errno_names(void)
{
    CHECK_STR(msg_errno_name(0), "EOK");
    CHECK_STR(msg_errno_name(2), "ENOENT");
    CHECK_STR(msg_errno_name(3), "ESRCH");
    CHECK_STR(msg_errno_name(4), "EINTR");
    CHECK_STR(msg_errno_name(9), "EBADF");
    CHECK_STR(msg_errno_name(13), "EACCES");
    CHECK_STR(msg_errno_name(89), "ENOSYS");
    CHECK_STR(msg_errno_name(260), "ETIMEDOUT");      /* QNX's number, not Linux's 110 */
}

static void test_unknown_numbers_have_no_name(void)
{
    CHECK(msg_type_name(0x200, 0) == NULL);           /* the demo's own type: past _IO_MAX */
    CHECK(msg_type_short(0x200, 0) == NULL);
    CHECK(msg_type_name(0x1ff, 0) == NULL);           /* inside the _IO_ range, but not given out */
    CHECK(msg_type_name(0xffff, 0) == NULL);
    CHECK(msg_type_short(0xffff, 0) == NULL);
    CHECK(msg_errno_name(999) == NULL);
    CHECK(msg_errno_name(-1) == NULL);
}

int main(void)
{
    RUN(test_type_names);
    RUN(test_connect_subtypes);
    RUN(test_errno_names);
    RUN(test_unknown_numbers_have_no_name);
    return T_DONE("test_names");
}
