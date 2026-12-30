// Offline execution of the actual ADXL345 guard, trsync and stepper code.
// GPIO, OID storage, queue allocation, timer scheduling and SPI are models.
// Four real stepper callbacks share a local trigger with four test witnesses.
// No physical outputs, host propagation or mechanics are modeled.
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#define main guard_self_test
#include "guard.c"
#undef main

#define CONFIG_CLOCK_FREQ 1000000
#define CONFIG_INLINE_STEPPER_HACK 0
static void *motor_lookup(uint8_t, void *);
static void *motor_alloc(uint8_t, void *, uint16_t);
static void *motor_next(uint8_t *, void *);
#define oid_lookup motor_lookup
#define oid_alloc motor_alloc
#define oid_next motor_next
#include "stepper.c"
#undef oid_lookup
#undef oid_alloc
#undef oid_next

enum { FIRST = 8, N = 4, POOL = 16 };
static struct stepper motor[N];
static struct stepper_move moves[POOL];
static int used[POOL], live, pin[2*N], pulses[N], writes[N];
static const int mode[N] = {0, 1, -1, 0};

static void *
motor_lookup(uint8_t oid, void *type)
{
    assert(type == command_config_stepper && oid >= FIRST && oid < FIRST + N);
    return &motor[oid - FIRST];
}

static void *
motor_alloc(uint8_t oid, void *type, uint16_t size)
{
    assert(size == sizeof(*motor));
    return memset(motor_lookup(oid, type), 0, size);
}

static void *
motor_next(uint8_t *i, void *type)
{
    *i = *i == UINT8_MAX ? FIRST : *i + 1;
    return *i < FIRST + N ? motor_lookup(*i, type) : NULL;
}

struct gpio_out
gpio_out_setup(uint8_t id, uint8_t val)
{
    assert(id < 2*N);
    pin[id] = !!val;
    return (struct gpio_out){id};
}

void
gpio_out_toggle_noirq(struct gpio_out g)
{
    int i = g.pin / 2;
    assert(masked && i < N);
    pin[g.pin] ^= 1;
    if (!(g.pin & 1) && (mode[i] < 0 || pin[g.pin] != mode[i]))
        pulses[i]++;
}

void
gpio_out_write(struct gpio_out g, uint8_t val)
{
    assert(masked && g.pin < 2*N);
    pin[g.pin] = !!val;
    if (g.pin & 1)
        writes[g.pin/2]++;
}

void *
move_alloc(void)
{
    for (int i = 0; i < POOL; i++)
        if (!used[i]) {
            used[i] = 1;
            live++;
            return &moves[i];
        }
    abort();
}

void
move_free(void *p)
{
    ptrdiff_t i = (struct stepper_move *)p - moves;
    assert(masked && i >= 0 && i < POOL && used[i]);
    used[i] = 0;
    live--;
}

void
move_queue_setup(struct move_queue_head *q, int size)
{
    assert(size == sizeof(*moves));
    q->first = q->last = NULL;
}

int move_queue_empty(struct move_queue_head *q) { return !q->first; }
void move_queue_clear(struct move_queue_head *q) { q->first = NULL; }

int
move_queue_push(struct move_node *m, struct move_queue_head *q)
{
    assert(masked);
    int empty = !q->first;
    m->next = NULL;
    if (empty)
        q->first = m;
    else
        q->last->next = m;
    q->last = m;
    return empty;
}

struct move_node *
move_queue_pop(struct move_queue_head *q)
{
    assert(masked && q->first);
    struct move_node *m = q->first;
    q->first = m->next;
    return m;
}

static int
position(int i)
{
    irqstatus_t f = irq_save();
    int32_t pos = stepper_get_position(&motor[i]) - POSITION_BIAS;
    irq_restore(f);
    return pos;
}

