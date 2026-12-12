#pragma once

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#ifndef TVSTREAM_RING_WIDTH
#define TVSTREAM_RING_WIDTH 1920
#define TVSTREAM_RING_HEIGHT 1080
#endif

enum {
    RING_WIDTH = TVSTREAM_RING_WIDTH, RING_HEIGHT = TVSTREAM_RING_HEIGHT, RING_SLOTS = 3,
    RING_BYTES = RING_WIDTH * RING_HEIGHT * 3 / 2,
    RING_FREE = 0, RING_WRITING, RING_READY, RING_READING,
    RING_MAGIC = 0x54565358,
};

struct frame_slot {
    uint32_t state;
    uint32_t sequence;
    uint64_t capture_us;
    uint8_t data[RING_BYTES];
};

struct frame_ring {
    uint32_t magic, sequence, wake, replaced, dropped, stopped;
    struct frame_slot slots[RING_SLOTS];
};

#ifdef __cplusplus
#define RING_STATIC_ASSERT static_assert
#else
#define RING_STATIC_ASSERT _Static_assert
#endif
RING_STATIC_ASSERT(offsetof(struct frame_ring, slots) == 24, "32/64-bit shared ABI");
RING_STATIC_ASSERT(offsetof(struct frame_slot, data) == 16, "32/64-bit shared ABI");
RING_STATIC_ASSERT(sizeof(struct frame_slot) == RING_BYTES + 16, "32/64-bit shared ABI");
#undef RING_STATIC_ASSERT

static inline uint64_t ring_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static inline uint32_t ring_load(const uint32_t *value)
{
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}

static inline void ring_store(uint32_t *value, uint32_t data)
{
    __atomic_store_n(value, data, __ATOMIC_RELEASE);
}

static inline int ring_claim(struct frame_slot *slot, uint32_t from, uint32_t to)
{
    return __atomic_compare_exchange_n(&slot->state, &from, to, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
