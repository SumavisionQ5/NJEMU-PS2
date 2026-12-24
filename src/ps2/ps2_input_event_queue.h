#ifndef NJEMU_PS2_INPUT_EVENT_QUEUE_H
#define NJEMU_PS2_INPUT_EVENT_QUEUE_H

#include <stdbool.h>
#include <stdint.h>
#include "common/input_state.h"

/* Game-control buttons and directions. Start/Select are deliberately excluded:
 * two unrelated taps must never be replayed as an in-game menu chord. */
#define PS2_INPUT_EDGE_MASK (PLATFORM_PAD_UP | PLATFORM_PAD_DOWN | \
    PLATFORM_PAD_LEFT | PLATFORM_PAD_RIGHT | PLATFORM_PAD_B1 | \
    PLATFORM_PAD_B2 | PLATFORM_PAD_B3 | PLATFORM_PAD_B4 | \
    PLATFORM_PAD_L | PLATFORM_PAD_R)

/* Every level transition costs one queue entry. 24 entries cover roughly
 * 0.4 s of very fast mashing at 60 fps before the oldest events are dropped. */
#define PS2_INPUT_EVENT_QUEUE_CAPACITY 24u

typedef struct ps2_input_event_queue {
    /* Complete gameplay level after each transition, oldest first. Both press
     * and release transitions are stored: a release that lands between two
     * emulated frames is exactly the event a double-tap dash needs. */
    uint32_t levels[PS2_INPUT_EVENT_QUEUE_CAPACITY];
    uint8_t head;
    uint8_t count;
    uint8_t initialized;
    uint32_t previous;
    uint32_t dropped;
} ps2_input_event_queue_t;

static inline void ps2_input_event_queue_reset(ps2_input_event_queue_t *q)
{
    q->head = 0;
    q->count = 0;
    q->initialized = 0;
    q->previous = 0;
    q->dropped = 0;
}

/* Arming records the current physical level as the baseline. A button already
 * held when gameplay starts is therefore level-triggered, not a new tap. */
static inline void ps2_input_event_queue_arm(ps2_input_event_queue_t *q,
    uint32_t buttons)
{
    ps2_input_event_queue_reset(q);
    q->previous = buttons & PS2_INPUT_EDGE_MASK;
    q->initialized = 1;
}

/* Called only by the high-rate sampler.
 *
 * Both press AND release transitions are queued. An earlier version queued
 * only down-edges and updated the baseline on release; that lost the release
 * whenever it fell after the frame loop had already drained the press, which
 * is the common case for a double-tap dash: the game then saw two consecutive
 * "held" frames with no release in between and never started running.
 *
 * Storing the complete level (rather than only the bits that changed) means a
 * replayed frame automatically keeps whatever direction or button is still
 * physically held at that instant. */
static inline void ps2_input_event_queue_record(ps2_input_event_queue_t *q,
    uint32_t buttons)
{
    uint32_t level = buttons & PS2_INPUT_EDGE_MASK;
    uint8_t tail;

    if (q->initialized && level == q->previous)
        return;

    q->previous = level;
    if (!q->initialized) {
        /* First observation is a baseline, not a transition. */
        q->initialized = 1;
        return;
    }

    if (q->count == PS2_INPUT_EVENT_QUEUE_CAPACITY) {
        q->head = (uint8_t)((q->head + 1u) %
            PS2_INPUT_EVENT_QUEUE_CAPACITY);
        q->count--;
        q->dropped++;
    }
    tail = (uint8_t)((q->head + q->count) %
        PS2_INPUT_EVENT_QUEUE_CAPACITY);
    q->levels[tail] = level;
    q->count++;
}

static inline uint32_t ps2_input_event_queue_pending(
    const ps2_input_event_queue_t *q)
{
    return (uint32_t)q->count;
}

static inline uint32_t ps2_input_event_queue_dropped(
    const ps2_input_event_queue_t *q)
{
    return q->dropped;
}

/* The emulated core samples a level register once per frame, so exactly one
 * transition is replayed per frame. Replaying the stored level verbatim gives
 * the game the same press/release sequence the pad produced, which is what a
 * double-tap dash, a charge move, or a rapid-fire combo needs to register.
 * With an empty queue the real physical level is reported. */
static inline uint32_t ps2_input_event_queue_consume(
    ps2_input_event_queue_t *q, uint32_t current_level)
{
    uint32_t level;

    if (q->count == 0u)
        return current_level & PS2_INPUT_EDGE_MASK;

    level = q->levels[q->head];
    q->head = (uint8_t)((q->head + 1u) % PS2_INPUT_EVENT_QUEUE_CAPACITY);
    q->count--;
    return level;
}

#endif /* NJEMU_PS2_INPUT_EVENT_QUEUE_H */
