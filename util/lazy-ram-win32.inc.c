/*
 * Lazily committed guest RAM for Windows hosts (prototype, default off,
 * ModAVD/ModAVD#254). Included by oslib-win32.c; a separate file so that a
 * standalone harness can compile exactly this code against a few shims.
 *
 * One range (the machine's RAM) is reserved without commit charge; 2 MiB
 * pieces are committed on first touch. lazy_ram.committed has one bit per
 * piece: set means the whole piece is known to be committed. Committing is
 * idempotent and keeps the contents, so a clear bit is always safe; a set bit
 * is only cleared by a decommit, under the lock, before the pages go away.
 *
 * When the host refuses to commit (commit limit reached, page file still
 * growing) nobody waits while holding lazy_ram.lock, so a decommit of
 * reported free pages (mode 2) always gets through:
 *
 *  - A guest access (qemu_win32_lazy_ram_fault) makes one attempt. On a
 *    refusal it sleeps LAZY_RAM_GUEST_RETRY_MS without any lock and returns
 *    LAZY_RAM_FAULT_NO_MEMORY; the vCPU goes back to its event loop and runs
 *    the same instruction again. The vCPU thread keeps serving its queued
 *    work that way (the hang detector's probe, pause, shutdown).
 *
 *  - A host access (qemu_win32_lazy_ram_ensure, the exception handler)
 *    cannot return without the memory, and the caller often holds the big
 *    QEMU lock, which the free page report handler needs. It first gives up
 *    the emergency reserve (commit charge held for exactly this), and only
 *    if that is not enough it waits, retrying every LAZY_RAM_HOST_RETRY_MS;
 *    the wait notifier (the emulator's hang detector) is told for as long
 *    as it does, and guest accesses stand back so the host side is served
 *    first. There is no limit: a thread that has waited LAZY_RAM_LONG_WAIT_MS
 *    and twice that in one shortage says so in the log, and goes on waiting.
 *
 * Every wait leaves "MAS: lazy RAM: waiting for host memory" in the log, a
 * "still waiting" line every 5 s, and "host memory is back" at the end: once
 * nothing has been refused for LAZY_RAM_QUIET_MS, at the next commit, host
 * access to lazy RAM, decommit, refusal or statistics poll, whichever comes
 * first. The statistics line ("N of M MiB committed") follows every change of
 * LAZY_RAM_LOG_STEP either way at once, the end of every wait, and any other
 * change within LAZY_RAM_STATS_MS plus one poll (a timer, so that the last
 * change shows even when nothing happens after it); and once at exit, when
 * the machine teardown frees the RAM (lazy_ram_release()), or from atexit()
 * if the process exits without freeing it. A killed process has no such line.
 */
#define LAZY_RAM_PIECE          ((size_t)2 << 20)
#define LAZY_RAM_MIN_SIZE       ((size_t)512 << 20)
#define LAZY_RAM_SPARE          ((size_t)32 << 20)
#define LAZY_RAM_GUEST_RETRY_MS 20
#define LAZY_RAM_HOST_RETRY_MS  50
#define LAZY_RAM_LOG_EVERY_MS   5000
#define LAZY_RAM_QUIET_MS       1000
#define LAZY_RAM_LOG_STEP       ((uint64_t)512 << 20)
#define LAZY_RAM_STATS_MS       60000
#define LAZY_RAM_LONG_WAIT_MS   30000
#define LAZY_RAM_EXCEPTION_GIVE_UP 16

/* The clock of every decision here; the harness moves it forward. */
#ifndef LAZY_RAM_NOW
#define LAZY_RAM_NOW() GetTickCount64()
#endif

/* How often the statistics timer looks; the harness makes it shorter. */
static DWORD lazy_ram_poll_ms = 10000;

static struct {
    int mode;
    uint8_t *base;
    size_t size;
    unsigned long *committed;
    CRITICAL_SECTION lock;
    DWORD no_ensure_thread;     /* see qemu_win32_lazy_ram_ensure_suspend() */
    bool all;                   /* see qemu_win32_lazy_ram_commit_all() */
    void (*wait_notifier)(int waiting);
    void (*describe_thread)(char *buf, size_t len);
    volatile LONG host_waiters; /* host side threads waiting for memory */
    HANDLE stats_timer;
    /* under the lock */
    void *spare;                /* emergency reserve, committed, never used */
    uint64_t committed_bytes, logged_bytes, decommitted_bytes;
    uint64_t by_guest, by_host, by_exception;
    /* refused commits: one wait runs from the first refusal to "is back" */
    uint64_t refusals, waits, waited_ms, spare_used;
    uint64_t wait_start, wait_last_refusal, wait_last_log, wait_refusals;
    uint64_t stats_tick;
    bool stats_dirty;           /* something to log since the last line */
    /* rehearsal of a refused commit, see lazy_ram_test_refuses_locked() */
    uint64_t test_limit, test_ms, test_since;
    bool test_host;             /* ",host": see lazy_ram_test_host_locked() */
    DWORD test_thread;
} lazy_ram;

