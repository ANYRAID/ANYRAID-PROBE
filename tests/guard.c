// Native ADXL345 guard tests with the firmware's actual trigger dispatch.
//
// Copyright (C) 2026  ANYRAID-KLIPPER contributors
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "command.h"

// Suppress linker-section registrations in this single translation unit.
#undef DECL_CTR
#define DECL_CTR(request)
#undef DECL_CTR_INT
#define DECL_CTR_INT(request, count, ...)
#include "trsync.c"
#include "sensor_adxl345.c"
#include "sensor_bulk.c"

#ifdef NDEBUG
#error "These tests require assertions"
#endif

enum { TS = 1, AX = 2, SPI = 3, ALIAS = 4 };
static struct trsync sync_obj;
static struct adxl345 accel, alias;
static struct spidev_s { uint8_t reg[64]; } chip;

void *
oid_lookup(uint8_t oid, void *type)
{
    if (oid == TS && type == command_config_trsync)
        return &sync_obj;
    if (oid == ALIAS && type == command_config_adxl345)
        return &alias;
    assert(oid == AX && type == command_config_adxl345);
    return &accel;
}

void *
oid_alloc(uint8_t oid, void *type, uint16_t size)
{
    assert(size == (oid == TS ? sizeof(sync_obj) : sizeof(accel)));
    return memset(oid_lookup(oid, type), 0, size);
}

void *
oid_next(uint8_t *i, void *type)
{
    if (*i != UINT8_MAX)
        return NULL;
    *i = type == command_config_trsync ? TS : AX;
    return oid_lookup(*i, type);
}

static jmp_buf trap;
static int expecting_shutdown;
static const char *error_text;

uint8_t ctr_lookup_static_string(const char *s) { error_text = s; return 1; }

void
sched_shutdown(uint_fast8_t reason)
{
    if (expecting_shutdown)
        longjmp(trap, 1);
    fprintf(stderr, "Unexpected shutdown %u: %s\n", (unsigned)reason,
            error_text);
    abort();
}

static void
reject(void (*command)(uint32_t *), uint32_t *args)
{
    expecting_shutdown = 1;
    if (!setjmp(trap)) {
        command(args);
        assert(0 && "Invalid command accepted");
    }
    expecting_shutdown = 0;
}

// One tick per microsecond. Advance IRQ time independently of the task.
static uint32_t now;
static irqstatus_t masked;
static struct timer *timers;

void irq_disable(void) { masked = 1; }
void irq_enable(void) { masked = 0; }
irqstatus_t irq_save(void) { irqstatus_t m = masked; masked = 1; return m; }
void irq_restore(irqstatus_t m) { masked = m; }
uint32_t timer_read_time(void) { return now; }
uint32_t timer_from_us(uint32_t us) { return us; }
uint8_t timer_is_before(uint32_t a, uint32_t b) { return (int32_t)(a-b) < 0; }
void sched_wake_task(struct task_wake *w) { w->wake = 1; }

uint8_t
sched_check_wake(struct task_wake *w)
{
    uint8_t wake = w->wake;
    w->wake = 0;
    return wake;
}

void
sched_add_timer(struct timer *t)
{
    assert(!timer_is_before(t->waketime, now));
    struct timer **link = &timers;
    while (*link && !timer_is_before(t->waketime, (*link)->waketime)) {
        assert(*link != t);
        link = &(*link)->next;
    }
    t->next = *link;
    *link = t;
}

void
sched_del_timer(struct timer *t)
{
    struct timer **link = &timers;
    while (*link && *link != t)
        link = &(*link)->next;
    if (*link)
        *link = t->next;
}

static void
advance(uint32_t us)
{
    assert(!masked);
    uint32_t end = now + us;
    while (timers && !timer_is_before(end, timers->waketime)) {
        struct timer *t = timers;
        timers = t->next;
        now = t->waketime;
        irq_disable();
        if (t->func(t) == SF_RESCHEDULE)
            sched_add_timer(t);
        assert(masked);
        irq_enable();
    }
    now = end;
}

