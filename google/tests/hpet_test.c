/*
 * Unit tests for the timers of the HPET (hw/timer/hpet.c).  An edge-triggered
 * timer with its interrupt disabled must not wake up the main loop, and the
 * guest must not be able to tell.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/timer/hpet.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/cpu-timers.h"

#define TN(n, reg)      (0x100 + (n) * 0x20 + (reg))
#define TICKS_PER_MS    (SCALE_MS / HPET_CLK_PERIOD)
#define PERIOD          (4 * TICKS_PER_MS)      /* Android's 250 Hz */
#define HOUR            (3600 * NANOSECONDS_PER_SECOND)

/* The main loop never runs a timer right on time. */
#define LATENCY         (20 * SCALE_US)

static DeviceState *hpet;
static const MemoryRegionOps *hpet_ops;
static int64_t now_ns;
static int64_t ns_per_look;     /* passes whenever hpet.c reads the clock */
static int wakeups;
static int irqs[HPET_NUM_IRQ_ROUTES];
static int irq_level[HPET_NUM_IRQ_ROUTES];
static int64_t last_irq_ns;

/* What hpet.c needs from the rest of the system emulator */

const VMStateInfo vmstate_info_uint8;
const VMStateInfo vmstate_info_uint64;
const VMStateInfo vmstate_info_timer;
AddressSpace address_space_memory;

void address_space_stl_le(AddressSpace *as, hwaddr addr, uint32_t val,
                          MemTxAttrs attrs, MemTxResult *result)
{
    g_assert_not_reached();
}

void memory_region_init_io(MemoryRegion *mr, Object *owner,
                           const MemoryRegionOps *ops, void *opaque,
                           const char *name, uint64_t size)
{
    hpet_ops = ops;
}

void memory_region_enable_lockless_io(MemoryRegion *mr)
{
}

void sysbus_init_mmio(SysBusDevice *dev, MemoryRegion *memory)
{
}

static void irq_handler(void *opaque, int n, int level)
{
    if (level) {
        irqs[n]++;
        last_irq_ns = now_ns;
    }
    irq_level[n] = level;
}

void sysbus_init_irq(SysBusDevice *dev, qemu_irq *p)
{
    static int n;

    *p = qemu_allocate_irq(irq_handler, NULL, n++);
}

static const TypeInfo sysbus_device_info = {
    .name = TYPE_SYS_BUS_DEVICE,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(SysBusDevice),
    .class_size = sizeof(SysBusDeviceClass),
    .abstract = true,
};

int64_t cpus_get_virtual_clock(void)
{
    now_ns += ns_per_look;
    return now_ns;
}

void cpus_set_virtual_clock(int64_t new_time)
{
    g_assert_not_reached();
}

/* Lets @ns pass and runs the timers that expire. */
static void advance(int64_t ns)
{
    int64_t end = now_ns + ns;

    while ((ns = qemu_clock_deadline_ns_all(QEMU_CLOCK_VIRTUAL,
                                            QEMU_TIMER_ATTR_ALL)) >= 0 &&
           now_ns + ns + LATENCY <= end) {
        now_ns += ns + LATENCY;
        qemu_clock_run_timers(QEMU_CLOCK_VIRTUAL);
        wakeups++;
    }
    now_ns = end;
}

static uint64_t reg_read(hwaddr addr)
{
    return hpet_ops->read(hpet, addr, 8);
}

static void reg_write(hwaddr addr, uint64_t value)
{
    hpet_ops->write(hpet, addr, value, 8);
}

/* Resets the device and starts the main counter at 0. */
static void start(uint64_t config)
{
    device_cold_reset(hpet);
    reg_write(HPET_CFG, HPET_CFG_ENABLE | config);
    advance(SCALE_MS);
    memset(irqs, 0, sizeof(irqs));
    wakeups = 0;
}

/* Programs timer @n like Linux does and returns the first match. */
static uint64_t start_periodic(int n, uint64_t config, uint64_t period)
{
    uint64_t cmp = reg_read(HPET_COUNTER) + period;

    reg_write(TN(n, HPET_TN_CFG), config | HPET_TN_PERIODIC | HPET_TN_SETVAL);
    reg_write(TN(n, HPET_TN_CMP), cmp);
    reg_write(TN(n, HPET_TN_CMP), period);
    return cmp;
}

