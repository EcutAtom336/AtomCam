#pragma once
#include <stdint.h>
#include <string.h>

/* CP owns this rolling history in shared SRAM. AP learns its address once
 * via the otherwise unused virtual mailbox UART1 (not the physical UART). */
#define LOG_MAILBOX MB_CHNL_UART1
#if CONFIG_CACHE_ENABLE
#error "AtomCam log ring requires the BK7258 non-cacheable shared SRAM mapping"
#endif

typedef struct {
    uint32_t reserved, published;
    uint8_t bytes[8192];
} log_ring_t;

/* One serialized writer (CP shell). Announce the overwrite before touching
 * the bytes so a racing reader can discard its copy without blocking UART. */
static inline void log_ring_append(log_ring_t *ring, const uint8_t *src, uint32_t len)
{
    const uint32_t size = sizeof(ring->bytes);
    uint32_t end = __atomic_load_n(&ring->published, __ATOMIC_RELAXED) + len;
    if (len > size) {
        src += len - size;
        len = size;
    }
    uint32_t start = (end - len) % size;
    uint32_t first = len < size - start ? len : size - start;
    __atomic_store_n(&ring->reserved, end, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(ring->bytes + start, src, first);
    memcpy(ring->bytes, src + first, len - first);
    __atomic_store_n(&ring->published, end, __ATOMIC_RELEASE);
}

/* AP advances the cursor only after USB accepts the transfer. When behind,
 * skip overwritten history, not new output. Unsigned offsets wrap together. */
static inline uint32_t log_ring_peek(const log_ring_t *ring, uint32_t *cursor,
                                     uint8_t *dst, uint32_t limit)
{
    const uint32_t size = sizeof(ring->bytes);
    uint32_t end = __atomic_load_n(&ring->published, __ATOMIC_ACQUIRE);
    if (end - *cursor > size) *cursor = end - size;
    uint32_t len = end - *cursor;
    if (len > limit) len = limit;
    uint32_t start = *cursor % size;
    if (len > size - start) len = size - start;
    memcpy(dst, ring->bytes + start, len);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&ring->reserved, __ATOMIC_RELAXED) - *cursor > size) return 0;
    return len;
}
