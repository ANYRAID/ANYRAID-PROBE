// LDC1612 trial and ordinary firmware paths with a read-to-clear STATUS.
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include "command.h"

#ifdef NDEBUG
#error "These tests require assertions"
#endif
#ifndef CONFIG_STM32F042_PROBE_TRIAL
#define CONFIG_STM32F042_PROBE_TRIAL 1
#endif
#define CONFIG_WANT_TRIGGER_ANALOG 1
#define CONFIG_WANT_SOFTWARE_I2C 0
#undef DECL_CTR
#define DECL_CTR(request)
#undef DECL_CTR_INT
#define DECL_CTR_INT(request, count, ...)
#undef sendf
#define sendf(fmt, args...) response(fmt, args)
void response(const char *fmt, int oid, int a, int b, int c, uint32_t d);
#include "sensor_ldc1612.c"

static struct ldc1612 ld;
static struct i2cdev_s dev;
static uint16_t error_config;
static uint16_t status;
static uint32_t word, sample;
static int updates, faults, reject_bits, bad_reg;
static int allocations, buses, accesses, reply, bytes;
static int armed, frames, tail, stopped, stream, overflows, errors;
static jmp_buf trap;

void *oid_lookup(uint8_t oid, void *type)
{
    if (type == command_config_ldc1612)
        return &ld;
    return &dev;
}
void *oid_alloc(uint8_t oid, void *type, uint16_t size)
{
    if (type == command_config_ldc1612)
        allocations++;
    else
        buses++;
    return oid_lookup(oid, type);
}
void *oid_next(uint8_t *i, void *type)
{
    int n = type == command_config_ldc1612 ? allocations : buses;
    return n ? oid_lookup(0, type) : NULL;
}
uint8_t ctr_lookup_static_string(const char *s) { return 1; }
void sched_shutdown(uint_fast8_t code) { longjmp(trap, 1); }
struct trigger_analog *trigger_analog_oid_lookup(uint8_t oid) { return NULL; }
struct gpio_in gpio_in_setup(uint8_t pin, int8_t pu)
{
    return (struct gpio_in){0};
}
uint8_t gpio_in_read(struct gpio_in g) { return 0; }
void irq_disable(void) {}
void irq_enable(void) {}
void sched_add_timer(struct timer *t) { armed = 1; }
void sched_del_timer(struct timer *t) { armed = 0; }
void sched_wake_task(struct task_wake *w) {}
uint8_t sched_check_wake(struct task_wake *w) { return 0; }
uint32_t timer_read_time(void) { return 0; }
void sensor_bulk_reset(struct sensor_bulk *sb)
{
    memset(sb, 0, sizeof(*sb));
    frames = tail = stopped = 0;
}
void sensor_bulk_report(struct sensor_bulk *sb, uint8_t oid)
{
    assert(oid == 3 && !stopped && sb->sequence == frames);
    assert(sb->data_count && sb->data_count <= 48 && !(sb->data_count % 4));
    frames++;
    tail = sb->data_count;
    sb->sequence++;
    sb->data_count = 0;
}
void sensor_bulk_status(struct sensor_bulk *sb, uint8_t oid, uint32_t time1
                        , uint32_t ticks, uint32_t fifo) {}

struct i2c_config i2c_setup(uint32_t bus, uint32_t rate, uint8_t addr)
{
    assert(bus == 0 && rate == 400000 && addr == 42);
    return (struct i2c_config){0};
}
int i2c_write(struct i2c_config cfg, uint8_t len, uint8_t *data)
{
    accesses++;
    return 0;
}
int
i2c_read(struct i2c_config cfg, uint8_t reg_len, uint8_t *reg
         , uint8_t len, uint8_t *d)
{
    accesses++;
    assert(reg_len == 1 && len == 2);
    if (CONFIG_STM32F042_PROBE_TRIAL && !ld.rest_ticks)
        assert(!armed);
    if (*reg == bad_reg)
        return I2C_BUS_NACK;
    uint16_t result;
    if (*reg == REG_ERROR_CONFIG)
        result = error_config;
    else if (*reg == REG_STATUS) {
        result = status;
        status &= STATUS_UNREADCONV0;
    } else {
        assert(*reg == REG_DATA0_MSB || *reg == REG_DATA0_LSB);
        result = *reg == REG_DATA0_MSB ? word >> 16 : word;
    }
    d[0] = result >> 8;
    d[1] = result;
    return 0;
}

void *command_decode_ptr(uint32_t p)
{
    static uint8_t data[] = { REG_STATUS, 0, 0 };
    return data;
}

#undef sendf
#define sendf(fmt, oid, err, len, data) \
    do { reply = err; bytes = len; } while (0)
