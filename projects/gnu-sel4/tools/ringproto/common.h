/* ring prototype: adaptive polling between a client (core 0) and a server (core 1) */
#include <stdint.h>
#include <microkit.h>
struct ring {
    volatile uint64_t req; char p1[56];
    volatile uint64_t resp; char p2[56];
    volatile uint64_t awake; char p3[56];      /* 0: asleep (the initial state), notify it */
    volatile uint64_t spin_cyc;                /* how long it spins after the last request */
    volatile uint64_t wakes;
    volatile uint64_t notify_back;             /* same core: notify the client when done */
};
static inline uint64_t tsc(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
static inline void cpu_relax(void) { __asm__ volatile("pause"); }
static inline void mfence(void) { __asm__ volatile("mfence" ::: "memory"); }
static void put_u64(uint64_t v) { char b[24]; int i = 23; b[i] = 0; do { b[--i] = '0' + v % 10; v /= 10; } while (v); microkit_dbg_puts(b + i); }
