// Support for gathering acceleration data from ADXL345 chip
//
// Copyright (C) 2020-2023  Kevin O'Connor <kevin@koconnor.net>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <string.h> // memcpy
#include "autoconf.h" // CONFIG_WANT_ADXL345_GUARD
#include "board/irq.h" // irq_disable
#include "board/misc.h" // timer_read_time
#include "basecmd.h" // oid_alloc
#include "command.h" // DECL_COMMAND
#include "sched.h" // DECL_TASK
#include "sensor_bulk.h" // sensor_bulk_report
#include "spicmds.h" // spidev_transfer

#if CONFIG_WANT_ADXL345_GUARD
#include "trsync.h" // trsync_add_guard

struct adxl_guard {
    struct timer timer;
    struct trsync *ts;
    struct trsync_signal signal;
    uint32_t session, deadline, clock, samples, sample_clock, last_unquiet;
    int16_t baseline, z;
    uint16_t threshold;
    uint8_t required, run, pending, active, fault, reason, quiet;
};
#endif

struct adxl345 {
    struct timer timer;
    uint32_t rest_ticks;
    struct spidev_s *spi;
    uint8_t flags;
    struct sensor_bulk sb;
#if CONFIG_WANT_ADXL345_GUARD
    struct adxl_guard guard;
#endif
};

enum {
    AX_PENDING = 1<<0,
};

static struct task_wake adxl345_wake;

// Event handler that wakes adxl345_task() periodically
static uint_fast8_t
adxl345_event(struct timer *timer)
{
    struct adxl345 *ax = container_of(timer, struct adxl345, timer);
    ax->flags |= AX_PENDING;
    sched_wake_task(&adxl345_wake);
    return SF_DONE;
}

void
command_config_adxl345(uint32_t *args)
{
    struct adxl345 *ax = oid_alloc(args[0], command_config_adxl345
                                   , sizeof(*ax));
    ax->timer.func = adxl345_event;
    ax->spi = spidev_oid_lookup(args[1]);
#if CONFIG_WANT_ADXL345_GUARD
    uint8_t oid;
    struct adxl345 *other;
    foreach_oid(oid, other, command_config_adxl345) {
        if (other != ax && other->spi == ax->spi)
            shutdown("Duplicate ADXL345 device");
    }
#endif
}
DECL_COMMAND(command_config_adxl345, "config_adxl345 oid=%c spi_oid=%c");

// Helper code to reschedule the adxl345_event() timer
static void
adxl_reschedule_timer(struct adxl345 *ax)
{
    irq_disable();
    ax->timer.waketime = timer_read_time() + ax->rest_ticks;
    sched_add_timer(&ax->timer);
    irq_enable();
}

// Chip registers
#define AR_DATAX0      0x32
#define AR_FIFO_STATUS 0x39
#define AM_READ  0x80
#define AM_MULTI 0x40

#define SET_FIFO_CTL 0x90

#define BYTES_PER_SAMPLE 5

// Guard and bulk mode take turns owning the sensor. Only the task
// accesses SPI. The periodic IRQ also monitors progress of that task.
#if CONFIG_WANT_ADXL345_GUARD
enum {
    AG_CONFIG = 1, AG_FIFO, AG_FRAME, AG_STALE, AG_FOREIGN, AG_UNSTABLE,
    AG_HIT_REASON = 1, AG_FAULT_REASON = 5,
};

#define AG_WARMUP_SAMPLES 4
#define AG_QUIET_SAMPLES 8
#define AG_FRESH_US 2000
#define AG_PERIOD_US 500
#define AG_STALE_US 4000

// trsync invokes this once with IRQs disabled, also for host stop and
// communication timeout. A pending SPI read can no longer commit a hit.
static void
guard_stopped(struct trsync_signal *signal, uint8_t reason)
{
    struct adxl_guard *g = container_of(signal, struct adxl_guard, signal);
    // A foreign trigger can carry the same reason. Only this guard can
    // have completed its run of qualifying samples before dispatch.
    if (!reason || (reason == AG_HIT_REASON && g->run < g->required)
        || (reason == AG_FAULT_REASON && !g->fault))
        g->fault = AG_FOREIGN;
    g->clock = timer_read_time();
    g->reason = reason;
    g->active = g->pending = 0;
    spidev_guard_stop(container_of(g, struct adxl345, guard)->spi);
}

// Caller holds the IRQ lock.
static void
guard_fault(struct adxl_guard *g, uint8_t fault)
{
    g->fault = fault;
    trsync_do_trigger(g->ts, AG_FAULT_REASON);
}