// Model FIFO consumption, stale data and IRQs during an SPI read.
static int reads, bypassed, restored, checked_empty, bypass_status, delay_us;
static int discarded, bad_discard, corrupt_index, after_reset;
static int config_reads, offset_reads, offset_delay;
static void (*spi_violation)(void *);
static void *spi_arg;

struct spidev_s *
spidev_oid_lookup(uint8_t oid)
{
    assert(oid == SPI);
    return &chip;
}

void
spidev_guard_start(struct spidev_s *spi, void (*violation)(void *), void *arg)
{
    assert(spi == &chip && masked && !spi_violation && violation);
    spi_violation = violation;
    spi_arg = arg;
}

void
spidev_guard_stop(struct spidev_s *spi)
{
    assert(spi == &chip && masked && spi_violation);
    spi_violation = NULL;
}

static void
transfer(struct spidev_s *spi, uint8_t rx, uint8_t len, uint8_t *buf)
{
    assert(!masked && spi == &chip && len >= 2);
    uint8_t addr = buf[0] & 0x3f;
    assert((size_t)addr + len - 1 <= sizeof(chip.reg));
    assert(len == 2 || (buf[0] & 0x40));
    if (!(buf[0] & 0x80)) {
        assert(addr == 0x38 && len == 2);
        chip.reg[0x38] = buf[1];
        if (!buf[1]) {
            bypassed++;
            chip.reg[0x39] = bypass_status;
        } else {
            assert(buf[1] == 0x90 && bypassed && discarded == bypassed);
            restored++;
            chip.reg[0x39] = after_reset;
        }
        return;
    }
    assert(rx);
    if (addr == 0x2c) {
        assert(len == 4 && buf[0] == 0xec);
        config_reads++;
    }
    if (addr == 0x1e) {
        assert(len == 4 && buf[0] == 0xde);
        offset_reads++;
        if (offset_delay)
            advance(offset_delay);
    }
    if (addr == 0x38 && len == 3 && !chip.reg[0x38])
        checked_empty++;
    if (addr == 0x32 && !chip.reg[0x38]) {
        // A stale output register can persist after the FIFO is empty.
        assert(checked_empty == bypassed && bypassed == discarded + 1);
        assert(len == 9 && buf[0] == 0xf2);
        for (int i = 1; i < len; i++)
            assert(!buf[i]);
        memcpy(buf + 1, chip.reg + addr, len - 1);
        if (bad_discard)
            buf[bad_discard] = 1;
        discarded++;
        return;
    }
    memcpy(buf + 1, chip.reg + addr, len - 1);
    if (addr == 0x32) {
        assert(len == 9 && (chip.reg[0x39] & 0x7f) == 1);
        reads++;
        chip.reg[0x39] &= 0x80;
        if (corrupt_index)
            buf[corrupt_index] ^= 0x40;
        if (delay_us)
            advance(delay_us);
    }
}

void
spidev_transfer(struct spidev_s *spi, uint8_t rx, uint8_t len, uint8_t *buf)
{
    assert(!spi_violation);
    transfer(spi, rx, len, buf);
}

void
spidev_guard_transfer(struct spidev_s *spi, uint8_t rx, uint8_t len,
                      uint8_t *buf)
{
    if (spi_violation)
        transfer(spi, rx, len, buf);
}

static struct trsync_signal signals[4];
static unsigned stopped;
static int stop_reason;
static const char *message;
static struct {
    uint32_t session, clock, samples, sample_clock, query_clock, last_unquiet;
    int active, reason, fault, quiet, ready;
    int32_t z;
} state;

const struct command_encoder *
ctr_lookup_encoder(const char *fmt)
{
    static const struct command_encoder encoder;
    message = fmt;
    return &encoder;
}

