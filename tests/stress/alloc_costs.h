// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of alloc_costs.goose: what a queue node's malloc and free
   are made of on each board, each timed n times. A queue node holding a
   16-byte value is 32 bytes: a 16-byte header, then the value. Frees here
   are the C library's, written (free)(p): in a program built with the
   queue node cache (mg_qnode.h), plain free(p) is the cache's. */
#include <stdint.h>
#include <stdlib.h>
#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define AC_BOARD 1
#else
#include "FreeRTOS.h"
#include "task.h"
#include <reent.h>
void __malloc_lock(struct _reent *r);    /* mg_h7.c */
void __malloc_unlock(struct _reent *r);
#define AC_BOARD 2
#endif

static volatile uintptr_t ac_sink;
static void *ac_ptrs[500];
static int32_t ac_board(void) { return AC_BOARD; }

static void ac_loop(int64_t n) {
    for (int64_t i = 0; i < n; i++) ac_sink += (uintptr_t)i;
}
/* malloc then free, one block at a time. */
static void ac_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) { void *p = malloc(32); ac_sink += (uintptr_t)p; (free)(p); }
}
/* 500 mallocs, as a burst of qputs makes them, then 500 frees, as the
   qgets do: which takes the time. */
static void ac_burst_malloc(void) {
    for (int i = 0; i < 500; i++) ac_ptrs[i] = malloc(32);
}
static void ac_burst_free(void) {
    for (int i = 0; i < 500; i++) (free)(ac_ptrs[i]);
}

/* A free list of 32-byte blocks: what a node cache would do instead, one
   pop and one push per message, under the board's cheapest lock. */
typedef struct ac_blk { struct ac_blk *next; char rest[28]; } ac_blk;
static ac_blk ac_pool[64], *ac_free_list;
static void ac_pool_init(void) {
    ac_free_list = NULL;
    for (int i = 0; i < 64; i++) { ac_pool[i].next = ac_free_list; ac_free_list = &ac_pool[i]; }
}

/* A cache that needs no lock to take from: frees push onto a shared list
   with a compare-and-swap; a taker swaps the whole shared list out into
   its own when its own is empty, so a pop that finds blocks in its own
   list touches nothing shared. (Push-only CAS and take-all swaps have no
   ABA problem.) One taker here, as one thread runs the loop. */
static ac_blk *volatile ac_shared;
static ac_blk *ac_mine;
static int ac_cas_ptr(ac_blk *volatile *p, ac_blk *old, ac_blk *new_);
static ac_blk *ac_swap_ptr(ac_blk *volatile *p, ac_blk *new_);
static void ac_stack_init(void) {
    ac_mine = NULL;
    ac_shared = NULL;
    for (int i = 0; i < 64; i++) { ac_pool[i].next = ac_mine; ac_mine = &ac_pool[i]; }
}
static void ac_stack_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        if (!ac_mine) ac_mine = ac_swap_ptr(&ac_shared, NULL);
        ac_blk *b = ac_mine; ac_mine = b->next;
        ac_sink += (uintptr_t)b;
        ac_blk *h;
        do { h = ac_shared; b->next = h; } while (!ac_cas_ptr(&ac_shared, h, b));
    }
}
static volatile uint32_t ac_word;

/* The queue node cache's own alloc and free (mg_qnode.c), where the build
   has it: as a message's node goes, a free pushes it on the shared list
   and the next alloc takes that list back. */
#if __has_include("mg_qnode.h")
#include "mg_qnode.h"
static int32_t ac_has_qnode(void) { return 1; }
static void ac_qnode_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        void *p = mg_qnode_alloc(32);
        ac_sink += (uintptr_t)p;
        mg_qnode_free(p);
    }
}
#else
static int32_t ac_has_qnode(void) { return 0; }
static void ac_qnode_pair(int64_t n) { (void)n; }
#endif