/* The first match of a periodic timer that is not over yet */
static uint64_t next_match(uint64_t cmp, uint64_t period)
{
    uint64_t counter = reg_read(HPET_COUNTER);

    while (cmp < counter) {
        cmp += period;
    }
    return cmp;
}

/* The first tick of Android, until it changes over to the local APIC timer */
static void test_silent(void)
{
    uint64_t cmp, cfg;

    start(HPET_CFG_LEGACY);
    cmp = start_periodic(0, HPET_TN_ENABLE | HPET_TN_32BIT, PERIOD);
    advance(NANOSECONDS_PER_SECOND + SCALE_MS);
    g_assert_cmpint(irqs[0], ==, 250);
    g_assert_cmpint(wakeups, ==, 250);

    cfg = reg_read(TN(0, HPET_TN_CFG));
    reg_write(TN(0, HPET_TN_CFG), cfg & ~HPET_TN_ENABLE);
    wakeups = 0;
    advance(HOUR);
    g_assert_cmpint(irqs[0], ==, 250);
    g_assert_cmpint(wakeups, ==, 0);
    cmp = next_match(cmp, PERIOD);
    g_assert_cmpuint(reg_read(TN(0, HPET_TN_CMP)), ==, (uint32_t)cmp);

    /* It goes on at the next match, and with one interrupt per period. */
    advance(HOUR);
    cmp = next_match(cmp, PERIOD);
    reg_write(TN(0, HPET_TN_CFG), cfg);
    advance((cmp - reg_read(HPET_COUNTER)) * HPET_CLK_PERIOD - SCALE_US);
    g_assert_cmpint(irqs[0], ==, 250);
    advance(SCALE_US + LATENCY);
    g_assert_cmpint(irqs[0], ==, 251);
    g_assert_cmpint(last_irq_ns, ==, now_ns);
    advance(NANOSECONDS_PER_SECOND);
    g_assert_cmpint(irqs[0], ==, 501);
}

/* Everything that depends on the comparator of a silent timer */
static void test_comparator(void)
{
    uint64_t cmp;

    start(0);
    cmp = start_periodic(1, 0, PERIOD);
    advance(HOUR);

    /* A new period counts from the last match with the old one. */
    cmp = next_match(cmp, PERIOD);
    reg_write(TN(1, HPET_TN_CMP), PERIOD * 3);
    advance(HOUR);
    cmp = next_match(cmp, PERIOD * 3);
    g_assert_cmpuint(reg_read(TN(1, HPET_TN_CMP)), ==, cmp);

    /* A one-shot timer keeps the comparator. */
    advance(HOUR);
    cmp = next_match(cmp, PERIOD * 3);
    reg_write(TN(1, HPET_TN_CFG), 0);
    advance(HOUR);
    g_assert_cmpuint(reg_read(TN(1, HPET_TN_CMP)), ==, cmp);

    /* So does a halted main counter. */
    reg_write(TN(1, HPET_TN_CFG), HPET_TN_PERIODIC);
    advance(HOUR);
    cmp = next_match(cmp, PERIOD * 3);
    reg_write(HPET_CFG, 0);
    advance(HOUR);
    g_assert_cmpuint(reg_read(TN(1, HPET_TN_CMP)), ==, cmp);
    reg_write(HPET_CFG, HPET_CFG_ENABLE);
    advance(HOUR);
    cmp = next_match(cmp, PERIOD * 3);
    g_assert_cmpuint(reg_read(TN(1, HPET_TN_CMP)), ==, cmp);
    g_assert_cmpint(wakeups, ==, 0);
}

/*
 * The timer matches while the guest writes a register.  If a 32-bit timer
 * misses that, the next match is 43 s away.
 */
