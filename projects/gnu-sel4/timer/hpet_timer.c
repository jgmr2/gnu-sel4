/*
 * Copyright 2025, UNSW
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * GNU/seL4's copy of sDDF's TSC + HPET timer driver (drivers/timer/tsc_hpet/timer.c), with one
 * fix for real hardware: a one-shot HPET comparator only interrupts when the counter reaches it,
 * so a deadline written after (or too close to) the counter's current value is never signalled
 * and whoever waits for it waits forever. QEMU fires such deadlines anyway, real chipsets do not
 * (Linux's hpet_clkevt_set_next_event checks the same thing). After programming the comparator
 * we read the counter again and handle the deadline at once if it is not safely ahead.
 *
 * Second change, also from the real laptop: its HPET runs slow while the CPU idles (deadlines came
 * 3-4x late; Linux does not use the HPET there either, "dysfunctional in PC10"). So the TSC is
 * the only clock: deadlines are kept in TSC nanoseconds and the HPET is just an alarm, armed at
 * most ARM_MAX_NS ahead; when it rings, the deadlines are checked against the TSC and the alarm
 * is armed again. A slow HPET then delays a deadline by a few milliseconds at worst, and there
 * are no wake-ups while nothing waits. Without a usable TSC the HPET is the clock, as before.
 *
 * Third: where the HPET almost stops in idle (the laptop), even that alarm does not ring. The
 * earliest deadline is published in timer_next, and timer_ticker (timer/ticker.c), which the
 * kernel runs every millisecond through its MCS budget refills, notifies us when it passes.
 */

#include <stdint.h>
#include <microkit.h>
#include <sddf/util/arch_timestamp_counter.h>
#include <sddf/util/printf.h>
#include <sddf/resources/device.h>
#include <sddf/timer/protocol.h>
#include <sddf/timer/timer_driver.h>
#include <sddf/timer/config.h>
#include <sddf/util/si_units.h>

/* Documents referenced:
 * 1. IA-PC HPET (High Precision Event Timers) Specification
 */

__attribute__((__section__(".device_resources"), retain, used)) device_resources_t device_resources;

/* hpet data structures / memory maps
 * each timer has its own configuration registers:
 *   - Timer n Configuration and Capability Register
 *   - Timer n Comparator Value Register
 *   - Timer n FSB Interrupt Route Register
 * see [1] for more details */
typedef struct __attribute__((packed)) hpet_timer {
    uint64_t config;
    uint64_t comparator;
    uint64_t fsb_irr;
    char padding[8];
} hpet_timer_t;

/* General HPET config bits */
/* 1 if main counter is running and interrupts are enabled */
#define ENABLE_CNF 0
/* 1 if LegacyReplacementRoute is being used */
#define LEG_RT_CNF 1

/* General HPET capability bits */
/* 1 if device is legacy IRQ replacement capable */
#define LEG_RT_CAP 15
/* 1 if main counter is 64-bit capable */
#define COUNT_SIZE_CAP 13

/* HPET timer config register bits */
/* 0 if edge triggered, 1 if level triggered. */
#define TN_INT_TYPE_CNF 1
/* Set to 1 to cause an interrupt when main timer hits comparator for this timer */
#define TN_INT_ENB_CNF 2
/* If this bit is 1 you can write a 1 to it for periodic interrupts,
   or a 0 for non-periodic interrupts */
#define TN_TYPE_CNF 3
/* If this bit is 1, hardware supports periodic mode for this timer */
#define TN_PER_INT_CAP 4
/* 1 = timer is 64 bit, 0 = timer is 32 bit */
#define TN_SIZE_CAP 5
/* Writing 1 to this bit allows software to directly set a periodic timers accumulator */
#define TN_VAL_SET_CNF 6
/* 7 is reserved */
/* Set this bit to force the timer to be a 32-bit timer (only works on a 64-bit timer) */
#define TN_32MODE_CNF 8
/* 5 bit wide field (9:13). Specifies routing for IO APIC if using */
#define TN_INT_ROUTE_CNF 9
/* Set this bit to force interrupt delivery to the front side bus, don't use the IO APIC */
#define TN_FSB_EN_CNF 14
/* If this bit is one, bit TN_FSB_EN_CNF can be set */
#define TN_FSB_INT_DEL_CAP 15
/* Bits 16:31 are reserved */
/* Read-only 32-bit field that specifies which routes in the IO APIC this timer can be configured
   to take */
#define TN_INT_ROUTE_CAP 32

/* Femtoseconds in nanosecond */
#define FS_IN_NS 1000000

