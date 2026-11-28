/*
 * Win32 coroutine initialization code
 *
 * Copyright (c) 2011 Kevin Wolf <kwolf@redhat.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "qemu/osdep.h"
#include "qemu-common.h"
#include "qemu/coroutine_int.h"
#include "qemu/thread_local.h"

typedef struct
{
    Coroutine base;

    LPVOID fiber;
    CoroutineAction action;
} CoroutineWin32;

QEMU_THREAD_LOCAL_DECLARE(CoroutineWin32, leader);
QEMU_THREAD_LOCAL_DECLARE(Coroutine*, current);

/* This function is marked noinline to prevent GCC from inlining it
 * into coroutine_trampoline(). If we allow it to do that then it
 * hoists the code to get the address of the TLS variable "current"
 * out of the while() loop. This is an invalid transformation because
 * the SwitchToFiber() call may be called when running thread A but
 * return in thread B, and so we might be in a different thread
 * context each time round the loop.
 */
CoroutineAction __attribute__((noinline))
qemu_coroutine_switch(Coroutine *from_, Coroutine *to_,
                      CoroutineAction action)
{
    CoroutineWin32 *from = DO_UPCAST(CoroutineWin32, base, from_);
    CoroutineWin32 *to = DO_UPCAST(CoroutineWin32, base, to_);

    QEMU_THREAD_LOCAL_SET(current, to_);

    to->action = action;
    SwitchToFiber(to->fiber);
    return from->action;
}

static void CALLBACK coroutine_trampoline(void *co_)
{
    Coroutine *co = co_;

    while (true) {
        co->entry(co->entry_arg);
        qemu_coroutine_switch(co, co->caller, COROUTINE_TERMINATE);
    }
}

/*
 * The first argument of CreateFiber() is the size the stack is *committed*
 * with, not the size it may grow to: CreateFiber(1 MiB) commits the whole
 * 1 MiB up front, with no room left for a guard page, for every coroutine,
 * and pooled coroutines are never freed. Reserve the address space instead
 * and commit only the top of it; the stack then grows page by page through
 * its guard page, like a thread stack.
 *
 * The reservation is COROUTINE_STACK_SIZE plus one 64 KiB allocation unit:
 * the guard page and the pages Windows holds back for stack overflow
 * handling come out of the extra part, so a coroutine can still use at least
 * COROUTINE_STACK_SIZE bytes of stack, as before.
 */
#define COROUTINE_STACK_COMMIT  (64 * 1024)
#define COROUTINE_STACK_RESERVE (COROUTINE_STACK_SIZE + 64 * 1024)

Coroutine *qemu_coroutine_new(void)
{
    CoroutineWin32 *co;

    co = g_malloc0(sizeof(*co));
    co->fiber = CreateFiberEx(COROUTINE_STACK_COMMIT, COROUTINE_STACK_RESERVE,
                              0, coroutine_trampoline, &co->base);
    return &co->base;
}

void qemu_coroutine_delete(Coroutine *co_)
{
    CoroutineWin32 *co = DO_UPCAST(CoroutineWin32, base, co_);

    DeleteFiber(co->fiber);
    g_free(co);
}

Coroutine *qemu_coroutine_self(void)
{
    Coroutine* res = QEMU_THREAD_LOCAL_GET(current);
    if (!res) {
        CoroutineWin32* pleader = QEMU_THREAD_LOCAL_GET_PTR(leader);
        res = &pleader->base;
        QEMU_THREAD_LOCAL_SET(current, res);
        pleader->fiber = ConvertThreadToFiber(NULL);
    }
    return res;
}

bool qemu_in_coroutine(void)
{
    Coroutine* res = QEMU_THREAD_LOCAL_GET(current);
    return res && res->caller;
}