/*
 * How long this host side thread has waited in the current shortage: from
 * its first wait until it has gone LAZY_RAM_QUIET_MS without one, across
 * the pieces of one call and across calls.
 */
static __thread struct {
    uint64_t ms_before;         /* earlier waits in this shortage */
    uint64_t start, last_end;   /* of the current wait, of the last one */
    int warned;
} lazy_ram_my_wait;

/* The exception handler's last address on this thread. */
static __thread struct {
    uintptr_t page;
    uint64_t last;
    unsigned n;
} lazy_ram_my_exception;

void qemu_win32_lazy_ram_set_mode(int mode)
{
    lazy_ram.mode = mode;
}

void qemu_win32_lazy_ram_set_wait_notifier(void (*notifier)(int waiting))
{
    lazy_ram.wait_notifier = notifier;
}

void qemu_win32_lazy_ram_set_thread_describer(void (*describe)(char *buf,
                                                                size_t len))
{
    lazy_ram.describe_thread = describe;
}

/* "thread 1234 (vCPU 2, holding the big QEMU lock)" */
static void lazy_ram_describe_thread(char *buf, size_t len)
{
    char what[128] = "";

    if (lazy_ram.describe_thread) {
        lazy_ram.describe_thread(what, sizeof(what));
    }
    snprintf(buf, len, "thread %lu%s%s%s", GetCurrentThreadId(),
             what[0] ? " (" : "", what, what[0] ? ")" : "");
}

static inline bool lazy_ram_has(const void *p)
{
    return lazy_ram.base && (const uint8_t *)p >= lazy_ram.base &&
           (const uint8_t *)p < lazy_ram.base + lazy_ram.size;
}

static inline size_t lazy_ram_piece_len(size_t i)
{
    return MIN(LAZY_RAM_PIECE, lazy_ram.size - i * LAZY_RAM_PIECE);
}