void
command_sendf(const struct command_encoder *ce, ...)
{
    assert(!masked && ce);
    va_list ap;
    va_start(ap, ce);
    if (!strncmp(message, "trsync_state ", 13)) {
        assert(va_arg(ap, int) == TS);
        assert(va_arg(ap, int) == !stopped);
        assert(va_arg(ap, int) == stop_reason);
    } else {
        assert(!strcmp(message, "adxl345_guard_state oid=%c session=%u"
                       " active=%c reason=%c fault=%c clock=%u samples=%u"
                       " z=%i quiet=%c sample_clock=%u ready=%c"
                       " query_clock=%u last_unquiet=%u"));
        assert(va_arg(ap, int) == AX);
        state.session = va_arg(ap, uint32_t);
        state.active = va_arg(ap, int);
        state.reason = va_arg(ap, int);
        state.fault = va_arg(ap, int);
        state.clock = va_arg(ap, uint32_t);
        state.samples = va_arg(ap, uint32_t);
        state.z = va_arg(ap, int32_t);
        state.quiet = va_arg(ap, int);
        state.sample_clock = va_arg(ap, uint32_t);
        state.ready = va_arg(ap, int);
        state.query_clock = va_arg(ap, uint32_t);
        state.last_unquiet = va_arg(ap, uint32_t);
        assert(state.last_unquiet <= state.samples);
        assert(state.query_clock == now);
        if (state.ready)
            assert(state.active && !state.fault && !state.reason
                   && state.quiet == 8 && state.samples >= 8
                   && now - state.sample_clock < 2000);
    }
    va_end(ap);
}

static void
stop(struct trsync_signal *s, uint8_t reason)
{
    unsigned bit = 1u << (s - signals);
    assert(masked && !(stopped & bit));
    assert(!stopped || reason == stop_reason);
    stop_reason = reason;
    stopped |= bit;
}

static void
reset(void)
{
    timers = NULL;
    now = UINT32_MAX - 1200;
    masked = trsync_wake.wake = adxl345_wake.wake = 0;
    reads = bypassed = restored = checked_empty = bypass_status = delay_us = 0;
    discarded = bad_discard = corrupt_index = after_reset = 0;
    config_reads = offset_reads = offset_delay = 0;
    spi_violation = NULL;
    chip = (struct spidev_s){.reg = {[0] = 0xe5, [0x2c] = 0x0d,
                            [0x2d] = 8, [0x31] = 11, [0x38] = 0x90}};
    memset(signals, 0, sizeof(signals));
    command_config_trsync((uint32_t[]){TS});
    command_config_adxl345((uint32_t[]){AX, SPI});
}

static void
start(uint32_t timeout)
{
    stopped = stop_reason = 0;
    command_trsync_start((uint32_t[]){TS, now + 7500, 7500, 4});
    for (unsigned i = 0; i < ARRAY_SIZE(signals); i++)
        trsync_add_signal(&sync_obj, &signals[i], stop);
    if (timeout)
        command_trsync_set_timeout((uint32_t[]){TS, now + timeout});
}

static void
arm(unsigned session, int consecutive)
{
    command_adxl345_guard((uint32_t[]){AX, TS, session, -50, 100,
                                       consecutive});
}

static void
query(unsigned session, int reason)
{
    trsync_task();
    state.session = 0;
    command_query_adxl345_guard((uint32_t[]){AX});
    assert(state.session == session && state.active == !reason);
    assert(state.reason == reason && !!state.fault == (reason == 5));
    assert(!!spi_violation == !reason);
    assert(stopped == (reason ? 15u : 0u) && stop_reason == reason);
}

static void
sample(int z)
{
    chip.reg[0x36] = (uint8_t)z;
    chip.reg[0x37] = (uint16_t)z >> 8;
    chip.reg[0x39] = 0x81;
    advance(500);
    adxl345_task();
}

