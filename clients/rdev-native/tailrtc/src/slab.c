#include "tailrtc_internal.h"

#include <string.h>

void tailrtc_slab_init(tailrtc_slab_t *slab)
{
    if (!slab) {
        return;
    }
    atomic_init(&slab->head, 0u);
    atomic_init(&slab->tail, 0u);
    atomic_init(&slab->drops, 0u);
}

uint8_t *tailrtc_slab_acquire_write(tailrtc_slab_t *slab, uint32_t *out_idx)
{
    uint32_t head = atomic_load_explicit(&slab->head, memory_order_relaxed);
    uint32_t tail = atomic_load_explicit(&slab->tail, memory_order_acquire);
    if ((head - tail) >= TAILRTC_SLAB_SLOTS) {
        atomic_fetch_add_explicit(&slab->drops, 1u, memory_order_relaxed);
        return NULL;
    }
    *out_idx = head;
    return slab->slots[head & TAILRTC_SLAB_MASK].data;
}

void tailrtc_slab_commit_write_ex(tailrtc_slab_t *slab,
                                  uint32_t idx,
                                  uint16_t len,
                                  uint8_t hdr_len,
                                  uint8_t twcc_offset,
                                  uint64_t enqueue_ms)
{
    tailrtc_slab_slot_t *slot = &slab->slots[idx & TAILRTC_SLAB_MASK];
    slot->len = len;
    slot->hdr_len = hdr_len;
    slot->twcc_offset = twcc_offset;
    slot->enqueue_ms = enqueue_ms;
    atomic_store_explicit(&slab->head, idx + 1u, memory_order_release);
}

void tailrtc_slab_commit_write(tailrtc_slab_t *slab, uint32_t idx, uint16_t len, uint64_t enqueue_ms)
{
    tailrtc_slab_commit_write_ex(slab, idx, len, 0u, 0u, enqueue_ms);
}

tailrtc_slab_slot_t *tailrtc_slab_peek_slot(tailrtc_slab_t *slab, uint32_t *out_idx)
{
    uint32_t tail = atomic_load_explicit(&slab->tail, memory_order_relaxed);
    uint32_t head = atomic_load_explicit(&slab->head, memory_order_acquire);
    if (tail == head) {
        return NULL;
    }
    *out_idx = tail;
    return &slab->slots[tail & TAILRTC_SLAB_MASK];
}

const uint8_t *tailrtc_slab_peek_read(tailrtc_slab_t *slab, uint32_t *out_idx, uint16_t *out_len, uint64_t *out_enqueue_ms)
{
    tailrtc_slab_slot_t *slot = tailrtc_slab_peek_slot(slab, out_idx);
    if (!slot) {
        return NULL;
    }
    *out_len = slot->len;
    if (out_enqueue_ms) {
        *out_enqueue_ms = slot->enqueue_ms;
    }
    return slot->data;
}

void tailrtc_slab_release_read(tailrtc_slab_t *slab, uint32_t idx)
{
    atomic_store_explicit(&slab->tail, idx + 1u, memory_order_release);
}

uint32_t tailrtc_slab_used(const tailrtc_slab_t *slab)
{
    uint32_t head = atomic_load_explicit(&slab->head, memory_order_acquire);
    uint32_t tail = atomic_load_explicit(&slab->tail, memory_order_acquire);
    return head - tail;
}