#include "i2ccmds.c"

void
response(const char *fmt, int oid, int a, int b, int c, uint32_t d)
{
    assert(oid == 3);
    if (strstr(fmt, "ldc1612_stopped")) {
        assert(!armed && !stopped && b == frames && !ld.sb.data_count);
        assert(dev.flags & IF_STREAMING);
        stopped++;
        stream = a;
        overflows = c;
        errors = d;
        return;
    }
    assert(strstr(fmt, "ldc1612_rejected"));
    assert(a == ld.sb.sequence && b == ld.sb.data_count / 4 && d == word);
    assert(!reject_bits && c);
    reject_bits = c;
}

void
trigger_analog_update(struct trigger_analog *ta, int32_t value)
{
    updates++;
    sample = value;
}

void
trigger_analog_note_error(struct trigger_analog *ta, uint8_t code)
{
    faults++;
}

static void
prepare(uint32_t raw, uint16_t errors)
{
    memset(&ld, 0, sizeof(ld));
    ld.i2c = &dev;
    ld.rest_ticks = 60000;
    ld.sb.sequence = 9;
    ld.sb.data_count = 4;
    word = raw;
    status = STATUS_UNREADCONV0 | errors;
    bad_reg = -1;
    updates = faults = reject_bits = 0;
}

static void
read_sample(uint32_t expected, int valid)
{
    ldc1612_query(&ld, 3);
    assert(ld.sb.data_count == 8);
    for (int i = 0; i < 4; i++)
        assert(ld.sb.data[7-i] == (uint8_t)(expected >> (8*i)));
    assert(updates == valid && !!faults == !valid);
    if (valid)
        assert(sample == (word & 0x0fffffff));
}

static void
reject(void (*cmd)(uint32_t *), uint32_t *args)
{
    if (!setjmp(trap)) {
        cmd(args);
        assert(0 && "Unexpected acceptance");
    }
}

static void
raw_access(int blocked)
{
    int before = accesses;
    reply = bytes = -1;
    command_i2c_transfer((uint32_t[]){1, 1, 0, 2});
    assert(reply == blocked && bytes == (blocked ? 0 : 2));
    reply = bytes = -1;
    command_i2c_transfer((uint32_t[]){1, 3, 0, 0});
    assert(reply == blocked && bytes == 0);
    assert(accesses - before == (blocked ? 0 : 2));
}

static void
check_bus(int strict)
{
    uint32_t bus[] = {1, 0, 400000, 42};
    uint32_t start[] = {3, 60000}, stop[] = {3, 0};
    command_config_i2c((uint32_t[]){1});
    command_config_ldc1612((uint32_t[]){3, 1});
    if (strict) {
        raw_access(1);
        reject(command_query_ldc1612, start);
        reject(command_config_i2c, (uint32_t[]){2});
        reject(command_config_ldc1612, (uint32_t[]){4, 1});
        reject(command_i2c_set_bus, (uint32_t[]){1, 1, 400000, 42});
        reject(command_i2c_set_bus, (uint32_t[]){1, 0, 100000, 42});
        reject(command_i2c_set_bus, (uint32_t[]){1, 0, 400000, 170});
    } else {
        command_config_i2c((uint32_t[]){2});
        command_config_ldc1612((uint32_t[]){4, 1});
    }
    assert(allocations == (strict ? 1 : 2) && buses == allocations);
    command_i2c_set_bus(bus);
    bad_reg = -1;
    raw_access(0);
    if (strict) {
        int before = accesses;
        command_i2c_transfer((uint32_t[]){1, 1, 0, 258});
        assert(reply == I2C_BUS_NACK && !bytes && accesses == before);
        command_i2c_transfer((uint32_t[]){1, 2, 0, 0});
        assert(reply == I2C_BUS_NACK && !bytes && accesses == before);
        reject(command_i2c_set_bus, bus);
        error_config = 0xf801;
        reject(command_query_ldc1612, start);
        command_query_ldc1612(stop);
        error_config = 0xf8fd;
    }
    command_query_ldc1612(start);
    if (strict)
        reject(command_query_ldc1612, start);
    raw_access(strict);
    command_query_ldc1612(stop);
    assert(stopped == strict && stream == strict && !frames && !errors);
    raw_access(0);
}

