/* Burst mode (docs/roadmap.md, "Rings"): no dedicated core. The client queues K requests, wakes
 * the server once if it sleeps, and waits for all K; the server drains them, spins spin_cyc, and
 * sleeps. SAMECORE: the server shares core 0 (it preempts the client on the notification and
 * notifies it back); otherwise it is on core 1 and its core is free while it sleeps. */
#include "common.h"
uintptr_t ring_vaddr;
#define CH_SERVER 0
#define INPUT_CAP 1
void init(void)
{
    struct ring *r = (struct ring *)ring_vaddr;
    static const uint64_t ks[] = { 1, 4, 16, 64 };
#ifdef SAMECORE
    r->spin_cyc = 0; r->notify_back = 1;
    const char *where = "same_core";
#else
    r->spin_cyc = 2 * 1896;                       /* 2 us */
    const char *where = "other_core";
#endif
    for (unsigned k = 0; k < 4; k++) {
        uint64_t K = ks[k], bursts = 20000 / K, w0 = r->wakes, t = 0;
        for (uint64_t b = 0; b < bursts; b++) {
            uint64_t t0 = tsc(), target = r->req + K;
            r->req = target;                      /* K requests queued (a counter stands for the slots) */
            mfence();
            if (!r->awake) { r->awake = 1; microkit_notify(CH_SERVER); }
#ifdef SAMECORE
            seL4_Word badge;
            while (r->resp != target) seL4_Wait(INPUT_CAP, &badge);
            seL4_Poll(INPUT_CAP, &badge);         /* a reply notification left pending, if any */
#else
            while (r->resp != target) cpu_relax();
#endif
            t += tsc() - t0;                      /* the burst's time, not the gap's */
            for (int i = 0; i < 2000; i++) cpu_relax();   /* a gap: the server falls asleep */
        }
        microkit_dbg_puts("BURST "); microkit_dbg_puts(where);
        microkit_dbg_puts(" K "); put_u64(K);
        microkit_dbg_puts(" cyc_per_request "); put_u64(t / (bursts * K));
        microkit_dbg_puts(" wakes_per_burst_x100 "); put_u64((r->wakes - w0) * 100 / bursts);
        microkit_dbg_puts("\n");
    }
    microkit_dbg_puts("RING-END\n");
}
void notified(microkit_channel ch) { (void)ch; }