static void
settle(unsigned session)
{
    for (int i = 0; i < 4; i++)
        sample(-50);
    query(session, 0);
    assert(state.samples == 4);
}

static void
check_warmup(void)
{
    for (unsigned n = 1; n <= 4; n++) {
        reset();
        start(25000);
        arm(1, 4);
        for (unsigned i = 1; i < n; i++) {
            sample(-149);
            advance(500);
            adxl345_task();
            query(1, 0);
            assert(state.samples == i && reads == (int)i);
        }
        // A single tie during warmup is a fault, even with a long run.
        sample(n & 1 ? -150 : 50);
        query(1, 5);
        assert(state.fault == 6 && state.samples == n && state.clock == now);
        assert(state.last_unquiet == n);
    }
    reset();
    start(25000);
    arm(1, 1);
    for (unsigned i = 0; i < 4; i++) {
        sample(i & 1 ? -149 : 49);
        query(1, 0);
        assert(state.samples == i + 1);
    }
    sample(-150);
    query(1, 1);
    assert(state.samples == 5 && state.z == -150);
}

static void
check_detection(void)
{
    reset();
    start(25000);
    chip.reg[0x39] = 1;
    chip.reg[0x37] = 3;
    bypass_status = 0x80;  // FIFO_TRIG is not a sample.
    arm(1, 2);
    assert(bypassed == 1 && checked_empty == 1 && restored == 1);
    assert(discarded == 1);
    advance(500);
    adxl345_task();
    query(1, 0);
    assert(!reads && !state.samples);
    assert(config_reads == 1);
    settle(1);
    assert(config_reads == 5);
    sample(-150);
    advance(500);
    adxl345_task();
    query(1, 0);
    assert(reads == 5 && state.samples == 5);
    sample(-149);
    sample(50);
    query(1, 0);
    sample(-150);
    query(1, 1);
    assert(state.samples == 8 && state.z == -150 && state.clock == now);
    uint32_t clock = now;
    command_trsync_trigger((uint32_t[]){TS, 2});
    advance(5000);
    adxl345_task();
    query(1, 1);
    assert(state.clock == clock && reads == 8);
    start(25000);
    arm(2, 1);
    assert(discarded == 2);
    settle(2);
    sample(50);
    query(2, 1);
    assert(state.samples == 5);

    // Maximum threshold and consecutive count, including an exact tie.
    reset();
    start(25000);
    after_reset = 1;
    command_adxl345_guard((uint32_t[]){AX, TS, 1, -1, 4095, 4});
    advance(500);
    adxl345_task();
    query(1, 0);
    assert(state.samples == 1);
    for (int i = 0; i < 3; i++)
        sample(-1);
    sample(4094);
    sample(4094);
    sample(4094);
    query(1, 0);
    sample(4094);
    query(1, 1);
    assert(state.z == 4094 && state.samples == 8);
}

static void
check_faults(void)
{
    const uint8_t regs[] = {0, 0x2c, 0x2d, 0x2e, 0x31, 0x38};
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        reset();
        start(25000);
        chip.reg[regs[i]] ^= 1;
        arm(1, 1);
        query(1, 5);
        assert(state.fault == 1);
    }
    reset();
    start(25000);
    bypass_status = 1;
    arm(1, 1);
    query(1, 5);
    assert(state.fault == 2 && !discarded && !restored);
    for (int i = 7; i <= 8; i++) {
        reset();
        start(25000);
        bad_discard = i;
        arm(1, 1);
        query(1, 5);
        assert(state.fault == 2);
        assert(discarded == 1 && !restored && !reads && !state.samples);
    }
    reset();
    start(25000);
    after_reset = 2;
    arm(1, 1);
    query(1, 5);
    assert(state.fault == 2);
    const int indices[] = {2, 4, 6, 7, 8};
    for (unsigned i = 0; i < ARRAY_SIZE(indices); i++) {
        reset();
        start(25000);
        arm(1, 1);
        corrupt_index = indices[i];
        sample(300);
        query(1, 5);
        assert(state.fault == 3 && !state.samples);
    }
    reset();
    start(25000);
    arm(1, 1);
    chip.reg[0x39] = 2;
    advance(500);
    adxl345_task();
    query(1, 5);
    assert(state.fault == 2 && !reads);
    reset();
    start(25000);
    arm(1, 1);
    chip.reg[0x38] = 0;
    sample(300);
    query(1, 5);
    assert(state.fault == 2 && !reads);
    reset();
    start(25000);
    arm(1, 1);
    chip.reg[0x31] |= 0x80;
    sample(300);
    query(1, 5);
    assert(state.fault == 1 && !state.samples);
}