#if CONFIG_STM32F042_PROBE_TRIAL
static void
check_stop(void)
{
    uint32_t start[] = {3, 60000}, stop[] = {3, 0};
    for (int i = 0; i <= 24; i++) {
        command_query_ldc1612(start);
        status = STATUS_UNREADCONV0;
        word = 42;
        for (int j = 0; j < i; j++)
            ldc1612_query(&ld, 3);
        int count = updates;
        ld.flags |= LDC_PENDING;
        command_query_ldc1612(stop);
        assert(stream == i+2 && stopped == 1 && !errors && !overflows);
        assert(frames == i/12+1 && tail == (i%12+1)*4);
        assert(!(ld.flags & LDC_PENDING) && updates == count);
        int before = accesses;
        command_query_ldc1612(stop);
        assert(accesses == before && stopped == 1);
    }
    // A timing query can read and clear a fault without a new conversion.
    command_query_ldc1612(start);
    status = 0x0400;
    command_query_status_ldc1612(start);
    assert(!status);
    status = 0x0200;
    command_query_ldc1612(stop);
    assert(stopped && !frames && errors == 6);
    command_query_ldc1612(start);
    status = STATUS_UNREADCONV0;
    command_query_ldc1612(stop);
    assert(stopped && !errors && !reject_bits && frames == 1);
    // An alarm appearing after the last poll must taint the tail.
    command_query_ldc1612(start);
    status = STATUS_UNREADCONV0 | 0x0100;
    command_query_ldc1612(stop);
    assert(stopped && errors == 1 && reject_bits == 1 && tail == 4);
    command_query_ldc1612(start);
    status = STATUS_UNREADCONV0;
    word = 0x1000002a;
    ldc1612_query(&ld, 3);
    word = 42;
    command_query_ldc1612(stop);
    assert(stopped && errors == LDC_RAW && tail == 8);
    command_query_ldc1612(start);
    word = 0xffff0001;
    command_query_ldc1612(stop);
    assert(stopped && errors == LDC_INVALID && tail == 4);
    word = 42;
    command_query_ldc1612(start);
    bad_reg = REG_STATUS;
    command_query_status_ldc1612(start);
    bad_reg = -1;
    command_query_ldc1612(stop);
    assert(stopped && errors == LDC_I2C && tail == 4);
    for (int k = 0; k < 3; k++) {
        command_query_ldc1612(start);
        bad_reg = k == 2 ? REG_STATUS : k;
        command_query_ldc1612(stop);
        assert(stopped && errors == LDC_I2C && tail == 4);
        bad_reg = -1;
    }
    command_query_ldc1612(start);
    ld.sb.possible_overflows = UINT16_MAX-1;
    for (int j = 0; j < 3; j++)
        ldc1612_event(&ld.timer);
    command_query_ldc1612(stop);
    assert(stopped && errors == LDC_OVERFLOW && overflows == UINT16_MAX);
}
#endif

int
main(void)
{
    int strict = CONFIG_STM32F042_PROBE_TRIAL;
    uint32_t good = 0x021478ab;
    check_bus(strict);
#if CONFIG_STM32F042_PROBE_TRIAL
    check_stop();
#endif
    for (int i = 0; i < 16; i++) {
        prepare(good | ((uint32_t)i << 28), 0);
        read_sample(word, i == 0 || (i == 1 && !strict));
        assert(!reject_bits);
    }
    uint32_t limits[] = { 0, 1, 0x03ffffff, 0x04000000, 0x0fffffff };
    for (int i = 0; i < ARRAY_SIZE(limits); i++) {
        prepare(limits[i], 0);
        read_sample(word, !strict || (i == 1 || i == 2));
    }
    for (int i = 0; i < 6; i++) {
        uint16_t bit = 0x100 << i;
        for (int timing = 0; timing < 3; timing++) {
            prepare(good, bit);
            if (timing == 1)
                command_query_status_ldc1612((uint32_t[]){3});
            if (timing == 2) {
                status = bit;
                ldc1612_query(&ld, 3);
                assert(ld.sb.data_count == 4);
                status = STATUS_UNREADCONV0;
            }
            if (timing)
                assert(!!faults == strict && !updates);
            read_sample(strict ? 0xffff0000 : good, !strict);
            assert(reject_bits == (strict ? bit >> 8 : 0));
            // The next clean conversion must not inherit the alarm.
            ld.sb.data_count = 4;
            updates = faults = 0;
            read_sample(good, 1);
        }
    }
    prepare(good | 0x10000000, 0x0400);
    read_sample(word, !strict);
    assert(!reject_bits);
    prepare(0xffff1234, 0);
    read_sample(0xffff0000 | SE_INVALID_DATA, 0);
    prepare(good, 0);
    bad_reg = REG_STATUS;
    read_sample(0xffff0000 | SE_I2C_STATUS, 0);
    prepare(good, 0);
    bad_reg = REG_DATA0_LSB;
    read_sample(0xffff0000 | SE_I2C_DATA, 0);
    printf("LDC1612 firmware tests passed (trial=%d)\n", strict);
    return 0;
}
