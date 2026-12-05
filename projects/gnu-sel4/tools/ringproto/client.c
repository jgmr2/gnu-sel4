#include "common.h"
uintptr_t ring_vaddr;
#define CH_SERVER 0
static uint64_t seq;
static uint64_t hz;                              /* TSC cycles per microsecond, measured */
static inline void request(struct ring *r)
{
    r->req = ++seq;
    mfence();
    if (!r->awake) { r->awake = 1; microkit_notify(CH_SERVER); }
    while (r->resp != seq) cpu_relax();
}
static void pause_cyc(uint64_t c) { uint64_t t = tsc(); while (tsc() - t < c) cpu_relax(); }
void init(void)
{
    struct ring *r = (struct ring *)ring_vaddr;
    hz = 1896;                                   /* this host's TSC MHz (measured in the guest earlier) */
    static const uint64_t spins_us[] = { 0, 20, 200, 2000 };
    static const uint64_t gaps_us[] = { 0, 5, 50, 500 };
    for (unsigned s = 0; s < 4; s++) {
        r->spin_cyc = spins_us[s] * hz;
        for (unsigned g = 0; g < 4; g++) {
            int n = gaps_us[g] >= 500 ? 400 : 2000;
            uint64_t w0 = r->wakes, sum = 0, worst = 0;
            for (int i = 0; i < n; i++) {
                pause_cyc(gaps_us[g] * hz);
                uint64_t t = tsc(); request(r); t = tsc() - t;
                sum += t; if (t > worst) worst = t;
            }
            microkit_dbg_puts("ADAPT spin_us "); put_u64(spins_us[s]);
            microkit_dbg_puts(" gap_us "); put_u64(gaps_us[g]);
            microkit_dbg_puts(" avg_cyc "); put_u64(sum / n);
            microkit_dbg_puts(" worst_cyc "); put_u64(worst);
            microkit_dbg_puts(" wakes "); put_u64(r->wakes - w0); microkit_dbg_puts("\n");
        }
    }
    microkit_dbg_puts("RING-END\n");
}
void notified(microkit_channel ch) { (void)ch; }