static void
check_runtime_config(void)
{
    const uint8_t regs[] = {0x2c, 0x2d, 0x2e, 0x31};
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        reset();
        start(25000);
        arm(1, 2);
        settle(1);
        sample(50);
        query(1, 0);
        assert(state.samples == 5 && state.z == 50);
        // At 400Hz a sample still beats the 4ms watchdog. A change
        // before a would-be hit must fault without counting that sample.
        chip.reg[regs[i]] ^= regs[i] == 0x31 ? 0x80 : 1;
        if (regs[i] == 0x2c)
            advance(2000);
        sample(-150);
        query(1, 5);
        assert(state.fault == 1 && state.samples == 5 && state.z == 50);
        assert(state.clock == now && config_reads == 7);
    }
}

static void
quiet_window(void)
{
    for (int i = 1; i <= 8; i++) {
        sample(i & 1 ? -34 : -66);
        query(1, 0);
        assert(state.quiet == i && state.ready == (i == 8));
        assert(state.sample_clock == now);
    }
}

static void
check_quiet(void)
{
    reset();
    now = UINT32_MAX - 4130;
    start(50000);
    arm(1, 4);
    query(1, 0);
    assert(!state.quiet && !state.ready && !state.sample_clock);
    quiet_window();
    assert(!state.last_unquiet);
    // Wrap around between committing the sample and taking the snapshot.
    advance(200);
    query(1, 0);
    assert(state.ready && state.query_clock - state.sample_clock == 200);
    sample(-50);
    query(1, 0);
    assert(state.quiet == 8 && state.ready);
    // An unconsumed sample or a pending poll must both inhibit admission.
    chip.reg[0x39] = 1;
    query(1, 0);
    assert(!state.ready && state.samples == 9);
    chip.reg[0x39] = 0;
    advance(500);
    query(1, 0);
    assert(!state.ready);
    adxl345_task();
    query(1, 0);
    assert(state.ready);
    advance(1499);
    adxl345_task();
    query(1, 0);
    assert(state.ready && now - state.sample_clock == 1999);
    advance(1);
    adxl345_task();
    query(1, 0);
    assert(!state.ready && now - state.sample_clock == 2000);
    assert(!state.last_unquiet);
    quiet_window();
    assert(state.last_unquiet == 10);
    // Rebuild the window after even a subthreshold excursion.
    sample(-67);
    query(1, 0);
    assert(!state.quiet && !state.ready);
    assert(state.last_unquiet == 18);
    quiet_window();
    assert(state.last_unquiet == 18);
    // A partial run is still active but must not be admitted.
    for (int i = 1; i < 4; i++) {
        sample(i & 1 ? 50 : -150);
        query(1, 0);
        assert(!state.quiet && !state.ready);
        assert(state.last_unquiet == state.samples);
    }
    quiet_window();
    assert(state.last_unquiet == 29);
    command_trsync_trigger((uint32_t[]){TS, 2});
    query(1, 2);
    assert(!state.ready && state.last_unquiet == 29);
    start(25000);
    arm(2, 1);
    query(2, 0);
    assert(!state.ready && !state.samples && !state.quiet);
    assert(!state.last_unquiet);
    sample(-50);
    advance(1500);
    sample(-50);
    query(2, 0);
    assert(state.last_unquiet == 2 && state.quiet == 1);

    reset();
    start(25000);
    command_adxl345_guard((uint32_t[]){AX, TS, 1, -50, 60, 2});
    for (int i = 0; i < 8; i++)
        sample(-36);
    query(1, 0);
    assert(state.ready);
    sample(-35);
    query(1, 0);
    assert(!state.ready && !state.quiet);
}

