// Exercise the SPI command layer with and without the F042 trial policy.
//
// Copyright (C) 2026  ANYRAID-KLIPPER contributors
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
#define CONFIG_WANT_SOFTWARE_SPI 0
#undef DECL_CTR
#define DECL_CTR(request)
#include "spicmds.c"

static struct {
    void *type;
    union { max_align_t align; uint8_t data[64]; };
} objects[4];
static uint8_t payload[9];
static int calls, assertions, faults, reply_len;
static irqstatus_t masked;
static jmp_buf trap;
static int rejecting;

void *
oid_alloc(uint8_t oid, void *type, uint16_t size)
{
    assert(oid < 4 && !objects[oid].type && size <= 64);
    objects[oid].type = type;
    return objects[oid].data;
}

void *
oid_lookup(uint8_t oid, void *type)
{
    assert(oid < 4 && objects[oid].type == type);
    return objects[oid].data;
}

void *
oid_next(uint8_t *i, void *type)
{
    while (++*i < 4)
        if (objects[*i].type == type)
            return oid_lookup(*i, type);
    return NULL;
}

uint8_t
ctr_lookup_static_string(const char *s)
{
    assert(!strcmp(s, "Invalid spi config"));
    return 1;
}

void
sched_shutdown(uint_fast8_t reason)
{
    assert(rejecting && reason == 1);
    longjmp(trap, 1);
}

#define REJECT(call) do {                       \
    rejecting = 1;                              \
    if (!setjmp(trap)) {                        \
        call;                                   \
        assert(0 && "Expected shutdown");       \
    }                                           \
    rejecting = 0;                              \
} while (0)

irqstatus_t irq_save(void) { irqstatus_t old = masked; masked = 1; return old; }
void irq_restore(irqstatus_t old) { masked = old; }
void *command_decode_ptr(uint32_t v) { assert(!v); return payload; }

const struct command_encoder *
ctr_lookup_encoder(const char *fmt)
{
    assert(!strcmp(fmt, "spi_transfer_response oid=%c response=%*s"));
    return NULL;
}

void
command_sendf(const struct command_encoder *ce, ...)
{
    va_list args;
    va_start(args, ce);
    assert(va_arg(args, int) == 0);
    reply_len = va_arg(args, int);
    assert(va_arg(args, uint8_t*) == payload);
    va_end(args);
}

struct gpio_out
gpio_out_setup(uint8_t pin, uint8_t value)
{
    assert(pin == 3 && value == 1);
    return (struct gpio_out){ pin };
}

void
gpio_out_write(struct gpio_out pin, uint8_t value)
{
    assert(pin.pin == 3);
    if (!value)
        assertions++;
}

struct spi_config
spi_setup(uint32_t bus, uint8_t mode, uint32_t rate)
{
    assert(bus == 1 && mode == 3 && rate == 1000000);
    return (struct spi_config){ bus };
}

void spi_prepare(struct spi_config cfg) { assert(cfg.cfg == 1); }

void
spi_transfer(struct spi_config cfg, uint8_t rx, uint8_t len, uint8_t *data)
{
    assert(cfg.cfg == 1 && len > 0 && data && calls < assertions);
    calls++;
}

static void
violation(void *arg)
{
    assert(masked && arg == &faults);
    faults++;
    spidev_guard_stop(spidev_oid_lookup(0));
}

static struct spidev_s *
setup(void)
{
    memset(objects, 0, sizeof(objects));
    command_config_spi((uint32_t[]){0, 3, 0});
    command_spi_set_bus((uint32_t[]){0, 1, 3, 1000000});
    return spidev_oid_lookup(0);
}

int
main(void)
{
    struct spidev_s *spi = setup();
    uint32_t raw[] = {0, 2, 0};
    uint32_t alias[] = {1, 3, 0};
    payload[0] = 0x2c;
    payload[1] = 13;
    command_spi_send(raw);
    payload[0] = 0x80;
    command_spi_transfer(raw);
    assert(calls == 2 && reply_len == 2);
    spidev_guard_start(spi, violation, &faults);
    REJECT(spidev_guard_start(spi, violation, &faults));
    REJECT(command_config_spi(alias));
    assert(!objects[1].type);
    spidev_guard_transfer(spi, 1, 2, payload);
    assert(calls == 3 && !faults);
    command_spi_transfer(raw);
    assert(reply_len == 0 && faults == 1 && !masked);
    payload[0] = 0x20;
    spidev_guard_start(spi, violation, &faults);
    command_spi_send(raw);
    assert(faults == 2);
    spidev_guard_start(spi, violation, &faults);
    command_spi_transfer(raw);
    assert(reply_len == 0 && faults == 3);
    spidev_guard_start(spi, violation, &faults);
    spidev_transfer(spi, 0, 2, payload);
    assert(faults == 4 && !masked);
    spidev_guard_start(spi, violation, &faults);
    spidev_shutdown();
    assert(!spi->violation && calls == 3 && assertions == calls);
#if CONFIG_STM32F042_PROBE_TRIAL
    REJECT(command_config_spi(alias));
    REJECT(command_spi_send(raw));
    REJECT(command_spi_transfer(raw));
    payload[0] = 0x5d; // A burst beginning before the offset registers
    REJECT(command_spi_send(((uint32_t[]){0, 5, 0})));
    REJECT(command_spi_transfer(((uint32_t[]){0, 0, 0})));
    payload[0] = 0x31;
    payload[1] = 0x8b; // self test
    REJECT(command_spi_send(raw));
    payload[0] = 0x2e;
    payload[1] = 0xff; // enable interrupts
    REJECT(command_spi_send(raw));
    payload[0] = 0x2d;
    REJECT(command_spi_send(((uint32_t[]){0, 3, 0})));
    memset(objects, 0, sizeof(objects));
    REJECT(command_config_spi(((uint32_t[]){0, 3, 1})));
    REJECT(command_config_spi(((uint32_t[]){0, 4, 0})));
    command_config_spi((uint32_t[]){0, 3, 0});
    REJECT(command_spi_set_bus(((uint32_t[]){0, 2, 3, 1000000})));
    REJECT(command_spi_set_bus(((uint32_t[]){0, 1, 0, 1000000})));
    REJECT(command_spi_set_bus(((uint32_t[]){0, 1, 3, 1000001})));
    assert(calls == 3 && assertions == calls);
#else
    command_config_spi(alias);
    REJECT(spidev_guard_start(spi, violation, &faults));
    spi = setup();
    command_config_spi_without_cs(alias);
    REJECT(spidev_guard_start(spi, violation, &faults));
    spi = setup();
    uint32_t sd[] = {1, 0, 2, 0};
    spidev_guard_start(spi, violation, &faults);
    REJECT(command_config_spi_shutdown(sd));
    spidev_shutdown();
    assert(calls == 3 && assertions == calls);
    command_config_spi_shutdown(sd);
    REJECT(spidev_guard_start(spi, violation, &faults));
    spidev_shutdown();
    assert(calls == 4 && assertions == calls);
#endif
    printf("SPI isolation passed (trial=%d)\n", CONFIG_STM32F042_PROBE_TRIAL);
    return 0;
}