#define HPET_GENERAL_CAP_ID_REG 0x0
#define HPET_GENERAL_CONFIG_REG 0x10
#define HPET_GENERAL_ISR_REG 0x20
#define HPET_MAIN_COUNTER_REG 0xF0
#define HPET_TIMER0_OFFSET 0x100

#define LOW_WORD(x) (x & 0xffffffffffffffff)
#define HIGH_WORD(x) (x >> 64)

// @terryb: remove hard-coded IRQ channel
#define IRQ_CH 0
#define TICK_CH 60                      /* timer_ticker: a deadline passed (timer/ticker.c) */
uintptr_t timer_next;                   /* shared with the ticker: [0] the earliest deadline (ns),
                                           [1] the TSC frequency (Hz), [2] 1 once [1] is set */
uintptr_t HPET_REGION = 0x50000000;

volatile hpet_timer_t *timer_0;
uint64_t hpet_freq = 0;
uint64_t tsc_freq = 0;

#define MAX_TIMEOUTS SDDF_TIMER_MAX_CLIENTS

uint64_t timeouts[MAX_TIMEOUTS];
uint64_t next_timeout = UINT64_MAX;

uint64_t get_hpet_ticks(void)
{
    return *(volatile uint64_t *)(HPET_REGION + HPET_MAIN_COUNTER_REG);
}

uint64_t ns_to_hpet_ticks(uint64_t ns)
{
    return ns_to_ticks(ns, hpet_freq);
}

uint64_t hpet_ticks_to_ns(uint64_t ticks)
{
    return ticks_to_ns(ticks, hpet_freq);
}

void set_timeout(uint64_t timeout)
{
    timer_0->comparator = timeout;
}

/* A deadline closer than this to the counter is handled now rather than programmed */
static uint64_t min_delta_ticks;
#define EARLY_NS   20000               /* deadlines this close count as reached (20 us) */
#define ARM_MAX_NS 1000000             /* the HPET alarm is never armed further than 1 ms */

static uint64_t now_ns(void);

/* timeouts[] are deadlines in now_ns() nanoseconds */
static void process_timeouts(void)
{
    for (;;) {
        uint64_t now = now_ns(), next_timeout = UINT64_MAX;
        for (int i = 0; i < MAX_TIMEOUTS; i++) {
            if (timeouts[i] <= now + EARLY_NS) {
                sddf_notify(i);
                timeouts[i] = UINT64_MAX;
            } else if (timeouts[i] < next_timeout) {
                next_timeout = timeouts[i];
            }
        }
        if (timer_next) *(volatile uint64_t *)timer_next = next_timeout;   /* for the ticker */
        if (next_timeout == UINT64_MAX) return;
#ifdef TIMER_TICKER_ONLY
        return;                         /* debugging: as if the HPET never rang (the laptop) */
#endif
        uint64_t delta = next_timeout - now;
        if (tsc_freq && delta > ARM_MAX_NS) delta = ARM_MAX_NS;
        uint64_t target = get_hpet_ticks() + ns_to_hpet_ticks(delta);
        set_timeout(target);
        /* The comparator only fires on a match: make sure the counter has not passed it */
        if (target > get_hpet_ticks() + min_delta_ticks) return;
    }
}

/* CPUID 0x80000007 EDX bit 8: the TSC runs at a constant rate (also in idle states) */
static int is_invariant_tsc_cpu(void)
{
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000), "c"(0));
    if (a < 0x80000007) return 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000007), "c"(0));
    return (d >> 8) & 1;
}

static uint64_t tsc_ticks_to_ns(uint64_t tsc)
{
    return ticks_to_ns(tsc, tsc_freq);
}

static uint64_t now_ns(void)
{
    return tsc_freq ? tsc_ticks_to_ns(sddf_read_counter()) : hpet_ticks_to_ns(get_hpet_ticks());
}

