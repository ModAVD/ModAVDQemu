/* Copyright 2026 Ji Mao Cai. SPDX-License-Identifier: MIT */
#ifndef PS2_KEYMAP_H
#define PS2_KEYMAP_H

/* Pending host mappings only. The guest-visible PS/2 FIFO stays unchanged. */
#define PS2_KEYMAP_CAPACITY 64

typedef struct PS2KeymapEvent {
    QKeyCode code;
    bool down;
} PS2KeymapEvent;

typedef struct PS2KeymapQueue {
    PS2KeymapEvent events[PS2_KEYMAP_CAPACITY];
    unsigned first, count, reserved;
    bool held[Q_KEY_CODE__MAX];
} PS2KeymapQueue;

static inline void ps2_keymap_push(PS2KeymapQueue *q, QKeyCode code,
                                   bool down, bool running)
{
    unsigned tail;

    if (code <= Q_KEY_CODE_UNMAPPED || code >= Q_KEY_CODE__MAX ||
        q->held[code] == down) {
        return;
    }
    if (down) {
        /* Refuse a whole press on overflow. Every accepted make reserves
         * a break, even after it has left this queue. */
        if (!running || q->count + q->reserved + 2 > PS2_KEYMAP_CAPACITY) {
            return;
        }
        q->reserved++;
    } else {
        q->reserved--;
    }
    q->held[code] = down;
    tail = (q->first + q->count) % PS2_KEYMAP_CAPACITY;
    q->events[tail].code = code;
    q->events[tail].down = down;
    q->count++;
}

static inline bool ps2_keymap_pop(PS2KeymapQueue *q, bool running,
                                  int free_bytes, PS2KeymapEvent *event)
{
    /* Allow a complete ordinary scan code, including E0 and F0 prefixes.
     * The mapping allowlist excludes special sequences (Pause, Print). */
    if (!running || !q->count || free_bytes < 3) {
        return false;
    }
    *event = q->events[q->first];
    q->first = (q->first + 1) % PS2_KEYMAP_CAPACITY;
    q->count--;
    return true;
}

#endif