static void
check_frozen(int count)
{
    assert(!live && !sync_obj.signals && !masked);
    for (int i = 0; i < N; i++) {
        struct stepper *s = &motor[i];
        assert(!s->count && !s->next_step_time && !s->time.waketime);
        assert(s->flags & SF_NEED_RESET);
        assert(!s->stop_signal.func && move_queue_empty(&s->mq));
        assert(writes[i] == 1 && !pin[2*i+1]);
        assert(mode[i] < 0 || pin[2*i] == mode[i]);
        assert(pulses[i] == count && position(i) == (i & 1 ? count : -count));
        for (struct timer *t = timers; t; t = t->next)
            assert(t != &s->time);
    }
}

static void
run(const char *name, int reason, int fault, int count, int lag)
{
    reset();
    memset(pulses, 0, sizeof(pulses));
    memset(writes, 0, sizeof(writes));
    start(reason == 4 ? (lag ? 4750 : 6750) : 25000);
    for (int i = 0; i < N; i++) {
        uint32_t id = FIRST + i;
        command_config_stepper((uint32_t[]){id, 2*i, 2*i+1, mode[i], 6});
        command_stepper_stop_on_trigger((uint32_t[]){id, TS});
        assert(motor[i].stop_signal.func == stepper_stop);
    }
    arm(1, reason == 1 ? 2 : 1);
    quiet_window();
    assert(state.ready && state.sample_clock == now);
    uint32_t began = now;
    for (int i = 0; i < N; i++) {
        uint32_t id = FIRST + i;
        command_reset_step_clock((uint32_t[]){id, now});
        command_set_next_step_dir((uint32_t[]){id, i & 1});
        command_queue_step((uint32_t[]){id, 100, 100, 0});
        command_set_next_step_dir((uint32_t[]){id, !(i & 1)});
        command_queue_step((uint32_t[]){id, 100, 30, 1});
        command_queue_step((uint32_t[]){id, 140, 20, -1});
        assert(motor[i].count && !move_queue_empty(&motor[i].mq));
    }
    assert(live == 2*N);
    if (reason == 1) {
        sample(50);
        query(1, 0);
        sample(-150);
    } else if (reason == 2) {
        advance(1302);
        command_trsync_trigger((uint32_t[]){TS, 2});
    } else if (fault == 1) {
        chip.reg[0x20] = 1;
        sample(50);
    } else if (lag) {
        delay_us = lag;
        sample(50);
    } else {
        advance(reason == 5 ? 4000 : 2750);
    }
    query(1, reason);
    assert(state.fault == fault);
    assert(!state.ready && state.samples == (reason == 1 ? 10u : 8u));
    check_frozen(count);
    for (int i = 0; i < N; i++)
        command_queue_step((uint32_t[]){FIRST+i, 100, 3, 0});
    advance(50000);
    adxl345_task();
    query(1, reason);
    check_frozen(count);
    printf("%s reason=%d fault=%d simulated_us=%u steps_per_axis=%d"
           " stopped=4 freed=8 late_discarded=4", name, reason, fault,
           (unsigned)(state.clock - began), count);
    for (int i = 0; i < N; i++) {
        uint32_t id = FIRST + i;
        command_reset_step_clock((uint32_t[]){id, now});
        assert(!(motor[i].flags & SF_NEED_RESET));
        command_set_next_step_dir((uint32_t[]){id, 1});
        command_queue_step((uint32_t[]){id, 100, 1, 0});
    }
    advance(1000);
    for (int i = 0; i < N; i++) {
        assert(pulses[i] == count + 1 && !motor[i].count);
        assert(position(i) == (i & 1 ? count : -count) + 1);
    }
    assert(!live);
    puts(" reset_resumed=4");
}

int
main(void)
{
    run("hit", 1, 0, 10, 0);
    run("no_samples", 5, 4, 39, 0);
    run("trsync_expiry", 4, 0, 27, 0);
    run("host_stop", 2, 0, 13, 0);
    run("offset_changed", 5, 1, 5, 0);
    run("expiry_during_spi", 4, 0, 7, 300);
    run("stale_during_spi", 5, 4, 39, 4500);
    return 0;
}