#if AC_BOARD == 1
#include "multi_heap.h"
#include "esp_cpu.h"
static portMUX_TYPE ac_mux = portMUX_INITIALIZER_UNLOCKED;
static int ac_cas_ptr(ac_blk *volatile *p, ac_blk *old, ac_blk *new_) {
    __asm__ __volatile__("memw" ::: "memory");
    int ok = esp_cpu_compare_and_set((volatile uint32_t *)p, (uint32_t)old, (uint32_t)new_);
    __asm__ __volatile__("memw" ::: "memory");
    return ok;
}
static ac_blk *ac_swap_ptr(ac_blk *volatile *p, ac_blk *new_) {
    ac_blk *h;
    do { h = *p; } while (!ac_cas_ptr(p, h, new_));
    return h;
}
/* One compare-and-swap that succeeds, then one back: as mg_sync's mutex. */
static void ac_cas_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        (void)ac_cas_ptr((ac_blk *volatile *)&ac_word, NULL, (ac_blk *)1);
        (void)ac_cas_ptr((ac_blk *volatile *)&ac_word, (ac_blk *)1, NULL);
    }
}
/* This core's interrupts masked and unmasked: no spinlock. */
static void ac_mask_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        UBaseType_t s = portSET_INTERRUPT_MASK_FROM_ISR();
        portCLEAR_INTERRUPT_MASK_FROM_ISR(s);
    }
}
/* TLSF and its lock alone: a heap of our own, without heap_caps' search. */
static uint8_t ac_heap_mem[8192] __attribute__((aligned(8)));
static multi_heap_handle_t ac_heap;
static void ac_mh_pair(int64_t n) {
    if (!ac_heap) ac_heap = multi_heap_register(ac_heap_mem, sizeof ac_heap_mem);
    for (int64_t i = 0; i < n; i++) {
        void *p = multi_heap_malloc(ac_heap, 32);
        ac_sink += (uintptr_t)p;
        multi_heap_free(ac_heap, p);
    }
}
/* heap_caps_malloc for internal RAM, as malloc ends up asking for a small block. */
static void ac_caps_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        void *p = heap_caps_malloc(32, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        ac_sink += (uintptr_t)p;
        heap_caps_free(p);
    }
}
static void ac_lock_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) { portENTER_CRITICAL(&ac_mux); portEXIT_CRITICAL(&ac_mux); }
}
static void ac_list_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        portENTER_CRITICAL(&ac_mux);
        ac_blk *b = ac_free_list; ac_free_list = b->next;
        portEXIT_CRITICAL(&ac_mux);
        ac_sink += (uintptr_t)b;
        portENTER_CRITICAL(&ac_mux);
        b->next = ac_free_list; ac_free_list = b;
        portEXIT_CRITICAL(&ac_mux);
    }
}
/* How many heaps malloc may try for a small internal block, and how big. */
static int64_t ac_internal_free(void) { return (int64_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
static int64_t ac_internal_largest(void) { return (int64_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
#else
static int ac_cas_ptr(ac_blk *volatile *p, ac_blk *old, ac_blk *new_) {
    return __atomic_compare_exchange_n(p, &old, new_, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static ac_blk *ac_swap_ptr(ac_blk *volatile *p, ac_blk *new_) {
    return __atomic_exchange_n(p, new_, __ATOMIC_SEQ_CST);
}
static void ac_cas_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        (void)ac_cas_ptr((ac_blk *volatile *)&ac_word, NULL, (ac_blk *)1);
        (void)ac_cas_ptr((ac_blk *volatile *)&ac_word, (ac_blk *)1, NULL);
    }
}
/* Interrupts off and on: what a critical section is on one core. */
static void ac_mask_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        UBaseType_t s = portSET_INTERRUPT_MASK_FROM_ISR();
        portCLEAR_INTERRUPT_MASK_FROM_ISR(s);
    }
}
static void ac_mh_pair(int64_t n) { (void)n; }
static void ac_caps_pair(int64_t n) { (void)n; }
/* newlib-nano's own lock around malloc and free: the port suspends the scheduler. */
static void ac_lock_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) { __malloc_lock(_REENT); __malloc_unlock(_REENT); }
}
static void ac_list_pair(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        taskENTER_CRITICAL();
        ac_blk *b = ac_free_list; ac_free_list = b->next;
        taskEXIT_CRITICAL();
        ac_sink += (uintptr_t)b;
        taskENTER_CRITICAL();
        b->next = ac_free_list; ac_free_list = b;
        taskEXIT_CRITICAL();
    }
}
static int64_t ac_internal_free(void) { return 0; }
static int64_t ac_internal_largest(void) { return 0; }
#endif