// A competing SPI request has been blocked. Caller holds the IRQ lock.
static void
guard_violation(void *arg)
{
    guard_fault(arg, AG_CONFIG);
}

static uint_fast8_t
guard_event(struct timer *t)
{
    struct adxl_guard *g = container_of(t, struct adxl_guard, timer);
    if (!g->active)
        return SF_DONE;
    if (!timer_is_before(timer_read_time(), g->deadline)) {
        guard_fault(g, AG_STALE);
        return SF_DONE;
    }
    g->pending = 1;
    sched_wake_task(&adxl345_wake);
    t->waketime += timer_from_us(AG_PERIOD_US);
    return SF_RESCHEDULE;
}

static uint8_t
guard_register(struct adxl345 *ax, uint8_t reg)
{
    uint8_t msg[2] = { AM_READ | reg };
    spidev_guard_transfer(ax->spi, 1, sizeof(msg), msg);
    return msg[1];
}

// Check the configuration byte together with the count. Bit 7 is
// FIFO_TRIG, not part of the sample count.
static uint8_t
guard_fifo(struct adxl345 *ax, uint8_t mode)
{
    uint8_t msg[3] = { AM_READ | AM_MULTI | 0x38 };
    spidev_guard_transfer(ax->spi, 1, sizeof(msg), msg);
    return msg[1] == mode ? msg[2] & 0x7f : 0xff;
}

static uint8_t
guard_config_valid(struct adxl345 *ax)
{
    // BW_RATE, POWER_CTL, INT_ENABLE. Read DATA_FORMAT separately
    // to avoid clearing INT_SOURCE or consuming another FIFO entry.
    uint8_t msg[4] = { AM_READ | AM_MULTI | 0x2c };
    spidev_guard_transfer(ax->spi, 1, sizeof(msg), msg);
    // The baseline is valid only with OFSX, OFSY and OFSZ all zero.
    uint8_t ofs[4] = { AM_READ | AM_MULTI | 0x1e };
    spidev_guard_transfer(ax->spi, 1, sizeof(ofs), ofs);
    return !(ofs[1] | ofs[2] | ofs[3])
        && msg[1] == 0x0d && msg[2] == 8 && !msg[3]
        && guard_register(ax, 0x31) == 0x0b;
}

static uint8_t
guard_prepare(struct adxl345 *ax)
{
    // 800Hz, measurement mode, no interrupts, full resolution +/-16g.
    if (guard_register(ax, 0x00) != 0xe5 || !guard_config_valid(ax)
        || guard_register(ax, 0x38) != SET_FIFO_CTL)
        return AG_CONFIG;
    // An empty FIFO alone can leave a previous conversion in the latch.
    uint8_t msg[2] = { 0x38, 0 };
    spidev_guard_transfer(ax->spi, 0, sizeof(msg), msg);
    if (guard_fifo(ax, 0))
        return AG_FIFO;
    // Discard one complete burst in bypass, then start the quiet window.
    uint8_t drain[9] = { AR_DATAX0 | AM_READ | AM_MULTI };
    spidev_guard_transfer(ax->spi, 1, sizeof(drain), drain);
    if (drain[7] || (drain[8] & 0x7f))
        return AG_FIFO;
    uint8_t stream[2] = { 0x38, SET_FIFO_CTL };
    spidev_guard_transfer(ax->spi, 0, sizeof(stream), stream);
    return guard_fifo(ax, SET_FIFO_CTL) > 1 ? AG_FIFO : 0;
}

void
command_adxl345_guard(uint32_t *args)
{
    struct adxl345 *ax = oid_lookup(args[0], command_config_adxl345);
    struct adxl_guard *g = &ax->guard;
    struct trsync *ts = trsync_oid_lookup(args[1]);
    int32_t baseline = args[3];
    irq_disable();
    if (g->active || ax->rest_ticks || args[2] <= g->session
        || baseline < -4096 || baseline > 4095
        || !args[4] || args[4] > 4095 || !args[5] || args[5] > 4)
        shutdown("Invalid ADXL345 guard request");
    sched_del_timer(&g->timer);
    *g = (struct adxl_guard) {
        .session = args[2], .ts = ts, .active = 1,
        .baseline = baseline, .threshold = args[4], .required = args[5],
    };
    spidev_guard_start(ax->spi, guard_violation, g);
    trsync_add_guard(ts, &g->signal, guard_stopped);
    uint32_t now = timer_read_time();
    g->deadline = now + timer_from_us(AG_STALE_US);
    g->timer.func = guard_event;
    g->timer.waketime = now + timer_from_us(AG_PERIOD_US);
    sched_add_timer(&g->timer);
    irq_enable();

    uint8_t fault = guard_prepare(ax);
    irq_disable();
    if (g->active && fault)
        guard_fault(g, fault);
    irq_enable();
}
DECL_COMMAND(command_adxl345_guard,
             "adxl345_guard oid=%c trsync_oid=%c session=%u baseline=%i"
             " threshold=%hu consecutive=%c");