void init(void)
{
    /* Stop main counter */
    volatile uint64_t *general_config_reg = (void *)HPET_REGION + HPET_GENERAL_CONFIG_REG;
    *general_config_reg = 0;

    /* Read the tick period so we can convert between ticks <-> nanoseconds. */
    volatile uint64_t capability = *((uint64_t *)(HPET_REGION + HPET_GENERAL_CAP_ID_REG));
    uint64_t tick_period_fs = capability >> 32;
    hpet_freq = FS_IN_S / tick_period_fs;
    min_delta_ticks = hpet_freq / 50000 + 1;            /* 20 us */

    /* Make sure that the main counter is 64-bit wide and legacy IRQ routing capable. */
    assert(capability & BIT(COUNT_SIZE_CAP));
    assert(capability & BIT(LEG_RT_CAP));

    timer_0 = (volatile hpet_timer_t *)(HPET_REGION + HPET_TIMER0_OFFSET);
    uint64_t t0_cfg = timer_0->config;

    /* Make sure the comparator 0 is 64-bit wide */
    assert(t0_cfg & BIT(TN_SIZE_CAP));

    /* Don't deliver IRQ via the Front Side Bus */
    t0_cfg &= ~BIT(TN_FSB_EN_CNF);
    /* Use edge triggered IRQ */
    t0_cfg &= ~BIT(TN_INT_TYPE_CNF);
    /* Turn on IRQ */
    t0_cfg |= BIT(TN_INT_ENB_CNF);
    /* 64-bit wide comparator */
    t0_cfg &= ~BIT(TN_32MODE_CNF);
    /* Non periodic comparator */
    t0_cfg &= ~BIT(TN_TYPE_CNF);

    timer_0->config = t0_cfg;

    /* Reset the main counter */
    *(volatile uint64_t *)(HPET_REGION + HPET_MAIN_COUNTER_REG) = 0;

    /* Enable main counter */
    *general_config_reg |= BIT(ENABLE_CNF);
    /* Use legacy routing, so that comparator 0's IRQ always come in on I/O APIC pin 2 */
    *general_config_reg |= BIT(LEG_RT_CNF);

    next_timeout = UINT64_MAX;
    for (int i = 0; i < MAX_TIMEOUTS; i++) {
        timeouts[i] = UINT64_MAX;
    }

    microkit_deferred_irq_ack(IRQ_CH);

    /* The TSC frequency, measured against the HPET for 20 ms while this CPU is busy (the HPET
     * counts properly then): it does not depend on what CPUID reports (nothing under KVM, the
     * nominal 1900 MHz on the laptop, whose TSC really runs at 1896) */
    if (sddf_read_freq() || is_invariant_tsc_cpu()) {
        uint64_t h0 = get_hpet_ticks(), t0 = sddf_read_counter();
        while (get_hpet_ticks() - h0 < hpet_freq / 50) ;
        uint64_t h1 = get_hpet_ticks(), t1 = sddf_read_counter();
        tsc_freq = (t1 - t0) * hpet_freq / (h1 - h0);
    }
    if (timer_next) {
        ((volatile uint64_t *)timer_next)[1] = tsc_freq;
        __atomic_store_n(&((volatile uint64_t *)timer_next)[2], 1, __ATOMIC_RELEASE);   /* measured */
    }
    if (!tsc_freq) {
        LOG_TIMER_DRIVER_ERR("Cannot detect or use TSC frequency, expect performance degradation.\n");
        /* Because SDDF_TIMER_GET_TIME calls will go to the HPET rather than from the TSC.
         * Which is very slow to read. See:
         * https://docs.redhat.com/en/documentation/red_hat_enterprise_linux_for_real_time/7/html/reference_guide/chap-timestamping
         * Their benchmark is reading the timestamp 10,000,000 times.
         * TSC took 0.601s, HPET took 12.263s!
         */
    } else {
        LOG_TIMER_DRIVER("using TSC as clocksource (%llu Hz), HPET as clockevent (%llu Hz)\n",
                         (unsigned long long)tsc_freq, (unsigned long long)hpet_freq);
        /* Great! Can fastpath time read PPCs. But we still use the HPET for interrupts,
         * as seL4 uses already used the TSC interrupt mechanism (Local APIC timer) for scheduling. */
    }
}

seL4_MessageInfo_t protected(microkit_channel ch, microkit_msginfo msginfo)
{
    switch (microkit_msginfo_get_label(msginfo)) {

    case SDDF_TIMER_GET_TIME: {
        microkit_mr_set(0, now_ns());
        return microkit_msginfo_new(0, 1);
    }

    case SDDF_TIMER_SET_TIMEOUT: {
        uint64_t delta = microkit_mr_get(0);
        timeouts[ch] = now_ns() + delta;
        process_timeouts();
        return microkit_msginfo_new(0, 0);
    }

    default:
        return microkit_msginfo_new(0, 0);
    }
}

void notified(microkit_channel ch)
{
    if (ch == TICK_CH) {                /* the kernel-timer heartbeat saw a deadline pass */
        process_timeouts();
        return;
    }
    if (ch != IRQ_CH) {
        return;
    }

    microkit_deferred_irq_ack(IRQ_CH);

    process_timeouts();
}