static void
check_offsets(void)
{
    for (int reg = 0x1e; reg <= 0x20; reg++) {
        reset();
        start(25000);
        chip.reg[reg] = 0xff;
        arm(1, 2);
        query(1, 5);
        assert(state.fault == 1 && !bypassed && offset_reads == 1);
        reset();
        start(25000);
        arm(1, 2);
        settle(1);
        sample(50);
        chip.reg[reg] = 1;
        sample(-150);
        query(1, 5);
        assert(state.fault == 1 && state.samples == 5 && offset_reads == 7);

        reset();
        start(25000);
        arm(1, 2);
        quiet_window();
        chip.reg[reg] = 0x80;
        query(1, 5);
        assert(state.fault == 1 && state.samples == 8 && !state.ready);
    }
    reset();
    start(25000);
    arm(1, 2);
    quiet_window();
    chip.reg[0x39] = 2;
    query(1, 5);
    assert(state.fault == 2 && !state.ready);

    reset();
    start(25000);
    arm(1, 2);
    quiet_window();
    irq_disable();
    spi_violation(spi_arg);
    irq_enable();
    query(1, 5);
    assert(state.fault == 1 && !state.ready);

    reset();
    start(4250);
    arm(1, 2);
    quiet_window();
    offset_delay = 300;
    chip.reg[0x20] = 1;
    query(1, 4);
    assert(!state.ready && state.clock == now - 50);
}

static void
check_timeouts(void)
{
    reset();
    start(25000);
    arm(1, 1);
    advance(3999);
    query(1, 0);
    advance(1);
    query(1, 5);
    assert(state.fault == 4 && state.clock == now);
    adxl345_task();
    assert(!reads);
    reset();
    start(25000);
    arm(1, 1);
    settle(1);
    delay_us = 4500;
    sample(300);
    query(1, 5);
    assert(state.fault == 4 && state.samples == 4);
    assert(state.clock == now - 1000 && state.z == -50);
    reset();
    start(2750);
    arm(1, 1);
    settle(1);
    delay_us = 300;
    sample(300);
    query(1, 4);
    assert(state.samples == 4 && state.clock == now - 50 && state.z == -50);
    delay_us = 0;
    command_trsync_trigger((uint32_t[]){TS, 2});
    start(25000);
    arm(2, 1);
    adxl345_task();
    query(2, 0);
    advance(500);
    command_trsync_trigger((uint32_t[]){TS, 2});
    adxl345_task();
    query(2, 2);
    assert(reads == 5);
}

static void
check_foreign(void)
{
    // No real Z hit, even if a competing trigger sends the hit reason.
    const int reasons[] = {0, 1, 5};
    for (unsigned i = 0; i < ARRAY_SIZE(reasons); i++) {
        reset();
        start(25000);
        arm(1, 2);
        settle(1);
        sample(300);
        advance(500);
        int reason = reasons[i];
        command_trsync_trigger((uint32_t[]){TS, reason});
        adxl345_task();
        command_query_adxl345_guard((uint32_t[]){AX});
        assert(stopped == 15 && stop_reason == reason && !state.active);
        assert(state.reason == reason && state.fault == 5);
        assert(state.samples == 5 && state.clock == now);
    }
}