static void
guard_poll(struct adxl345 *ax)
{
    struct adxl_guard *g = &ax->guard;
    irq_disable();
    uint8_t pending = g->pending;
    g->pending = 0;
    irq_enable();
    if (!pending)
        return;

    uint8_t count = guard_fifo(ax, SET_FIFO_CTL);
    if (!count)
        return;
    uint8_t fault = 0;
    int16_t z = 0;
    if (count != 1) {
        fault = AG_FIFO;
    } else {
        uint8_t msg[9] = { AR_DATAX0 | AM_READ | AM_MULTI };
        spidev_guard_transfer(ax->spi, 1, sizeof(msg), msg);
        // A right-justified 13-bit value has a high byte in [-16,15].
        if (((msg[2] + 16) & 0xe0) || ((msg[4] + 16) & 0xe0)
            || ((msg[6] + 16) & 0xe0) || msg[7] != SET_FIFO_CTL
            || (msg[8] & 0x7f) > 1)
            fault = AG_FRAME;
        else if (!guard_config_valid(ax))
            fault = AG_CONFIG;
        z = msg[5] | ((uint16_t)msg[6] << 8);
    }

    irq_disable();
    uint32_t now = timer_read_time();
    if (g->active) {
        if (!timer_is_before(now, g->deadline))
            guard_fault(g, AG_STALE);
        else if (fault)
            guard_fault(g, fault);
        else {
            g->deadline = now + timer_from_us(AG_STALE_US);
            g->samples++;
            g->z = z;
            int32_t delta = (int32_t)z - g->baseline;
            if (delta < 0)
                delta = -delta;
            // Discard the entire quiet history after a gap or excursion.
            // A tie at a quarter of the hit threshold is not quiet.
            uint8_t quiet = delta <= 16 && delta * 4 < g->threshold;
            uint32_t age = now - g->sample_clock;
            if (!quiet || (g->samples > 1
                           && age >= timer_from_us(AG_FRESH_US))) {
                // Preserve an interruption even after the window refills.
                g->last_unquiet = g->samples;
                g->quiet = 0;
            }
            g->sample_clock = now;
            if (quiet && g->quiet < AG_QUIET_SAMPLES)
                g->quiet++;
            if (delta < g->threshold)
                g->run = 0;
            // A hit during the first four samples is a startup fault.
            else if (g->samples <= AG_WARMUP_SAMPLES)
                guard_fault(g, AG_UNSTABLE);
            else if (++g->run >= g->required)
                trsync_do_trigger(g->ts, AG_HIT_REASON);
        }
    }
    irq_enable();
}

void
command_query_adxl345_guard(uint32_t *args)
{
    struct adxl345 *ax = oid_lookup(args[0], command_config_adxl345);
    struct adxl_guard *g = &ax->guard;
    // A pending sample may already be over threshold. Inspect the FIFO
    // without consuming it. A stop IRQ can win during either SPI read.
    uint8_t ready = 0, fault = 0;
    if (g->active && g->quiet == AG_QUIET_SAMPLES) {
        if (!guard_config_valid(ax))
            fault = AG_CONFIG;
        else {
            uint8_t count = guard_fifo(ax, SET_FIFO_CTL);
            if (count > 1)
                fault = AG_FIFO;
            ready = !count;
        }
    }
    irq_disable();
    if (g->active && fault)
        guard_fault(g, fault);
    uint8_t active = g->active, reason = g->reason;
    fault = g->fault;
    uint32_t clock = g->clock, now = timer_read_time();
    ready = ready && active && !g->pending
        && now - g->sample_clock < timer_from_us(AG_FRESH_US);
    irq_enable();
    sendf("adxl345_guard_state oid=%c session=%u active=%c reason=%c"
          " fault=%c clock=%u samples=%u z=%i quiet=%c sample_clock=%u"
          " ready=%c query_clock=%u last_unquiet=%u", args[0], g->session,
          active, reason, fault, clock, g->samples, (int32_t)g->z, g->quiet,
          g->sample_clock, ready, now, g->last_unquiet);
}
DECL_COMMAND(command_query_adxl345_guard, "query_adxl345_guard oid=%c");