/* Lock held. The charge is not touched until a host access needs it. */
static void lazy_ram_spare_arm_locked(void)
{
    if (!lazy_ram.spare) {
        lazy_ram.spare = VirtualAlloc(NULL, LAZY_RAM_SPARE,
                                      MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    }
}

/*
 * Lock held. The statistics line: always if @force; otherwise only when
 * something changed since the last one and either the total moved by
 * LAZY_RAM_LOG_STEP either way or the last line is LAZY_RAM_STATS_MS old.
 * A wait that is going on is counted in with what it has waited so far.
 * Without @force and outside a wait it also re-arms the emergency reserve.
 * @prefix: "" or "at exit: ".
 */
static void lazy_ram_stats_locked(uint64_t now, bool force, const char *prefix)
{
    uint64_t c = lazy_ram.committed_bytes, l = lazy_ram.logged_bytes;
    uint64_t waited = lazy_ram.waited_ms;

    if (!force && (!lazy_ram.stats_dirty ||
                   (c < l + LAZY_RAM_LOG_STEP && c + LAZY_RAM_LOG_STEP > l &&
                    now - lazy_ram.stats_tick < LAZY_RAM_STATS_MS))) {
        return;
    }
    lazy_ram.stats_dirty = false;
    lazy_ram.stats_tick = now;
    lazy_ram.logged_bytes = c;
    if (lazy_ram.wait_start) {
        waited += lazy_ram.wait_last_refusal - lazy_ram.wait_start;
    } else if (!force) {
        /*
         * Not in the middle of a wait: that would take 32 MiB from it. (At
         * the end of a wait lazy_ram_wait_over_locked() decides.)
         */
        lazy_ram_spare_arm_locked();
    }
    info_report("MAS: lazy RAM: %s%" PRIu64 " of %zu MiB committed "
                "(pieces by guest %" PRIu64 ", host %" PRIu64
                ", exception %" PRIu64 "; given back %" PRIu64
                " MiB in total; waits %" PRIu64 ", %" PRIu64
                " ms, %" PRIu64 " refused attempts, reserve used %"
                PRIu64 " times%s)", prefix,
                c >> 20, lazy_ram.size >> 20,
                lazy_ram.by_guest, lazy_ram.by_host,
                lazy_ram.by_exception, lazy_ram.decommitted_bytes >> 20,
                lazy_ram.waits, waited, lazy_ram.refusals,
                lazy_ram.spare_used,
                lazy_ram.wait_start ? "; waiting now" : "");
}

/*
 * ANDROID_EMU_LAZY_RAM_TEST_REFUSE: "<MiB>,<seconds>" or
 * "<MiB>,<seconds>,host". False: not valid, the rehearsal stays off.
 */
static bool lazy_ram_parse_test(const char *s, unsigned *mib, unsigned *sec,
                                bool *host)
{
    char kind[8] = "";
    int n;

    *host = false;
    if (!s) {
        return false;
    }
    n = sscanf(s, "%u,%u,%7s", mib, sec, kind);
    if (n < 2 || *mib < 64 || !*sec) {
        return false;
    }
    if (n == 3) {
        if (strcmp(kind, "host")) {
            return false;
        }
        *host = true;
    }
    return true;
}

/*
 * Lock held. A rehearsal of the refused commit for a device, without starving
 * the rest of the process the way a real commit limit (a job object) would:
 * ANDROID_EMU_LAZY_RAM_TEST_REFUSE=<MiB>,<seconds> refuses to commit beyond
 * <MiB> of lazy RAM for <seconds>, counted from the first refusal, and never
 * again after that. Everything else (back off, wait, notifier, log lines,
 * relief by a decommit) is the real code.
 */
static bool lazy_ram_test_refuses_locked(size_t len)
{
    uint64_t now;

    if (lazy_ram.committed_bytes + len <= lazy_ram.test_limit) {
        return false;
    }
    now = LAZY_RAM_NOW();
    if (!lazy_ram.test_since) {
        lazy_ram.test_since = now;
    }
    if (now - lazy_ram.test_since < lazy_ram.test_ms) {
        return true;
    }
    lazy_ram.test_limit = 0;
    info_report("MAS: lazy RAM: TEST: the simulated commit limit is lifted");
    return false;
}

/*
 * Lock held. The host side rehearsal, ...,<seconds>,host: the guest commits
 * as usual; once it has taken lazy RAM past <MiB>, the first host side thread
 * that asks for lazy RAM (any piece, committed or not) is refused for
 * <seconds>, so that it waits the way a host side toucher does in a real
 * shortage (holding whatever lock it holds). Other threads are not refused.
 */
static bool lazy_ram_test_host_locked(void)
{
    DWORD me = GetCurrentThreadId();

    if (!lazy_ram.test_host || !lazy_ram.test_limit) {
        return false;
    }
    if (!lazy_ram.test_thread) {
        char who[192];

        if (lazy_ram.committed_bytes <= lazy_ram.test_limit) {
            return false;
        }
        lazy_ram.test_thread = me;
        lazy_ram_describe_thread(who, sizeof(who));
        info_report("MAS: lazy RAM: TEST: refusing host memory to %s for %"
                    PRIu64 " s", who, lazy_ram.test_ms / 1000);
    } else if (lazy_ram.test_thread != me) {
        return false;
    }
    return lazy_ram_test_refuses_locked(0);
}

/* Without the lock: a hint for the fast path of qemu_win32_lazy_ram_ensure. */
static inline bool lazy_ram_test_host_armed(void)
{
    return lazy_ram.test_host && lazy_ram.test_limit &&
           lazy_ram.committed_bytes > lazy_ram.test_limit &&
           (!lazy_ram.test_thread ||
            lazy_ram.test_thread == GetCurrentThreadId());
}

static void lazy_ram_wait_over_locked(uint64_t now, bool arm_spare);

/* Lock held. A commit was refused for piece @i. */
static void lazy_ram_refused_locked(size_t i, DWORD err, const char *who)
{
    uint64_t now = LAZY_RAM_NOW();

    lazy_ram.refusals++;
    lazy_ram.stats_dirty = true;
    /*
     * A refusal after LAZY_RAM_QUIET_MS without one is a new shortage: end
     * the last wait first, so that its numbers stay its own and this one gets
     * a "waiting" line of its own. The reserve is not taken back right now.
     */
    lazy_ram_wait_over_locked(now, false);
    if (!lazy_ram.wait_start) {
        lazy_ram.wait_start = now;
        lazy_ram.wait_last_log = now;
        lazy_ram.wait_refusals = 0;
        lazy_ram.waits++;
        error_report("MAS: lazy RAM: waiting for host memory: cannot commit "
                     "%zu KiB at RAM offset %zu MiB for the %s (error %lu); "
                     "%" PRIu64 " of %zu MiB committed",
                     lazy_ram_piece_len(i) >> 10,
                     (i * LAZY_RAM_PIECE) >> 20, who, (unsigned long)err,
                     lazy_ram.committed_bytes >> 20, lazy_ram.size >> 20);
    } else if (now - lazy_ram.wait_last_log >= LAZY_RAM_LOG_EVERY_MS) {
        lazy_ram.wait_last_log = now;
        error_report("MAS: lazy RAM: still waiting for host memory after %"
                     PRIu64 " s (%" PRIu64 " refused attempts, the last one "
                     "for the %s, error %lu)",
                     (now - lazy_ram.wait_start) / 1000,
                     lazy_ram.wait_refusals + 1, who, (unsigned long)err);
    }
    lazy_ram.wait_refusals++;
    lazy_ram.wait_last_refusal = now;
}

/*
 * Lock held. Ends the current wait, if there is one and nothing has been
 * refused for LAZY_RAM_QUIET_MS as of @now: several vCPUs fail and succeed
 * in turns while memory trickles in, and that should read as one wait in the
 * log. The statistics line follows at once, with this wait counted in.
 * @arm_spare: commit the emergency reserve again.
 */
static void lazy_ram_wait_over_locked(uint64_t now, bool arm_spare)
{
    uint64_t waited = lazy_ram.wait_last_refusal - lazy_ram.wait_start;

    if (!lazy_ram.wait_start ||
        now - lazy_ram.wait_last_refusal < LAZY_RAM_QUIET_MS) {
        return;
    }
    lazy_ram.waited_ms += waited;
    lazy_ram.wait_start = 0;
    if (arm_spare) {
        lazy_ram_spare_arm_locked();
    }
    info_report("MAS: lazy RAM: host memory is back: waited %" PRIu64
                " ms, %" PRIu64 " refused attempts; %" PRIu64
                " of %zu MiB committed, emergency reserve %s",
                waited, lazy_ram.wait_refusals,
                lazy_ram.committed_bytes >> 20, lazy_ram.size >> 20,
                lazy_ram.spare ? "held" : "not available");
    lazy_ram.stats_dirty = true;
    lazy_ram_stats_locked(now, true, "");
}

/*
 * One attempt to commit piece @i, with the lock held. Never waits. False:
 * the host refused, the piece is as it was.
 */
static bool lazy_ram_try_commit_locked(size_t i, uint64_t *counter,
                                       const char *who)
{
    uint8_t *start = lazy_ram.base + i * LAZY_RAM_PIECE;
    size_t len = lazy_ram_piece_len(i);

    if (unlikely(lazy_ram.test_limit) && !lazy_ram.test_host &&
        !test_bit(i, lazy_ram.committed) &&
        lazy_ram_test_refuses_locked(len)) {
        lazy_ram_refused_locked(i, ERROR_COMMITMENT_LIMIT,
                                "TEST (simulated limit)");
        return false;
    }
    if (!VirtualAlloc(start, len, MEM_COMMIT, PAGE_READWRITE)) {
        lazy_ram_refused_locked(i, GetLastError(), who);
        return false;
    }
    if (!test_bit(i, lazy_ram.committed)) {
        set_bit(i, lazy_ram.committed);
        lazy_ram.committed_bytes += len;
    }
    (*counter)++;
    lazy_ram.stats_dirty = true;
    if (unlikely(lazy_ram.wait_start)) {
        lazy_ram_wait_over_locked(LAZY_RAM_NOW(), true);
    }
    lazy_ram_stats_locked(LAZY_RAM_NOW(), false, "");
    return true;
}

int qemu_win32_lazy_ram_fault(void *hva, bool force)
{
    size_t i;
    int ret;

    if (!lazy_ram_has(hva)) {
        return LAZY_RAM_FAULT_NOT_OURS;
    }
    i = ((uint8_t *)hva - lazy_ram.base) / LAZY_RAM_PIECE;
    if (i == 0) {
        /* Committed for good, see lazy_ram_alloc(): not a lazy fault. */
        return LAZY_RAM_FAULT_NOT_OURS;
    }
    if (unlikely(lazy_ram.host_waiters)) {
        /* What the host frees next goes to the threads that cannot return. */
        Sleep(LAZY_RAM_GUEST_RETRY_MS);
        return LAZY_RAM_FAULT_NO_MEMORY;
    }
    EnterCriticalSection(&lazy_ram.lock);
    if (test_bit(i, lazy_ram.committed) && !force) {
        /*
         * Another vCPU, or the host side, committed the piece between this
         * processor's exit and now. The access only has to run again; it
         * must not be emulated as MMIO.
         */
        ret = LAZY_RAM_FAULT_ALREADY;
    } else if (lazy_ram_try_commit_locked(i, &lazy_ram.by_guest, "guest")) {
        ret = LAZY_RAM_FAULT_COMMITTED;
    } else {
        ret = LAZY_RAM_FAULT_NO_MEMORY;
    }
    LeaveCriticalSection(&lazy_ram.lock);
    if (ret == LAZY_RAM_FAULT_NO_MEMORY) {
        Sleep(LAZY_RAM_GUEST_RETRY_MS);
    }
    return ret;
}

/*
 * Without the lock: this host side thread is still waiting for piece @i.
 * Review P2-1 asked for a limit; what to do at one (stop, pause the guest)
 * is not decided, so for now a thread that has waited LAZY_RAM_LONG_WAIT_MS,
 * and twice that, in one shortage only says so.
 */
static void lazy_ram_host_waited(size_t i, const char *who)
{
    uint64_t ms = lazy_ram_my_wait.ms_before +
                  (LAZY_RAM_NOW() - lazy_ram_my_wait.start);

    while (lazy_ram_my_wait.warned < 2 &&
           ms >= (uint64_t)LAZY_RAM_LONG_WAIT_MS *
                 (lazy_ram_my_wait.warned + 1)) {
        char me[192];

        lazy_ram_my_wait.warned++;
        lazy_ram_describe_thread(me, sizeof(me));
        error_report("MAS: lazy RAM: LONG WAIT: %s has waited %" PRIu64
                     " s in all for host memory (for the %s, RAM offset %zu "
                     "MiB) and cannot go on without it; the hang detector is "
                     "paused meanwhile. Nothing is stopped: it goes on when "
                     "the host can commit memory again",
                     me, ms / 1000, who,
                     (i * LAZY_RAM_PIECE) >> 20);
    }
}

/*
 * Commits piece @i for a host side toucher, which cannot go on without it.
 * Called without the lock; returns once the piece is committed. @trust_bit:
 * a set bit is enough (false for the exception handler, which got here
 * because the page was not there).
 */
static void lazy_ram_commit_for_host(size_t i, uint64_t *counter,
                                     const char *who, bool trust_bit)
{
    bool waiting = false;

    for (;;) {
        bool ok;

        EnterCriticalSection(&lazy_ram.lock);
        if (unlikely(lazy_ram.test_host) && lazy_ram_test_host_locked()) {
            lazy_ram_refused_locked(i, ERROR_COMMITMENT_LIMIT,
                                    "host (TEST, simulated limit)");
            ok = false;
        } else {
            ok = (trust_bit && test_bit(i, lazy_ram.committed)) ||
                 lazy_ram_try_commit_locked(i, counter, who);
        }
        if (!ok && lazy_ram.spare && !lazy_ram.test_limit) {
            /* Hand the reserve's commit charge back and take it at once. */
            VirtualFree(lazy_ram.spare, 0, MEM_RELEASE);
            lazy_ram.spare = NULL;
            lazy_ram.spare_used++;
            error_report("MAS: lazy RAM: released the %zu MiB emergency "
                         "reserve for the %s",
                         (size_t)(LAZY_RAM_SPARE >> 20), who);
            ok = lazy_ram_try_commit_locked(i, counter, who);
        }
        LeaveCriticalSection(&lazy_ram.lock);
        if (ok) {
            break;
        }
        if (!waiting) {
            waiting = true;
            lazy_ram_my_wait.start = LAZY_RAM_NOW();
            if (lazy_ram_my_wait.start - lazy_ram_my_wait.last_end >=
                LAZY_RAM_QUIET_MS) {
                /* A new shortage for this thread. */
                lazy_ram_my_wait.ms_before = 0;
                lazy_ram_my_wait.warned = 0;
            }
            InterlockedIncrement(&lazy_ram.host_waiters);
            if (lazy_ram.wait_notifier) {
                lazy_ram.wait_notifier(1);
            }
        }
        Sleep(LAZY_RAM_HOST_RETRY_MS);
        lazy_ram_host_waited(i, who);
    }
    if (waiting) {
        lazy_ram_my_wait.last_end = LAZY_RAM_NOW();
        lazy_ram_my_wait.ms_before += lazy_ram_my_wait.last_end -
                                      lazy_ram_my_wait.start;
        InterlockedDecrement(&lazy_ram.host_waiters);
        if (lazy_ram.wait_notifier) {
            lazy_ram.wait_notifier(0);
        }
    }
}

/*
 * Called without the lock. Ends a wait that is over although nothing is
 * committed any more (mode 1 once the guest's working set is in), so that
 * "is back" is logged and the reserve re-armed about LAZY_RAM_QUIET_MS after
 * the last refusal, not only at the next commit. The unlocked reads are only
 * a hint, checked again under the lock.
 */
static void lazy_ram_wait_poll(void)
{
    if (likely(!lazy_ram.wait_start) ||
        LAZY_RAM_NOW() - lazy_ram.wait_last_refusal < LAZY_RAM_QUIET_MS) {
        return;
    }
    EnterCriticalSection(&lazy_ram.lock);
    lazy_ram_wait_over_locked(LAZY_RAM_NOW(), true);
    LeaveCriticalSection(&lazy_ram.lock);
}

void qemu_win32_lazy_ram_ensure(void *addr, size_t len)
{
    size_t first, last, i;

    if (!len || !lazy_ram_has(addr)) {
        return;
    }
    if (unlikely(lazy_ram.no_ensure_thread) &&
        lazy_ram.no_ensure_thread == GetCurrentThreadId()) {
        return;
    }
    lazy_ram_wait_poll();
    first = ((uint8_t *)addr - lazy_ram.base) / LAZY_RAM_PIECE;
    last = (MIN((size_t)((uint8_t *)addr - lazy_ram.base) + len,
                lazy_ram.size) - 1) / LAZY_RAM_PIECE;
    for (i = first; i <= last; i++) {
        if (likely(test_bit(i, lazy_ram.committed)) &&
            likely(!lazy_ram_test_host_armed())) {
            continue;
        }
        lazy_ram_commit_for_host(i, &lazy_ram.by_host, "host", true);
    }
}

void qemu_win32_lazy_ram_commit_all(const char *why)
{
    if (!lazy_ram.base || lazy_ram.all) {
        return;
    }
    lazy_ram.all = true;
    info_report("MAS: lazy RAM: committing all %zu MiB of guest RAM for %s; "
                "from here on it stays committed%s", lazy_ram.size >> 20, why,
                lazy_ram.mode >= 2 ? " and free page reports only discard" :
                "");
    if (lazy_ram.mode > 1) {
        /* Callers hold the big QEMU lock, like the free page report queue. */
        lazy_ram.mode = 1;
    }
    qemu_win32_lazy_ram_ensure(lazy_ram.base, lazy_ram.size);
}

void qemu_win32_lazy_ram_ensure_suspend(void)
{
    lazy_ram.no_ensure_thread = GetCurrentThreadId();
}

void qemu_win32_lazy_ram_ensure_resume(void)
{
    lazy_ram.no_ensure_thread = 0;
}

int qemu_win32_lazy_ram_discard(void *addr, size_t len)
{
    size_t first, last, i;
    uint64_t now;
    int ret = 0;

    if (!len || !lazy_ram_has(addr) ||
        !lazy_ram_has((uint8_t *)addr + len - 1)) {
        return -ENOTSUP;
    }
    first = ((uint8_t *)addr - lazy_ram.base) / LAZY_RAM_PIECE;
    last = ((uint8_t *)addr + len - 1 - lazy_ram.base) / LAZY_RAM_PIECE;
    if (first == 0) {
        return 0;       /* the first piece stays committed, see below */
    }
    if (lazy_ram.mode < 2) {
        /*
         * Pieces are only ever committed whole in this mode, so a clear bit
         * means reserved: nothing to give back, and DiscardVirtualMemory
         * would refuse the range.
         */
        for (i = first; i <= last; i++) {
            uint8_t *from = MAX((uint8_t *)addr,
                                lazy_ram.base + i * LAZY_RAM_PIECE);
            uint8_t *to = MIN((uint8_t *)addr + len,
                              lazy_ram.base + (i + 1) * LAZY_RAM_PIECE);

            if (test_bit(i, lazy_ram.committed) &&
                qemu_win32_discard_memory(from, to - from)) {
                ret = -EINVAL;
            }
        }
        return ret;
    }
    /* Nobody sleeps with this lock held, so this never waits for memory. */
    EnterCriticalSection(&lazy_ram.lock);
    for (i = first; i <= last; i++) {
        if (test_bit(i, lazy_ram.committed)) {
            size_t piece = lazy_ram_piece_len(i);

            /* Counted by the piece: exact when blocks are 2 MiB or more. */
            clear_bit(i, lazy_ram.committed);
            lazy_ram.committed_bytes -= piece;
            lazy_ram.decommitted_bytes += piece;
            lazy_ram.stats_dirty = true;
        }
    }
    /*
     * The guest keeps a reported block isolated until we return it, so
     * nothing touches these pages now. A piece that is only partly inside
     * the range keeps its other pages; its bit is clear, so the next toucher
     * commits the whole piece again (which leaves committed pages alone).
     * Decommitting pages that were never committed is not an error.
     */
    if (!VirtualFree(addr, len, MEM_DECOMMIT)) {
        ret = -EINVAL;
    }
    now = LAZY_RAM_NOW();
    lazy_ram_wait_over_locked(now, true);
    /* The total goes down here too; the line must follow it. */
    lazy_ram_stats_locked(now, false, "");
    LeaveCriticalSection(&lazy_ram.lock);
    return ret;
}

/*
 * Timer (thread pool), every lazy_ram_poll_ms: what changed last shows in
 * the statistics line, and a wait ends, also when nothing happens after it.
 */
static VOID CALLBACK lazy_ram_stats_timer(PVOID arg, BOOLEAN fired)
{
    uint64_t now;

    if (!lazy_ram.base || (!lazy_ram.stats_dirty && !lazy_ram.wait_start)) {
        return;
    }
    EnterCriticalSection(&lazy_ram.lock);
    if (!lazy_ram.base) {       /* freed meanwhile, see lazy_ram_release() */
        LeaveCriticalSection(&lazy_ram.lock);
        return;
    }
    now = LAZY_RAM_NOW();
    lazy_ram_wait_over_locked(now, true);
    lazy_ram_stats_locked(now, false, "");
    LeaveCriticalSection(&lazy_ram.lock);
}

/*
 * The last word at exit if the RAM was never freed (an exit() before the
 * machine teardown). Never blocks: whoever holds the lock may be gone.
 * After lazy_ram_release() there is nothing left to say here.
 */
static void lazy_ram_at_exit(void)
{
    if (!lazy_ram.base || !TryEnterCriticalSection(&lazy_ram.lock)) {
        return;
    }
    lazy_ram_stats_locked(LAZY_RAM_NOW(), true, "at exit: ");
    LeaveCriticalSection(&lazy_ram.lock);
}

/*
 * qemu_anon_ram_free() of @ptr: true if it is the lazy RAM, which is then
 * forgotten (the caller releases the range). On a normal shutdown this is
 * pc_memory_teardown(), called by main_impl() in vl.c after the main loop,
 * with the vCPUs stopped and the log still open; it clears lazy_ram.base, so
 * the atexit() callback that follows has nothing left to log. The last
 * statistics line is written here instead. Runs on the thread that frees the
 * RAM; nobody waits while holding lazy_ram.lock, so taking it is fine.
 */
static bool lazy_ram_release(void *ptr)
{
    if (!ptr || ptr != lazy_ram.base) {
        return false;
    }
    if (lazy_ram.stats_timer) {
        /* No wait for a callback that runs now: it checks the base. */
        DeleteTimerQueueTimer(NULL, lazy_ram.stats_timer, NULL);
        lazy_ram.stats_timer = NULL;
    }
    EnterCriticalSection(&lazy_ram.lock);
    lazy_ram_stats_locked(LAZY_RAM_NOW(), true, "at exit: ");
    lazy_ram.base = NULL;
    LeaveCriticalSection(&lazy_ram.lock);
    return true;
}

/*
 * Review P3-1: an access violation that comes back on the same page right
 * after the commit (somebody made it PAGE_NOACCESS or PAGE_GUARD) would
 * loop for ever. LAZY_RAM_EXCEPTION_GIVE_UP times in a row on one thread,
 * each within a second of the last, and the exception goes on to the crash
 * handler, with a line in the log.
 */
static bool lazy_ram_exception_gives_up(const EXCEPTION_RECORD *rec,
                                        void *where)
{
    uintptr_t page = (uintptr_t)where & ~(uintptr_t)4095;
    static volatile LONG reported;

    if (lazy_ram_my_exception.page != page ||
        LAZY_RAM_NOW() - lazy_ram_my_exception.last >= 1000) {
        lazy_ram_my_exception.page = page;
        lazy_ram_my_exception.n = 1;
        return false;
    }
    if (++lazy_ram_my_exception.n <= LAZY_RAM_EXCEPTION_GIVE_UP) {
        return false;
    }
    lazy_ram_my_exception.page = 0;
    lazy_ram_my_exception.n = 0;
    if (InterlockedIncrement(&reported) <= 10) {
        MEMORY_BASIC_INFORMATION mbi = { 0 };
        char me[192];

        VirtualQuery(where, &mbi, sizeof(mbi));
        lazy_ram_describe_thread(me, sizeof(me));
        error_report("MAS: lazy RAM: access violation at %p (RAM offset %zu "
                     "KiB, %s) keeps coming back after the commit (%u times "
                     "in a row on %s; state 0x%lx, protection 0x%lx): "
                     "handing it to the crash handler", where,
                     (size_t)(((uint8_t *)where - lazy_ram.base) >> 10),
                     rec->ExceptionInformation[0] ? "write" : "read",
                     (unsigned)LAZY_RAM_EXCEPTION_GIVE_UP + 1, me,
                     (unsigned long)mbi.State, (unsigned long)mbi.Protect);
    }
    return true;
}

/*
 * Backstop for host code that reaches guest RAM without going through
 * qemu_ram_ptr_length() / address_space_map(): the access violation on a
 * reserved page commits the piece and the instruction is retried. Kernel
 * mode accesses (ReadFile, recv into guest memory) never get here, they fail
 * with ERROR_NOACCESS; those callers must use the paths above.
 */
static LONG CALLBACK lazy_ram_exception(EXCEPTION_POINTERS *info)
{
    const EXCEPTION_RECORD *rec = info->ExceptionRecord;
    void *where;

    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        rec->NumberParameters < 2) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    where = (void *)rec->ExceptionInformation[1];
    /* 8: an attempt to execute there; committing would not change that. */
    if (rec->ExceptionInformation[0] == 8 || !lazy_ram_has(where)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (lazy_ram_exception_gives_up(rec, where)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    /* Not trusting the bit: commit again, it costs one system call. */
    lazy_ram_commit_for_host(((uint8_t *)where - lazy_ram.base) /
                             LAZY_RAM_PIECE, &lazy_ram.by_exception,
                             "host (exception handler)", false);
    lazy_ram_my_exception.last = LAZY_RAM_NOW();
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void *lazy_ram_alloc(size_t size)
{
    uint8_t *ptr = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_READWRITE);
    uint64_t unused = 0;

    if (!ptr) {
        return NULL;
    }
    /*
     * The first piece is committed for good: the legacy area below 1 MiB has
     * read-only mappings of RAM (shadowed BIOS), and a write there exits
     * without GpaUnmapped just like a touch of a reserved page does. Before
     * anything else knows the range, so a refusal is a plain failure and
     * the caller allocates the old way (and reports the shortage).
     */
    if (!VirtualAlloc(ptr, MIN(LAZY_RAM_PIECE, size), MEM_COMMIT,
                      PAGE_READWRITE)) {
        VirtualFree(ptr, 0, MEM_RELEASE);
        return NULL;
    }
    InitializeCriticalSection(&lazy_ram.lock);
    lazy_ram.committed = bitmap_new(DIV_ROUND_UP(size, LAZY_RAM_PIECE));
    lazy_ram.size = size;
    lazy_ram.base = ptr;
    lazy_ram.stats_tick = LAZY_RAM_NOW();
    EnterCriticalSection(&lazy_ram.lock);
    lazy_ram_try_commit_locked(0, &unused, "first piece");
    lazy_ram_spare_arm_locked();
    LeaveCriticalSection(&lazy_ram.lock);
    {
        const char *test = getenv("ANDROID_EMU_LAZY_RAM_TEST_REFUSE");
        unsigned mib = 0, sec = 0;
        bool host = false;

        if (lazy_ram_parse_test(test, &mib, &sec, &host)) {
            lazy_ram.test_limit = (uint64_t)mib << 20;
            lazy_ram.test_ms = (uint64_t)sec * 1000;
            lazy_ram.test_host = host;
            info_report("MAS: lazy RAM: TEST: %s beyond %u MiB will be "
                        "refused for %u s (ANDROID_EMU_LAZY_RAM_TEST_REFUSE)",
                        host ? "host side accesses once the guest is" :
                        "commits", mib, sec);
        } else if (test) {
            warn_report("MAS: lazy RAM: TEST: ignoring "
                        "ANDROID_EMU_LAZY_RAM_TEST_REFUSE=%s (expected "
                        "<MiB>,<seconds> or <MiB>,<seconds>,host)", test);
        }
    }
    AddVectoredExceptionHandler(1, lazy_ram_exception);
    if (!CreateTimerQueueTimer(&lazy_ram.stats_timer, NULL,
                               lazy_ram_stats_timer, NULL, lazy_ram_poll_ms,
                               lazy_ram_poll_ms, WT_EXECUTEDEFAULT)) {
        lazy_ram.stats_timer = NULL;
        warn_report("MAS: lazy RAM: no statistics timer (error %lu): the "
                    "statistics line may lag", GetLastError());
    }
    atexit(lazy_ram_at_exit);
    info_report("MAS: lazy RAM: reserved %zu MiB at %p, mode %d (commit on "
                "first touch%s), emergency reserve %s", size >> 20, ptr,
                lazy_ram.mode,
                lazy_ram.mode >= 2 ? ", decommit reported free pages" : "",
                lazy_ram.spare ? "held" : "not available");
    return ptr;
}
