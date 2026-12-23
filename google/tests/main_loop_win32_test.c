/*
 * Unit tests for the socket polling of the Windows main loop
 * (os_host_main_loop_wait() in util/main-loop.c).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/main-loop.h"
#include "qemu/sockets.h"

/* More than FD_SETSIZE (64), and than the 128 of an earlier fixed array */
#define MANY_SOCKETS 200

/* What a poll notifier like net/slirp.c asks for and gets back */
static GPollFD entries[MANY_SOCKETS];
static int num_entries;

static void poll_notify(Notifier *notifier, void *data)
{
    MainLoopPoll *poll = data;
    int i;

    if (poll->state == MAIN_LOOP_POLL_FILL) {
        for (i = 0; i < num_entries; i++) {
            entries[i].revents = 0;
        }
        g_array_append_vals(poll->pollfds, entries, num_entries);
        poll->timeout = MIN(poll->timeout, 50);
    } else {
        for (i = 0; i < num_entries; i++) {
            entries[i] = g_array_index(poll->pollfds, GPollFD, i);
        }
    }
}

static Notifier poll_notifier = { .notify = poll_notify };

/* Adds an entry for @fd.  slirp passes SOCKETs, not C runtime descriptors. */
static void add_entry(int fd, int events)
{
    g_assert_cmpint(num_entries, <, MANY_SOCKETS);
    entries[num_entries].fd = _get_osfhandle(fd);
    entries[num_entries].events = events;
    num_entries++;
}

/* Returns a non-blocking socket bound to a free loopback port. */
static int bound_socket(int type, struct sockaddr_in *addr)
{
    socklen_t len = sizeof(*addr);
    int fd = qemu_socket(AF_INET, type, 0);

    g_assert_cmpint(fd, >=, 0);
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    g_assert_cmpint(bind(fd, (struct sockaddr *)addr, len), ==, 0);
    g_assert_cmpint(getsockname(fd, (struct sockaddr *)addr, &len), ==, 0);
    g_assert_true(qemu_set_blocking(fd, false, &error_abort));
    return fd;
}

static void send_byte(int fd, const struct sockaddr_in *addr)
{
    g_assert_cmpint(sendto(fd, "x", 1, 0, (const struct sockaddr *)addr,
                           sizeof(*addr)), ==, 1);
}

/* Runs the main loop until entry @i has events, for at most 10 seconds. */
static void wait_for_entry(int i)
{
    int64_t end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

    do {
        main_loop_wait(false);
    } while (!entries[i].revents && g_get_monotonic_time() < end);
}

static void test_many_sockets(void)
{
    struct sockaddr_in addr[MANY_SOCKETS];
    int fd[MANY_SOCKETS];
    int i;

    num_entries = 0;
    for (i = 0; i < MANY_SOCKETS; i++) {
        fd[i] = bound_socket(SOCK_DGRAM, &addr[i]);
        add_entry(fd[i], G_IO_IN | G_IO_HUP | G_IO_ERR);
    }

    /* Only the last one has data */
    send_byte(fd[0], &addr[MANY_SOCKETS - 1]);
    wait_for_entry(MANY_SOCKETS - 1);
    for (i = 0; i < MANY_SOCKETS; i++) {
        g_assert_cmpint(entries[i].revents, ==,
                        i == MANY_SOCKETS - 1 ? G_IO_IN : 0);
    }

    for (i = 0; i < MANY_SOCKETS; i++) {
        close(fd[i]);
    }
}

static void test_refused_connect(void)
{
    struct sockaddr_in addr;
    int fd;

    /* Nobody listens on this port any more */
    close(bound_socket(SOCK_STREAM, &addr));

    num_entries = 0;
    fd = qemu_socket(AF_INET, SOCK_STREAM, 0);
    g_assert_cmpint(fd, >=, 0);
    g_assert_true(qemu_set_blocking(fd, false, &error_abort));
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof(addr)), <, 0);

    /* The events that slirp asks for while it connects */
    add_entry(fd, G_IO_OUT | G_IO_ERR);
    wait_for_entry(0);
    g_assert_cmpint(entries[0].revents & G_IO_ERR, ==, G_IO_ERR);
    close(fd);
}

static void test_closed_socket(void)
{
    struct sockaddr_in addr;
    int fd = bound_socket(SOCK_DGRAM, &addr);

    /* An entry that is no socket must not hide the others */
    num_entries = 0;
    add_entry(fd, G_IO_IN);
    add_entry(fd, G_IO_IN);
    entries[0].fd = -1;

    send_byte(fd, &addr);
    wait_for_entry(1);
    g_assert_cmpint(entries[0].revents, ==, 0);
    g_assert_cmpint(entries[1].revents, ==, G_IO_IN);
    close(fd);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    socket_init();
    qemu_init_main_loop(&error_abort);
    main_loop_poll_add_notifier(&poll_notifier);

    g_test_add_func("/main-loop-win32/many-sockets", test_many_sockets);
    g_test_add_func("/main-loop-win32/refused-connect", test_refused_connect);
    g_test_add_func("/main-loop-win32/closed-socket", test_closed_socket);
    return g_test_run();
}