static void
check_ownership(void)
{
    reset();
    start(25000);
    command_query_adxl345((uint32_t[]){AX, 500});
    sample(-512);
    assert(accel.sb.data_count == 5 && reads == 1);
    advance(500);
    command_query_adxl345((uint32_t[]){AX, 0});
    arm(1, 1);
    adxl345_task();
    query(1, 0);
    assert(!state.samples && reads == 1);
    settle(1);
    sample(51);
    query(1, 1);
    command_query_adxl345((uint32_t[]){AX, 500});
    sample(19);
    assert(accel.sb.data_count == 5 && reads == 7);
    query(1, 1);
    assert(state.samples == 5 && state.z == 51);

    // Shutdown between the IRQ wakeup and the SPI task.
    reset();
    start(25000);
    arm(1, 1);
    advance(500);
    irq_disable();
    timers = NULL;
    trsync_shutdown();
    adxl345_guard_shutdown();
    irq_enable();
    adxl345_task();
    assert(!accel.guard.active && !accel.guard.pending && !reads);
    assert(!sync_obj.signals && !timers);
}

static void
check_rejections(void)
{
    reset();
    reject(command_config_adxl345, (uint32_t[]){ALIAS, SPI});
    uint32_t invalid[][6] = {
        {AX, TS, 0, 0, 100, 1}, {AX, TS, 1, 0, 0, 1},
        {AX, TS, 1, 0, 4096, 1}, {AX, TS, 1, 0, 100, 0},
        {AX, TS, 1, 0, 100, 5}, {AX, TS, 1, -4097, 100, 1},
        {AX, TS, 1, 4096, 100, 1},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(invalid); i++) {
        reset();
        start(25000);
        reject(command_adxl345_guard, invalid[i]);
    }
    uint32_t valid[] = {AX, TS, 1, 0, 100, 1};
    reset();
    reject(command_adxl345_guard, valid);
    reset();
    start(0);
    reject(command_adxl345_guard, valid);
    reset();
    command_trsync_start((uint32_t[]){TS, now + 7500, 7500, 1});
    command_trsync_set_timeout((uint32_t[]){TS, now + 25000});
    reject(command_adxl345_guard, valid);
    reset();
    start(25000);
    arm(1, 1);
    reject(command_adxl345_guard, (uint32_t[]){AX, TS, 2, 0, 100, 1});
    reset();
    start(25000);
    arm(1, 1);
    reject(command_trsync_start, (uint32_t[]){TS, now + 7500, 7500, 4});
    reset();
    start(25000);
    arm(1, 1);
    settle(1);
    sample(300);
    reject(command_trsync_start, (uint32_t[]){TS, now + 7500, 7500, 4});
    reset();
    start(25000);
    arm(1, 1);
    advance(4000);
    query(1, 5);
    reject(command_trsync_start, (uint32_t[]){TS, now + 7500, 7500, 4});
    reset();
    start(2500);
    arm(1, 1);
    advance(2500);
    query(1, 4);
    reject(command_trsync_start, (uint32_t[]){TS, now + 7500, 7500, 4});
    reset();
    start(25000);
    arm(1, 1);
    settle(1);
    sample(300);
    command_trsync_trigger((uint32_t[]){TS, 2});
    start(25000);
    reject(command_adxl345_guard, valid);
    reset();
    start(25000);
    arm(1, 1);
    reject(command_query_adxl345, (uint32_t[]){AX, 500});
    reset();
    start(25000);
    arm(1, 1);
    reject(command_query_adxl345_status, (uint32_t[]){AX});
    reset();
    start(25000);
    command_query_adxl345((uint32_t[]){AX, 500});
    reject(command_adxl345_guard, valid);
}

int
main(void)
{
    check_warmup();
    check_detection();
    check_faults();
    check_runtime_config();
    check_quiet();
    check_offsets();
    check_timeouts();
    check_foreign();
    check_ownership();
    check_rejections();
    puts("ADXL345 guard and trsync checks passed");
    return 0;
}