static void test_match_during_write(void)
{
    uint64_t cfg = HPET_TN_PERIODIC | HPET_TN_32BIT;
    int i;

    for (i = 0; i < 20; i++) {
        uint64_t cmp;

        /* The timer is enabled. */
        start(0);
        cmp = start_periodic(0, HPET_TN_32BIT, PERIOD);
        advance((cmp - reg_read(HPET_COUNTER) - i) * HPET_CLK_PERIOD);
        ns_per_look = 5 * HPET_CLK_PERIOD;
        reg_write(TN(0, HPET_TN_CFG), cfg | HPET_TN_ENABLE);
        ns_per_look = 0;
        advance(5 * SCALE_MS);
        g_assert_cmpint(irqs[0], >=, 1);

        /* The main counter is halted and started again. */
        start(0);
        cmp = start_periodic(0, HPET_TN_32BIT, PERIOD);
        advance((cmp - reg_read(HPET_COUNTER) - i) * HPET_CLK_PERIOD);
        ns_per_look = 5 * HPET_CLK_PERIOD;
        reg_write(HPET_CFG, 0);
        reg_write(TN(0, HPET_TN_CFG), cfg | HPET_TN_ENABLE);
        reg_write(HPET_CFG, HPET_CFG_ENABLE);
        ns_per_look = 0;
        advance(5 * SCALE_MS);
        g_assert_cmpint(irqs[0], >=, 1);
    }
}

/* A level-triggered timer sets its status bit even with ENABLE clear. */
static void test_level(void)
{
    start(0);
    start_periodic(2, HPET_TN_TYPE_LEVEL | 16 << HPET_TN_INT_ROUTE_SHIFT,
                   PERIOD);
    advance(NANOSECONDS_PER_SECOND + SCALE_MS);
    g_assert_cmpint(wakeups, ==, 250);
    g_assert_cmphex(reg_read(HPET_STATUS), ==, 1 << 2);
    reg_write(HPET_STATUS, 1 << 2);
    g_assert_cmphex(reg_read(HPET_STATUS), ==, 0);
    advance(4 * SCALE_MS);
    g_assert_cmphex(reg_read(HPET_STATUS), ==, 1 << 2);
    g_assert_cmpint(irqs[16], ==, 0);

    reg_write(HPET_STATUS, 1 << 2);
    start_periodic(2, HPET_TN_ENABLE | HPET_TN_TYPE_LEVEL |
                   16 << HPET_TN_INT_ROUTE_SHIFT, PERIOD);
    advance(5 * SCALE_MS);
    g_assert_cmpint(irq_level[16], ==, 1);
    device_cold_reset(hpet);
    g_assert_cmphex(reg_read(HPET_STATUS), ==, 0);
    g_assert_cmpint(irq_level[16], ==, 0);
}

/* Older versions need a pending timer, this one must stop it again. */
static void test_migration(void)
{
    const VMStateDescription *vmsd = DEVICE_GET_CLASS(hpet)->vmsd;
    uint64_t cmp;

    start(0);
    cmp = start_periodic(0, HPET_TN_32BIT, PERIOD);
    advance(HOUR + SCALE_MS);
    cmp = next_match(cmp, PERIOD);
    g_assert_cmpint(vmsd->pre_save(hpet), ==, 0);
    g_assert_cmpint(qemu_clock_deadline_ns_all(QEMU_CLOCK_VIRTUAL,
                                               QEMU_TIMER_ATTR_ALL), ==,
                    (cmp - reg_read(HPET_COUNTER)) * HPET_CLK_PERIOD);
    g_assert_cmpint(vmsd->post_load(hpet, vmsd->version_id), ==, 0);
    advance(HOUR);
    g_assert_cmpint(wakeups, ==, 1);
    cmp = next_match(cmp, PERIOD);
    g_assert_cmpuint(reg_read(TN(0, HPET_TN_CMP)), ==, (uint32_t)cmp);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    module_call_init(MODULE_INIT_QOM);
    type_register_static(&sysbus_device_info);
    qemu_init_main_loop(&error_abort);
    qemu_clock_enable(QEMU_CLOCK_VIRTUAL, true);

    hpet = qdev_new(TYPE_HPET);
    object_property_add_child(object_get_root(), "hpet", OBJECT(hpet));
    qdev_prop_set_uint32(hpet, HPET_INTCAP, 0xff0104);
    qdev_realize(hpet, NULL, &error_abort);

    g_test_add_func("/hpet/silent", test_silent);
    g_test_add_func("/hpet/comparator", test_comparator);
    g_test_add_func("/hpet/match-during-write", test_match_during_write);
    g_test_add_func("/hpet/level", test_level);
    g_test_add_func("/hpet/migration", test_migration);
    return g_test_run();
}
