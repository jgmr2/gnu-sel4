#include "common.h"
uintptr_t ring_vaddr;
/* Woken (or at start): serve the ring while requests keep coming, spin spin_cyc after the last one,
 * then sleep. Lost wake-ups: awake is cleared first, then the ring is checked once more. */
static void serve(void)
{
    struct ring *r = (struct ring *)ring_vaddr;
    for (;;) {
        uint64_t last = tsc();
        do {                                     /* at least once: what is pending, even with no spin */
            uint64_t q = r->req;
            if (q != r->resp) { r->resp = q; last = tsc(); }
            else cpu_relax();
        } while (tsc() - last < r->spin_cyc);
        r->awake = 0;
        mfence();
        if (r->req == r->resp) {                /* nothing came in: sleep (Microkit waits) */
            if (r->notify_back) microkit_notify(0);
            return;
        }
        r->awake = 1;                           /* something did: keep serving */
    }
}
void init(void) { microkit_dbg_puts("server: core 1\n"); }
void notified(microkit_channel ch) { (void)ch; ((struct ring *)ring_vaddr)->wakes++; serve(); }