void
adxl345_guard_shutdown(void)
{
    uint8_t oid;
    struct adxl345 *ax;
    foreach_oid(oid, ax, command_config_adxl345) {
        ax->guard.pending = ax->guard.active = 0;
        ax->flags = ax->rest_ticks = 0;
    }
}
DECL_SHUTDOWN(adxl345_guard_shutdown);
#endif

// Query accelerometer data
static void
adxl_query(struct adxl345 *ax, uint8_t oid)
{
    // Read data
    uint8_t msg[9] = { AR_DATAX0 | AM_READ | AM_MULTI, 0, 0, 0, 0, 0, 0, 0, 0 };
    spidev_transfer(ax->spi, 1, sizeof(msg), msg);
    // Extract x, y, z measurements
    uint_fast8_t fifo_status = msg[8] & ~0x80; // Ignore trigger bit
    uint8_t *d = &ax->sb.data[ax->sb.data_count];
    if (((msg[2] & 0xf0) && (msg[2] & 0xf0) != 0xf0)
        || ((msg[4] & 0xf0) && (msg[4] & 0xf0) != 0xf0)
        || ((msg[6] & 0xf0) && (msg[6] & 0xf0) != 0xf0)
        || (msg[7] != SET_FIFO_CTL) || (fifo_status > 32)) {
        // Data error - may be a CS, MISO, MOSI, or SCLK glitch
        d[0] = d[1] = d[2] = d[3] = d[4] = 0xff;
        fifo_status = 0;
    } else {
        // Copy data
        d[0] = msg[1]; // x low bits
        d[1] = msg[3]; // y low bits
        d[2] = msg[5]; // z low bits
        d[3] = (msg[2] & 0x1f) | (msg[6] << 5); // x high bits and z high bits
        d[4] = (msg[4] & 0x1f) | ((msg[6] << 2) & 0x60); // y high and z high
    }
    ax->sb.data_count += BYTES_PER_SAMPLE;
    if (ax->sb.data_count + BYTES_PER_SAMPLE > ARRAY_SIZE(ax->sb.data))
        sensor_bulk_report(&ax->sb, oid);
    // Check fifo status
    if (fifo_status >= 31)
        ax->sb.possible_overflows++;
    if (fifo_status > 1) {
        // More data in fifo - wake this task again
        sched_wake_task(&adxl345_wake);
    } else {
        // Sleep until next check time
        ax->flags &= ~AX_PENDING;
        adxl_reschedule_timer(ax);
    }
}

void
command_query_adxl345(uint32_t *args)
{
    struct adxl345 *ax = oid_lookup(args[0], command_config_adxl345);

#if CONFIG_WANT_ADXL345_GUARD
    if (ax->guard.active)
        shutdown("ADXL345 guard busy");
    ax->rest_ticks = 0;
#endif
    sched_del_timer(&ax->timer);
    ax->flags = 0;
    if (!args[1])
        // End measurements
        return;

    // Start new measurements query
    ax->rest_ticks = args[1];
    sensor_bulk_reset(&ax->sb);
    adxl_reschedule_timer(ax);
}
DECL_COMMAND(command_query_adxl345, "query_adxl345 oid=%c rest_ticks=%u");

void
command_query_adxl345_status(uint32_t *args)
{
    struct adxl345 *ax = oid_lookup(args[0], command_config_adxl345);
#if CONFIG_WANT_ADXL345_GUARD
    if (ax->guard.active)
        shutdown("ADXL345 guard busy");
#endif
    uint8_t msg[2] = { AR_FIFO_STATUS | AM_READ, 0x00 };

    uint32_t time1 = timer_read_time();
    spidev_transfer(ax->spi, 1, sizeof(msg), msg);
    uint32_t time2 = timer_read_time();

    uint_fast8_t fifo_status = msg[1] & ~0x80; // Ignore trigger bit
    if (fifo_status > 32)
        // Query error - don't send response - host will retry
        return;
    sensor_bulk_status(&ax->sb, args[0], time1, time2-time1
                       , fifo_status * BYTES_PER_SAMPLE);
}
DECL_COMMAND(command_query_adxl345_status, "query_adxl345_status oid=%c");

void
adxl345_task(void)
{
    if (!sched_check_wake(&adxl345_wake))
        return;
    uint8_t oid;
    struct adxl345 *ax;
    foreach_oid(oid, ax, command_config_adxl345) {
#if CONFIG_WANT_ADXL345_GUARD
        if (ax->guard.active) {
            guard_poll(ax);
            continue;
        }
#endif
        uint_fast8_t flags = ax->flags;
        if (flags & AX_PENDING)
            adxl_query(ax, oid);
    }
}
DECL_TASK(adxl345_task);
