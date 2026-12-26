/*
 * QEMU Windows Hypervisor Platform accelerator (WHPX)
 *
 * Copyright Microsoft Corp. 2017
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 *
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "host-cpu.h"
#include "system/address-spaces.h"
#include "system/ioport.h"
#include "exec/ram_addr.h"
#ifndef _MSC_VER
#include "strings.h"
#endif
#include <sdkddkver.h>

#include "hw/core/boards.h"
#include "hw/i386/apic_internal.h"
#include "hw/intc/ioapic.h"
#include "emulate/x86_flags.h"
#include "migration/blocker.h"
#include "qapi/error.h"
#include "qapi/qapi-types-common.h"
#include "qapi/qapi-visit-common.h"
#include "qemu/accel.h"
#include "qemu/bitmap.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/queue.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "system/cpu-timers.h"
#include "system/cpus.h"
#include "system/runstate.h"
#include "system/whpx.h"
#if !defined(NTDDI_WIN10_CO)
#include "./whpx-headers/WinHvPlatformDefs.h"
#endif
#include <winerror.h>
#include <winhvemulation.h>
#include <winhvplatform.h>

#include "accel/accel-ops.h"
#include "system/whpx-accel-ops.h"
#include "system/whpx-internal.h"

#define WHPX_CPUID_SIGNATURE 0x40000000
#define WHPX_CPUID_KVM_FEATURES 0x40000001

static const WHV_REGISTER_NAME whpx_register_names[] = {

    /* X64 General purpose registers */
    WHvX64RegisterRax,
    WHvX64RegisterRcx,
    WHvX64RegisterRdx,
    WHvX64RegisterRbx,
    WHvX64RegisterRsp,
    WHvX64RegisterRbp,
    WHvX64RegisterRsi,
    WHvX64RegisterRdi,
    WHvX64RegisterR8,
    WHvX64RegisterR9,
    WHvX64RegisterR10,
    WHvX64RegisterR11,
    WHvX64RegisterR12,
    WHvX64RegisterR13,
    WHvX64RegisterR14,
    WHvX64RegisterR15,
    WHvX64RegisterRip,
    WHvX64RegisterRflags,

    /* X64 Segment registers */
    WHvX64RegisterEs,
    WHvX64RegisterCs,
    WHvX64RegisterSs,
    WHvX64RegisterDs,
    WHvX64RegisterFs,
    WHvX64RegisterGs,
    WHvX64RegisterLdtr,
    WHvX64RegisterTr,

    /* X64 Table registers */
    WHvX64RegisterIdtr,
    WHvX64RegisterGdtr,

    /* X64 Control Registers */
    WHvX64RegisterCr0,
    WHvX64RegisterCr2,
    WHvX64RegisterCr3,
    WHvX64RegisterCr4,
    WHvX64RegisterCr8,

    /* X64 Debug Registers */
    /*
     * WHvX64RegisterDr0,
     * WHvX64RegisterDr1,
     * WHvX64RegisterDr2,
     * WHvX64RegisterDr3,
     * WHvX64RegisterDr6,
     * WHvX64RegisterDr7,
     */

    /* X64 Floating Point and Vector Registers */
    WHvX64RegisterXmm0,
    WHvX64RegisterXmm1,
    WHvX64RegisterXmm2,
    WHvX64RegisterXmm3,
    WHvX64RegisterXmm4,
    WHvX64RegisterXmm5,
    WHvX64RegisterXmm6,
    WHvX64RegisterXmm7,
    WHvX64RegisterXmm8,
    WHvX64RegisterXmm9,
    WHvX64RegisterXmm10,
    WHvX64RegisterXmm11,
    WHvX64RegisterXmm12,
    WHvX64RegisterXmm13,
    WHvX64RegisterXmm14,
    WHvX64RegisterXmm15,
    WHvX64RegisterFpMmx0,
    WHvX64RegisterFpMmx1,
    WHvX64RegisterFpMmx2,
    WHvX64RegisterFpMmx3,
    WHvX64RegisterFpMmx4,
    WHvX64RegisterFpMmx5,
    WHvX64RegisterFpMmx6,
    WHvX64RegisterFpMmx7,
    WHvX64RegisterFpControlStatus,
    WHvX64RegisterXmmControlStatus,

    /* X64 MSRs */
    /*
     * WHvX64RegisterTsc is not part of this set: writing back the value of the
     * last sync would rewind the TSC of one vCPU against the others. See
     * whpx_get_tsc() and whpx_set_tsc().
     */
    WHvX64RegisterEfer,
#ifdef TARGET_X86_64
    WHvX64RegisterKernelGsBase,
#endif
    WHvX64RegisterApicBase,
    /* WHvX64RegisterPat, */
    WHvX64RegisterSysenterCs,
    WHvX64RegisterSysenterEip,
    WHvX64RegisterSysenterEsp,
    WHvX64RegisterStar,
#ifdef TARGET_X86_64
    WHvX64RegisterLstar,
    WHvX64RegisterCstar,
    WHvX64RegisterSfmask,
#endif

    /* Interrupt / Event Registers */
    /*
     * WHvRegisterPendingInterruption,
     * WHvRegisterInterruptState,
     * WHvRegisterPendingEvent0,
     * WHvRegisterPendingEvent1
     * WHvX64RegisterDeliverabilityNotifications,
     */
};

struct whpx_register_set {
    WHV_REGISTER_VALUE values[RTL_NUMBER_OF(whpx_register_names)];
};

struct AccelCPUState {
    WHV_EMULATOR_HANDLE emulator;
    bool window_registered;
    bool interruptable;
    bool ready_for_pic_interrupt;
    uint64_t tpr;
    uint64_t apic_base;
    bool interruption_pending;

    /* Must be the last field as it may have a tail */
    WHV_RUN_VP_EXIT_CONTEXT exit_ctx;
};

bool whpx_allowed;
bool whpx_irqchip_in_kernel;
static bool whpx_in_loadvm = false;
static bool whp_dispatch_initialized = false;
static HMODULE hWinHvPlatform, hWinHvEmulation;
static uint32_t max_vcpu_index;
static WHV_PROCESSOR_XSAVE_FEATURES whpx_xsave_cap;
static bool whpx_invariant_tsc = true;
static char whpx_invariant_tsc_host[64] = "not asked";

static bool whpx_ram_touched(hwaddr pa);

struct whpx_state whpx_global;
struct WHPDispatch whp_dispatch;

static bool whpx_has_xsave(void) {
    return whpx_xsave_cap.XsaveSupport;
}

static bool whpx_has_xsave_supervisor(void) {
    return whpx_xsave_cap.XsaveSupervisorSupport;
}

bool whpx_arch_supports_guest_debug(void) {
    return true;
}

/*
 * CPUID 0x80000007 EDX bit 8, the invariant TSC. Some hosts' hypervisors leave
 * it out (seen on Windows 10 19044 with a Ryzen 7 9700X). A Linux guest with
 * more than one vCPU on an AMD CPU then marks the TSC unstable at boot without
 * measuring it ("TSCs unsynchronized"). There is no kvm-clock on WHPX, so it
 * falls back to the HPET, and every clock read exits to QEMU. The TSCs of the
 * vCPUs do run in step, see whpx_set_tsc(), and the guest still compares them
 * when it brings up each CPU.
 *
 * ANDROID_EMU_WHPX_INVTSC=0 clears the bit instead, which is what those hosts
 * give, for comparison.
 */
static uint32_t whpx_cpuid_80000007_edx(uint64_t default_edx) {
    static int logged;
    uint32_t edx = default_edx & ~(uint64_t)CPUID_APM_INVTSC;

    if (whpx_invariant_tsc) {
        edx |= CPUID_APM_INVTSC;
    }
    if (!qatomic_xchg(&logged, 1)) {
        /* Goldfish filters INFO by default; the launcher captures stderr. */
        fprintf(stderr, "WHPX: invariant TSC: hypervisor %s, partition %s, guest %s\n",
                whpx_invariant_tsc_host, (default_edx & CPUID_APM_INVTSC) ? "on" : "off",
                whpx_invariant_tsc ? "on" : "off (ANDROID_EMU_WHPX_INVTSC=0)");
    }
    return edx;
}

/*
 * The guest's local APICs run in x2APIC mode in the hypervisor. An interrupt to
 * another vCPU is one MSR write then, instead of several accesses to the APIC
 * page that the hypervisor has to decode, so waking a thread on an idle vCPU
 * takes the waker a third less time.
 *
 * Linux uses x2APIC without interrupt remapping only on a hypervisor it knows, so
 * say that we are KVM, but offer none of its features. Upstream QEMU reports KVM
 * for the same reason.
 *
 * ANDROID_EMU_WHPX_X2APIC=0 goes back to xAPIC mode and our own signature.
 */
static bool whpx_x2apic;

/*
 * CPUID 0x80000021 EAX bit 30: the CPU is not affected by SRSO (Speculative
 * Return Stack Overflow) between user and kernel mode. Zen 5 has the bit, but
 * the hypervisor hides it. A Linux guest then takes the CPU for a vulnerable one
 * and uses its default protection, "safe RET", on every return in the kernel: on
 * a Ryzen AI MAX+ 395, a system call takes four times as long, a page fault or a
 * switch between processes twice.
 *
 * The hypervisor hides the bit from the host's CPUID too, so go by the model.
 * These are the models that Linux knows as Zen 5. SRSO_NO, bit 29, is another
 * claim, which Zen 5 does not make.
 */
static uint32_t whpx_cpuid_80000021_eax(uint32_t eax) {
    char vendor[CPUID_VENDOR_SZ + 1];
    int family, model;

    host_cpu_vendor_fms(vendor, &family, &model, NULL);
    if (!strcmp(vendor, CPUID_VENDOR_AMD) && family == 0x1a &&
        (model <= 0x2f || (model >= 0x40 && model <= 0x4f) || (model >= 0x60 && model <= 0x7f))) {
        eax |= CPUID_8000_0021_EAX_SRSO_USER_KERNEL_NO;
    }
    return eax;
}

/*
 * VP support
 */

static struct AccelCPUState* get_whpx_vcpu(CPUState* cpu) {
    return cpu->accel;
}

static WHV_X64_SEGMENT_REGISTER whpx_seg_q2h(const SegmentCache* qs, int v86, int r86) {
    WHV_X64_SEGMENT_REGISTER hs;
    unsigned flags = qs->flags;

    hs.Base = qs->base;
    hs.Limit = qs->limit;
    hs.Selector = qs->selector;

    if (v86) {
        hs.Attributes = 0;
        hs.SegmentType = 3;
        hs.Present = 1;
        hs.DescriptorPrivilegeLevel = 3;
        hs.NonSystemSegment = 1;

    } else {
        hs.Attributes = (flags >> DESC_TYPE_SHIFT);

        if (r86) {
            /* hs.Base &= 0xfffff; */
        }
    }

    return hs;
}

static SegmentCache whpx_seg_h2q(const WHV_X64_SEGMENT_REGISTER* hs) {
    SegmentCache qs;

    qs.base = hs->Base;
    qs.limit = hs->Limit;
    qs.selector = hs->Selector;

    qs.flags = ((uint32_t)hs->Attributes) << DESC_TYPE_SHIFT;

    return qs;
}

/* X64 Extended Control Registers */
static void whpx_set_xcrs_and_xss(CPUState* cpu) {
    CPUX86State* env = cpu_env(cpu);
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    WHV_REGISTER_VALUE reg_val;
    WHV_REGISTER_NAME reg_name;

    if (!whpx_has_xsave()) {
        return;
    }

    /* Only xcr0 is supported by the hypervisor currently */
    reg_val.Reg64 = env->xcr0;
    reg_name = WHvX64RegisterXCr0;
    hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index, &reg_name, 1,
                                                      &reg_val);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to set register xcr0, hr=%08lx", hr);
    }

    /* IA32_XSS */
    if (!whpx_has_xsave_supervisor()) {
        return;
    }

    reg_val.Reg64 = env->xss;
    reg_name = WHvX64RegisterXss;
    hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index, &reg_name, 1,
                                                      &reg_val);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to set register IA32_XSS, hr=%08lx", hr);
    }
}

void whpx_vcpu_kick_out_of_hlt(CPUState *cpu) {
    WHV_REGISTER_NAME name = WHvRegisterInternalActivityState;
    WHV_REGISTER_VALUE reg;
    HRESULT hr = whp_dispatch.WHvGetVirtualProcessorRegisters(
        whpx_global.partition, cpu->cpu_index, &name, 1, &reg);
    if (SUCCEEDED(hr) && (reg.InternalActivity.StartupSuspend || reg.InternalActivity.HaltSuspend || reg.InternalActivity.IdleSuspend)) {
        reg.InternalActivity.AsUINT64 = 0;
        whp_dispatch.WHvSetVirtualProcessorRegisters(
            whpx_global.partition, cpu->cpu_index, &name, 1, &reg);
    }
}

/* The TSC and the virtual clock across a VM stop, see whpx_vm_state_change(). */
static int64_t whpx_vclock_offset;  /* cpu_get_clock() - get_clock() while running */
static int64_t whpx_vclock_stopped; /* cpu_get_clock() while stopped */
static int64_t whpx_tsc_lead;       /* ns the TSC ran on alone at the stop */

static int whpx_get_tsc(CPUState* cpu) {
    CPUX86State* env = cpu_env(cpu);
    WHV_REGISTER_NAME tsc_reg = WHvX64RegisterTsc;
    WHV_REGISTER_VALUE tsc_val;
    HRESULT hr;

    hr = whp_dispatch.WHvGetVirtualProcessorRegisters(whpx_global.partition, cpu->cpu_index,
                                                      &tsc_reg, 1, &tsc_val);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to get TSC, hr=%08lx", hr);
        return -1;
    }

    env->tsc = tsc_val.Reg64;
    return 0;
}

static void whpx_set_tsc(CPUState* cpu) {
    CPUX86State* env = cpu_env(cpu);
    WHV_REGISTER_NAME tsc_reg = WHvX64RegisterTsc;
    WHV_REGISTER_VALUE tsc_val = {0};
    HRESULT hr;

    /*
     * The vCPUs are written one after another. Stop the partition's time
     * first, so that all of them count from the same moment; it goes on by
     * itself when the first vCPU runs. Windows builds without this function
     * leave a small gap between the vCPUs.
     */
    if (whp_dispatch.WHvSuspendPartitionTime) {
        hr = whp_dispatch.WHvSuspendPartitionTime(whpx_global.partition);
        if (FAILED(hr)) {
            warn_report("WHPX: Failed to suspend partition time, hr=%08lx", hr);
        }
    }

    /* From here on the TSC has nothing to do with the clock of the last stop. */
    whpx_tsc_lead = 0;

    tsc_val.Reg64 = env->tsc;
    hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx_global.partition, cpu->cpu_index,
                                                      &tsc_reg, 1, &tsc_val);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to set TSC, hr=%08lx", hr);
    }
}

static void whpx_set_registers(CPUState* cpu, WHPXStateLevel level) {
    struct whpx_state* whpx = &whpx_global;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    CPUX86State* env = cpu_env(cpu);
    X86CPU* x86_cpu = X86_CPU(cpu);
    struct whpx_register_set vcxt;
    HRESULT hr;
    int idx;
    int idx_next;
    int i;
    int v86, r86;

    assert(cpu_is_stopped(cpu) || qemu_cpu_is_self(cpu));

    /*
     * Only reset, init and loadvm define the TSC, and all vCPUs are stopped
     * then. A runtime sync must leave the running TSC alone.
     */
    if (level >= WHPX_LEVEL_RESET_STATE) {
        whpx_set_tsc(cpu);
    }

    memset(&vcxt, 0, sizeof(struct whpx_register_set));

    v86 = (env->eflags & VM_MASK);
    r86 = !(env->cr[0] & CR0_PE_MASK);

    vcpu->tpr = cpu_get_apic_tpr(x86_cpu->apic_state);
    vcpu->apic_base = cpu_get_apic_base(x86_cpu->apic_state);

    idx = 0;

    /* Indexes for first 16 registers match between HV and QEMU definitions */
    idx_next = 16;
    for (idx = 0; idx < CPU_NB_REGS; idx += 1) {
        vcxt.values[idx].Reg64 = (uint64_t)env->regs[idx];
    }
    idx = idx_next;

    /* Same goes for RIP and RFLAGS */
    assert(whpx_register_names[idx] == WHvX64RegisterRip);
    vcxt.values[idx++].Reg64 = env->eip;

    assert(whpx_register_names[idx] == WHvX64RegisterRflags);
    vcxt.values[idx++].Reg64 = env->eflags;

    /* Translate 6+4 segment registers. HV and QEMU order matches  */
    assert(idx == WHvX64RegisterEs);
    for (i = 0; i < 6; i += 1, idx += 1) {
        vcxt.values[idx].Segment = whpx_seg_q2h(&env->segs[i], v86, r86);
    }

    assert(idx == WHvX64RegisterLdtr);
    vcxt.values[idx++].Segment = whpx_seg_q2h(&env->ldt, 0, 0);

    assert(idx == WHvX64RegisterTr);
    vcxt.values[idx++].Segment = whpx_seg_q2h(&env->tr, 0, 0);

    assert(idx == WHvX64RegisterIdtr);
    vcxt.values[idx].Table.Base = env->idt.base;
    vcxt.values[idx].Table.Limit = env->idt.limit;
    idx += 1;

    assert(idx == WHvX64RegisterGdtr);
    vcxt.values[idx].Table.Base = env->gdt.base;
    vcxt.values[idx].Table.Limit = env->gdt.limit;
    idx += 1;

    /* CR0, 2, 3, 4, 8 */
    assert(whpx_register_names[idx] == WHvX64RegisterCr0);
    vcxt.values[idx++].Reg64 = env->cr[0];
    assert(whpx_register_names[idx] == WHvX64RegisterCr2);
    vcxt.values[idx++].Reg64 = env->cr[2];
    assert(whpx_register_names[idx] == WHvX64RegisterCr3);
    vcxt.values[idx++].Reg64 = env->cr[3];
    assert(whpx_register_names[idx] == WHvX64RegisterCr4);
    vcxt.values[idx++].Reg64 = env->cr[4];
    assert(whpx_register_names[idx] == WHvX64RegisterCr8);
    vcxt.values[idx++].Reg64 = vcpu->tpr;

    /* 8 Debug Registers - Skipped */

    /* Extended control registers */
    whpx_set_xcrs_and_xss(cpu);

    /* 16 XMM registers */
    assert(whpx_register_names[idx] == WHvX64RegisterXmm0);
    idx_next = idx + 16;
    for (i = 0; i < sizeof(env->xmm_regs) / sizeof(ZMMReg); i += 1, idx += 1) {
        vcxt.values[idx].Reg128.Low64 = env->xmm_regs[i].ZMM_Q(0);
        vcxt.values[idx].Reg128.High64 = env->xmm_regs[i].ZMM_Q(1);
    }
    idx = idx_next;

    /* 8 FP registers */
    assert(whpx_register_names[idx] == WHvX64RegisterFpMmx0);
    for (i = 0; i < 8; i += 1, idx += 1) {
        vcxt.values[idx].Fp.AsUINT128.Low64 = env->fpregs[i].mmx.MMX_Q(0);
        /* vcxt.values[idx].Fp.AsUINT128.High64 =
               env->fpregs[i].mmx.MMX_Q(1);
        */
    }

    /* FP control status register */
    assert(whpx_register_names[idx] == WHvX64RegisterFpControlStatus);
    vcxt.values[idx].FpControlStatus.FpControl = env->fpuc;
    vcxt.values[idx].FpControlStatus.FpStatus = (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
    vcxt.values[idx].FpControlStatus.FpTag = 0;
    for (i = 0; i < 8; ++i) {
        vcxt.values[idx].FpControlStatus.FpTag |= (!env->fptags[i]) << i;
    }
    vcxt.values[idx].FpControlStatus.Reserved = 0;
    vcxt.values[idx].FpControlStatus.LastFpOp = env->fpop;
    vcxt.values[idx].FpControlStatus.LastFpRip = env->fpip;
    idx += 1;

    /* XMM control status register */
    assert(whpx_register_names[idx] == WHvX64RegisterXmmControlStatus);
    vcxt.values[idx].XmmControlStatus.LastFpRdp = 0;
    vcxt.values[idx].XmmControlStatus.XmmStatusControl = env->mxcsr;
    vcxt.values[idx].XmmControlStatus.XmmStatusControlMask = 0x0000ffff;
    idx += 1;

    /* MSRs */
    assert(whpx_register_names[idx] == WHvX64RegisterEfer);
    vcxt.values[idx++].Reg64 = env->efer;
#ifdef TARGET_X86_64
    assert(whpx_register_names[idx] == WHvX64RegisterKernelGsBase);
    vcxt.values[idx++].Reg64 = env->kernelgsbase;
#endif

    assert(whpx_register_names[idx] == WHvX64RegisterApicBase);
    vcxt.values[idx++].Reg64 = vcpu->apic_base;

    /* WHvX64RegisterPat - Skipped */

    assert(whpx_register_names[idx] == WHvX64RegisterSysenterCs);
    vcxt.values[idx++].Reg64 = env->sysenter_cs;
    assert(whpx_register_names[idx] == WHvX64RegisterSysenterEip);
    vcxt.values[idx++].Reg64 = env->sysenter_eip;
    assert(whpx_register_names[idx] == WHvX64RegisterSysenterEsp);
    vcxt.values[idx++].Reg64 = env->sysenter_esp;
    assert(whpx_register_names[idx] == WHvX64RegisterStar);
    vcxt.values[idx++].Reg64 = env->star;
#ifdef TARGET_X86_64
    assert(whpx_register_names[idx] == WHvX64RegisterLstar);
    vcxt.values[idx++].Reg64 = env->lstar;
    assert(whpx_register_names[idx] == WHvX64RegisterCstar);
    vcxt.values[idx++].Reg64 = env->cstar;
    assert(whpx_register_names[idx] == WHvX64RegisterSfmask);
    vcxt.values[idx++].Reg64 = env->fmask;
#endif

    /* Interrupt / Event Registers - Skipped */

    assert(idx == RTL_NUMBER_OF(whpx_register_names));

    hr = whp_dispatch.WHvSetVirtualProcessorRegisters(
            whpx->partition, cpu->cpu_index, whpx_register_names,
            RTL_NUMBER_OF(whpx_register_names), &vcxt.values[0]);

    if (FAILED(hr)) {
        error_report("WHPX: Failed to set virtual processor context, hr=%08lx", hr);
    }

    return;
}

/* X64 Extended Control Registers */
static void whpx_get_xcrs_and_xss(CPUState* cpu) {
    CPUX86State* env = cpu_env(cpu);
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    WHV_REGISTER_VALUE reg_val;
    WHV_REGISTER_NAME reg_name;

    if (!whpx_has_xsave()) {
        return;
    }

    /* Only xcr0 is supported by the hypervisor currently */
    reg_name = WHvX64RegisterXCr0;
    hr = whp_dispatch.WHvGetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index, &reg_name, 1,
                                                      &reg_val);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to get register xcr0, hr=%08lx", hr);
        return;
    }
    env->xcr0 = reg_val.Reg64;

    /* IA32_XSS */
    if (!whpx_has_xsave_supervisor()) {
        return;
    }

    reg_name = WHvX64RegisterXss;
    hr = whp_dispatch.WHvGetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index, &reg_name, 1,
                                                      &reg_val);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to get register xcr0, hr=%08lx", hr);
        return;
    }
    env->xss = reg_val.Reg64;
}

static void whpx_get_registers(CPUState* cpu) {
    struct whpx_state* whpx = &whpx_global;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    CPUX86State* env = cpu_env(cpu);
    X86CPU* x86_cpu = X86_CPU(cpu);
    struct whpx_register_set vcxt;
    uint64_t tpr, apic_base;
    HRESULT hr;
    int idx;
    int idx_next;
    int i;

    assert(cpu_is_stopped(cpu) || qemu_cpu_is_self(cpu));

    /* The value stays good only while the VM is stopped, e.g. for savevm. */
    if (!env->tsc_valid && !whpx_get_tsc(cpu)) {
        env->tsc_valid = !runstate_is_running();
    }

    hr = whp_dispatch.WHvGetVirtualProcessorRegisters(
            whpx->partition, cpu->cpu_index, whpx_register_names,
            RTL_NUMBER_OF(whpx_register_names), &vcxt.values[0]);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to get virtual processor context, hr=%08lx", hr);
    }

    idx = 0;

    /* Indexes for first 16 registers match between HV and QEMU definitions */
    idx_next = 16;
    for (idx = 0; idx < CPU_NB_REGS; idx += 1) {
        env->regs[idx] = vcxt.values[idx].Reg64;
    }
    idx = idx_next;

    /* Same goes for RIP and RFLAGS */
    assert(whpx_register_names[idx] == WHvX64RegisterRip);
    env->eip = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterRflags);
    env->eflags = vcxt.values[idx++].Reg64;

    /* Translate 6+4 segment registers. HV and QEMU order matches  */
    assert(idx == WHvX64RegisterEs);
    for (i = 0; i < 6; i += 1, idx += 1) {
        env->segs[i] = whpx_seg_h2q(&vcxt.values[idx].Segment);
    }

    assert(idx == WHvX64RegisterLdtr);
    env->ldt = whpx_seg_h2q(&vcxt.values[idx++].Segment);
    assert(idx == WHvX64RegisterTr);
    env->tr = whpx_seg_h2q(&vcxt.values[idx++].Segment);
    assert(idx == WHvX64RegisterIdtr);
    env->idt.base = vcxt.values[idx].Table.Base;
    env->idt.limit = vcxt.values[idx].Table.Limit;
    idx += 1;
    assert(idx == WHvX64RegisterGdtr);
    env->gdt.base = vcxt.values[idx].Table.Base;
    env->gdt.limit = vcxt.values[idx].Table.Limit;
    idx += 1;

    /* CR0, 2, 3, 4, 8 */
    assert(whpx_register_names[idx] == WHvX64RegisterCr0);
    env->cr[0] = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterCr2);
    env->cr[2] = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterCr3);
    env->cr[3] = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterCr4);
    env->cr[4] = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterCr8);
    tpr = vcxt.values[idx++].Reg64;
    if (tpr != vcpu->tpr) {
        vcpu->tpr = tpr;
        cpu_set_apic_tpr(x86_cpu->apic_state, tpr);
    }

    /* 8 Debug Registers - Skipped */

    /* Extended control registers */
    whpx_get_xcrs_and_xss(cpu);

    /* 16 XMM registers */
    assert(whpx_register_names[idx] == WHvX64RegisterXmm0);
    idx_next = idx + 16;
    for (i = 0; i < sizeof(env->xmm_regs) / sizeof(ZMMReg); i += 1, idx += 1) {
        env->xmm_regs[i].ZMM_Q(0) = vcxt.values[idx].Reg128.Low64;
        env->xmm_regs[i].ZMM_Q(1) = vcxt.values[idx].Reg128.High64;
    }
    idx = idx_next;

    /* 8 FP registers */
    assert(whpx_register_names[idx] == WHvX64RegisterFpMmx0);
    for (i = 0; i < 8; i += 1, idx += 1) {
        env->fpregs[i].mmx.MMX_Q(0) = vcxt.values[idx].Fp.AsUINT128.Low64;
        /* env->fpregs[i].mmx.MMX_Q(1) =
               vcxt.values[idx].Fp.AsUINT128.High64;
        */
    }

    /* FP control status register */
    assert(whpx_register_names[idx] == WHvX64RegisterFpControlStatus);
    env->fpuc = vcxt.values[idx].FpControlStatus.FpControl;
    env->fpstt = (vcxt.values[idx].FpControlStatus.FpStatus >> 11) & 0x7;
    env->fpus = vcxt.values[idx].FpControlStatus.FpStatus & ~0x3800;
    for (i = 0; i < 8; ++i) {
        env->fptags[i] = !((vcxt.values[idx].FpControlStatus.FpTag >> i) & 1);
    }
    env->fpop = vcxt.values[idx].FpControlStatus.LastFpOp;
    env->fpip = vcxt.values[idx].FpControlStatus.LastFpRip;
    idx += 1;

    /* XMM control status register */
    assert(whpx_register_names[idx] == WHvX64RegisterXmmControlStatus);
    env->mxcsr = vcxt.values[idx].XmmControlStatus.XmmStatusControl;
    idx += 1;

    /* MSRs */
    assert(whpx_register_names[idx] == WHvX64RegisterEfer);
    env->efer = vcxt.values[idx++].Reg64;
#ifdef TARGET_X86_64
    assert(whpx_register_names[idx] == WHvX64RegisterKernelGsBase);
    env->kernelgsbase = vcxt.values[idx++].Reg64;
#endif

    assert(whpx_register_names[idx] == WHvX64RegisterApicBase);
    apic_base = vcxt.values[idx++].Reg64;
    if (apic_base != vcpu->apic_base) {
        vcpu->apic_base = apic_base;
        cpu_set_apic_base(x86_cpu->apic_state, vcpu->apic_base);
    }

    /* WHvX64RegisterPat - Skipped */

    assert(whpx_register_names[idx] == WHvX64RegisterSysenterCs);
    env->sysenter_cs = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterSysenterEip);
    env->sysenter_eip = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterSysenterEsp);
    env->sysenter_esp = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterStar);
    env->star = vcxt.values[idx++].Reg64;
#ifdef TARGET_X86_64
    assert(whpx_register_names[idx] == WHvX64RegisterLstar);
    env->lstar = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterCstar);
    env->cstar = vcxt.values[idx++].Reg64;
    assert(whpx_register_names[idx] == WHvX64RegisterSfmask);
    env->fmask = vcxt.values[idx++].Reg64;
#endif

    /* Interrupt / Event Registers - Skipped */

    assert(idx == RTL_NUMBER_OF(whpx_register_names));

    return;
}

static HRESULT CALLBACK whpx_emu_ioport_callback(void* ctx, WHV_EMULATOR_IO_ACCESS_INFO* IoAccess) {
    MemTxAttrs attrs = {0};
    address_space_rw(&address_space_io, IoAccess->Port, attrs, (uint8_t*)&IoAccess->Data,
                     IoAccess->AccessSize, IoAccess->Direction);
    return S_OK;
}

static HRESULT CALLBACK whpx_emu_mmio_callback(void* ctx, WHV_EMULATOR_MEMORY_ACCESS_INFO* ma) {
    MemTxAttrs attrs = {0};
    address_space_rw(&address_space_memory, ma->GpaAddress, attrs, ma->Data, ma->AccessSize, ma->Direction);
    return S_OK;
}

static HRESULT CALLBACK whpx_emu_getreg_callback(void* ctx, const WHV_REGISTER_NAME* RegisterNames,
                                                 UINT32 RegisterCount,
                                                 WHV_REGISTER_VALUE* RegisterValues) {
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    CPUState* cpu = (CPUState*)ctx;

    hr = whp_dispatch.WHvGetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index,
                                                      RegisterNames, RegisterCount, RegisterValues);
    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to get virtual processor registers,"
                " hr=%08lx",
                hr);
    }

    return hr;
}

static HRESULT CALLBACK whpx_emu_setreg_callback(void* ctx, const WHV_REGISTER_NAME* RegisterNames,
                                                 UINT32 RegisterCount,
                                                 const WHV_REGISTER_VALUE* RegisterValues) {
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    CPUState* cpu = (CPUState*)ctx;

    hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index,
                                                      RegisterNames, RegisterCount, RegisterValues);
    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to set virtual processor registers,"
                " hr=%08lx",
                hr);
    }

    /*
     * The emulator just successfully wrote the register state. We clear the
     * dirty state so we avoid the double write on resume of the VP.
     */
    cpu->vcpu_dirty = false;

    return hr;
}

static HRESULT CALLBACK whpx_emu_translate_callback(
        void* ctx, WHV_GUEST_VIRTUAL_ADDRESS Gva, WHV_TRANSLATE_GVA_FLAGS TranslateFlags,
        WHV_TRANSLATE_GVA_RESULT_CODE* TranslationResult, WHV_GUEST_PHYSICAL_ADDRESS* Gpa) {
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    CPUState* cpu = (CPUState*)ctx;
    WHV_TRANSLATE_GVA_RESULT res;

    hr = whp_dispatch.WHvTranslateGva(whpx->partition, cpu->cpu_index, Gva, TranslateFlags, &res,
                                      Gpa);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to translate GVA, hr=%08lx", hr);
    } else {
        *TranslationResult = res.ResultCode;
    }

    return hr;
}

static const WHV_EMULATOR_CALLBACKS whpx_emu_callbacks = {
    .Size = sizeof(WHV_EMULATOR_CALLBACKS),
    .WHvEmulatorIoPortCallback = whpx_emu_ioport_callback,
    .WHvEmulatorMemoryCallback = whpx_emu_mmio_callback,
    .WHvEmulatorGetVirtualProcessorRegisters = whpx_emu_getreg_callback,
    .WHvEmulatorSetVirtualProcessorRegisters = whpx_emu_setreg_callback,
    .WHvEmulatorTranslateGvaPage = whpx_emu_translate_callback,
};

static int whpx_handle_mmio(CPUState* cpu, WHV_MEMORY_ACCESS_CONTEXT* ctx) {
    HRESULT hr;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    struct AccelCPUState vcpu_copy = *vcpu;
    WHV_MEMORY_ACCESS_CONTEXT ctx_copy = *ctx;
    WHV_EMULATOR_STATUS emu_status;

    hr = whp_dispatch.WHvEmulatorTryMmioEmulation(vcpu->emulator, cpu, &vcpu->exit_ctx.VpContext,
                                                  ctx, &emu_status);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to parse MMIO access, hr=%08lx", hr);
        return -1;
    }

    if (!emu_status.EmulationSuccessful) {
        if (emu_status.GuestCannotBeFaulted) {
            /* Resume the VP. This is a workaround for a WHP bug until the
             * fix is available in the OS.
             */
            printf("WHPX: Ignoring expected 'GuestCannotBeFaulted' error "
                   "while handling MMIO access.\n");
            return 0;
        }

        /* each byte takes 3 characters to print: "XX " */
        char instruction[sizeof(ctx_copy.InstructionBytes) * 3 + 1];
        int i;
        int size;

        error_report(
                "WHPX: Failed to emulate MMIO access with"
                " EmulatorReturnStatus: %u (%s%s%s%s%s%s%s%s%s%s)",
                emu_status.AsUINT32, (emu_status.EmulationSuccessful ? "EmulationSuccessful " : ""),
                (emu_status.InternalEmulationFailure ? "InternalEmulationFailure " : ""),
                (emu_status.IoPortCallbackFailed ? "IoPortCallbackFailed " : ""),
                (emu_status.MemoryCallbackFailed ? "MemoryCallbackFailed " : ""),
                (emu_status.TranslateGvaPageCallbackFailed ? "TranslateGvaPageCallbackFailed "
                                                           : ""),
                (emu_status.TranslateGvaPageCallbackGpaIsNotAligned
                         ? "TranslateGvaPageCallbackGpaIsNotAligned "
                         : ""),
                (emu_status.GetVirtualProcessorRegistersCallbackFailed
                         ? "GetVirtualProcessorRegistersCallbackFailed "
                         : ""),
                (emu_status.SetVirtualProcessorRegistersCallbackFailed
                         ? "SetVirtualProcessorRegistersCallbackFailed "
                         : ""),
                (emu_status.InterruptCausedIntercept ? "InterruptCausedIntercept " : ""),
                (emu_status.GuestCannotBeFaulted ? "GuestCannotBeFaulted " : ""));

        error_report(
                "whpx_vcpu { emulator=%p, window_registered=%s, "
                "interruptable=%s, tpr=%llx, apic_base=%llx, "
                "interruption_pending=%s }",
                vcpu_copy.emulator, (vcpu_copy.window_registered ? "true" : "false"),
                (vcpu_copy.interruptable ? "true" : "false"), vcpu_copy.tpr, vcpu_copy.apic_base,
                (vcpu_copy.interruption_pending ? "true" : "false"));

        size = MIN(ctx_copy.InstructionByteCount, sizeof(ctx_copy.InstructionBytes));
        for (i = 0; i < size; ++i) {
            sprintf(&instruction[i * 3], "%02X ", ctx_copy.InstructionBytes[i]);
        }

        error_report(
                "WHV_MEMORY_ACCESS_CONTEXT { "
                "Instruction={ size=%u, bytes='%s%s' }, "
                "AccessInfo={ AccessType=%u, GpaUnmapped=%u, "
                "GvaValid=%u, AsUINT32=%u }, Gpa=%llx, Gva=%llx }",
                ctx_copy.InstructionByteCount, instruction,
                (ctx_copy.InstructionByteCount > sizeof(ctx_copy.InstructionBytes) ? "..." : ""),
                ctx_copy.AccessInfo.AccessType, ctx_copy.AccessInfo.GpaUnmapped,
                ctx_copy.AccessInfo.GvaValid, ctx_copy.AccessInfo.AsUINT32, ctx_copy.Gpa,
                ctx_copy.Gva);

        return -1;
    }

    return 0;
}

static int whpx_handle_portio(CPUState* cpu, WHV_X64_IO_PORT_ACCESS_CONTEXT* ctx) {
    HRESULT hr;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    WHV_EMULATOR_STATUS emu_status;

    hr = whp_dispatch.WHvEmulatorTryIoEmulation(vcpu->emulator, cpu, &vcpu->exit_ctx.VpContext, ctx,
                                                &emu_status);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to parse PortIO access, hr=%08lx", hr);
        return -1;
    }

    if (!emu_status.EmulationSuccessful) {
        error_report(
                "WHPX: Failed to emulate PortIO access with"
                " EmulatorReturnStatus: %u",
                emu_status.AsUINT32);
        return -1;
    }

    return 0;
}

static int whpx_handle_halt(CPUState* cpu) {
    CPUX86State* env = cpu_env(cpu);
    int ret = 0;

    bql_lock();
    if (!((cpu->interrupt_request & CPU_INTERRUPT_HARD) && (env->eflags & IF_MASK)) &&
        !(cpu->interrupt_request & CPU_INTERRUPT_NMI)) {
        cpu->exception_index = EXCP_HLT;
        cpu->halted = true;
        ret = 1;
    }
    bql_unlock();

    return ret;
}

static void whpx_vcpu_pre_run(CPUState* cpu) {
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    CPUX86State* env = cpu_env(cpu);
    X86CPU* x86_cpu = X86_CPU(cpu);
    int irq;
    uint8_t tpr;
    WHV_X64_PENDING_INTERRUPTION_REGISTER new_int;
    UINT32 reg_count = 0;
    WHV_REGISTER_VALUE reg_values[3];
    WHV_REGISTER_NAME reg_names[3];

    memset(&new_int, 0, sizeof(new_int));
    memset(reg_values, 0, sizeof(reg_values));

    bql_lock();

    /* Inject NMI */
    if (!vcpu->interruption_pending &&
        cpu->interrupt_request & (CPU_INTERRUPT_NMI | CPU_INTERRUPT_SMI)) {
        if (cpu->interrupt_request & CPU_INTERRUPT_NMI) {
            cpu->interrupt_request &= ~CPU_INTERRUPT_NMI;
            vcpu->interruptable = false;
            new_int.InterruptionType = WHvX64PendingNmi;
            new_int.InterruptionPending = 1;
            new_int.InterruptionVector = 2;
        }
        if (cpu->interrupt_request & CPU_INTERRUPT_SMI) {
            cpu->interrupt_request &= ~CPU_INTERRUPT_SMI;
        }
    }

    /*
     * Force the VCPU out of its inner loop to process any INIT requests or
     * commit pending TPR access.
     */
    if (cpu->interrupt_request & (CPU_INTERRUPT_INIT | CPU_INTERRUPT_TPR)) {
        if ((cpu->interrupt_request & CPU_INTERRUPT_INIT) && !(env->hflags & HF_SMM_MASK)) {
            cpu->exit_request = 1;
        }
        if (cpu->interrupt_request & CPU_INTERRUPT_TPR) {
            cpu->exit_request = 1;
        }
    }

    /* Get pending hard interruption or replay one that was overwritten */
    if (!whpx_irqchip_in_kernel()) {
        if (!vcpu->interruption_pending && vcpu->interruptable && (env->eflags & IF_MASK)) {
            assert(!new_int.InterruptionPending);
            if (cpu->interrupt_request & CPU_INTERRUPT_HARD) {
                cpu->interrupt_request &= ~CPU_INTERRUPT_HARD;
                irq = cpu_get_pic_interrupt(env);
                if (irq >= 0) {
                    new_int.InterruptionType = WHvX64PendingInterrupt;
                    new_int.InterruptionPending = 1;
                    new_int.InterruptionVector = irq;
                }
            }
        }
    }

    /* Setup interrupt state if new one was prepared */
    if (new_int.InterruptionPending) {
        reg_values[reg_count].PendingInterruption = new_int;
        reg_names[reg_count] = WHvRegisterPendingInterruption;
        reg_count += 1;
    } else if (whpx_irqchip_in_kernel() && vcpu->ready_for_pic_interrupt &&
               (cpu->interrupt_request & CPU_INTERRUPT_HARD)) {
        cpu->interrupt_request &= ~CPU_INTERRUPT_HARD;
        irq = cpu_get_pic_interrupt(env);
        if (irq >= 0) {
            reg_names[reg_count] = WHvRegisterPendingEvent;
            reg_values[reg_count].ExtIntEvent = (WHV_X64_PENDING_EXT_INT_EVENT){
                .EventPending = 1,
                .EventType = WHvX64PendingEventExtInt,
                .Vector = irq,
            };
            reg_count += 1;
            whpx_vcpu_kick_out_of_hlt(cpu);
        }
    }

    /* Sync the TPR to the CR8 if was modified during the intercept */
    tpr = cpu_get_apic_tpr(x86_cpu->apic_state);
    if (tpr != vcpu->tpr) {
        vcpu->tpr = tpr;
        reg_values[reg_count].Reg64 = tpr;
        cpu->exit_request = 1;
        reg_names[reg_count] = WHvX64RegisterCr8;
        reg_count += 1;
    }

    /* Update the state of the interrupt delivery notification */
    if (!vcpu->window_registered && cpu->interrupt_request & CPU_INTERRUPT_HARD) {
        reg_values[reg_count].DeliverabilityNotifications.InterruptNotification = 1;
        vcpu->window_registered = 1;
        reg_names[reg_count] = WHvX64RegisterDeliverabilityNotifications;
        reg_count += 1;
    }

    bql_unlock();
    vcpu->ready_for_pic_interrupt = false;

    if (reg_count) {
        hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index,
                                                          reg_names, reg_count, reg_values);
        if (FAILED(hr)) {
            error_report(
                    "WHPX: Failed to set interrupt state registers,"
                    " hr=%08lx",
                    hr);
        }
    }

    return;
}

static void whpx_vcpu_post_run(CPUState* cpu) {
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    CPUX86State* env = cpu_env(cpu);
    X86CPU* x86_cpu = X86_CPU(cpu);
    env->eflags = vcpu->exit_ctx.VpContext.Rflags;

    uint64_t tpr = vcpu->exit_ctx.VpContext.Cr8;
    if (vcpu->tpr != tpr) {
        vcpu->tpr = tpr;
        bql_lock();
        cpu_set_apic_tpr(x86_cpu->apic_state, vcpu->tpr);
        bql_unlock();
    }

    vcpu->interruption_pending = vcpu->exit_ctx.VpContext.ExecutionState.InterruptionPending;

    vcpu->interruptable = !vcpu->exit_ctx.VpContext.ExecutionState.InterruptShadow;

    return;
}

static void whpx_vcpu_process_async_events(CPUState* cpu) {
    CPUX86State* env = cpu_env(cpu);
    X86CPU* x86_cpu = X86_CPU(cpu);
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);

    if ((cpu->interrupt_request & CPU_INTERRUPT_INIT) && !(env->hflags & HF_SMM_MASK)) {
        do_cpu_init(x86_cpu);
        cpu->vcpu_dirty = true;
        vcpu->interruptable = true;
    }

    if (cpu->interrupt_request & CPU_INTERRUPT_POLL) {
        cpu->interrupt_request &= ~CPU_INTERRUPT_POLL;
        apic_poll_irq(x86_cpu->apic_state);
    }

    if (((cpu_test_interrupt(cpu, CPU_INTERRUPT_HARD)) && (env->eflags & IF_MASK)) ||
        cpu_test_interrupt(cpu, CPU_INTERRUPT_NMI)) {
        cpu->halted = false;
    }

    if (cpu->interrupt_request & CPU_INTERRUPT_SIPI) {
        if (!cpu->vcpu_dirty) {
            whpx_get_registers(cpu);
        }
        do_cpu_sipi(x86_cpu);
    }

    if (cpu->interrupt_request & CPU_INTERRUPT_TPR) {
        cpu->interrupt_request &= ~CPU_INTERRUPT_TPR;
        if (!cpu->vcpu_dirty) {
            whpx_get_registers(cpu);
        }
        apic_handle_tpr_access_report(x86_cpu->apic_state, env->eip, env->tpr_access_type);
    }

    return;
}

static int whpx_vcpu_run(CPUState* cpu) {
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);
    int ret;

    whpx_vcpu_process_async_events(cpu);
    whpx_in_loadvm = false;
    if (cpu->halted && !whpx_irqchip_in_kernel()) {
        cpu->exception_index = EXCP_HLT;
        qatomic_set(&cpu->exit_request, false);
        return 0;
    }

    bql_unlock();
    cpu_exec_start(cpu);

    do {
        if (cpu->vcpu_dirty) {
            whpx_set_registers(cpu, WHPX_LEVEL_RUNTIME_STATE);
            cpu->vcpu_dirty = false;
        }

        whpx_vcpu_pre_run(cpu);

        if (qatomic_read(&cpu->exit_request)) {
            whpx_vcpu_kick(cpu);
        }

        hr = whp_dispatch.WHvRunVirtualProcessor(whpx->partition, cpu->cpu_index, &vcpu->exit_ctx,
                                                 sizeof(vcpu->exit_ctx));

        if (FAILED(hr)) {
            error_report(
                    "WHPX: Failed to exec a virtual processor,"
                    " hr=%08lx",
                    hr);
            ret = -1;
            break;
        }

        whpx_vcpu_post_run(cpu);

        switch (vcpu->exit_ctx.ExitReason) {
        case WHvRunVpExitReasonMemoryAccess:
            if (vcpu->exit_ctx.MemoryAccess.AccessInfo.GpaUnmapped &&
                whpx_ram_touched(vcpu->exit_ctx.MemoryAccess.Gpa)) {
                ret = 0;
                break;
            }
            ret = whpx_handle_mmio(cpu, &vcpu->exit_ctx.MemoryAccess);
            break;

        case WHvRunVpExitReasonX64IoPortAccess:
            ret = whpx_handle_portio(cpu, &vcpu->exit_ctx.IoPortAccess);
            break;

        case WHvRunVpExitReasonX64InterruptWindow:
            vcpu->ready_for_pic_interrupt = 1;
            vcpu->window_registered = 0;
            ret = 0;
            break;

        case WHvRunVpExitReasonX64ApicEoi:
            assert(whpx_irqchip_in_kernel());
            bql_lock();
            ioapic_eoi_broadcast(vcpu->exit_ctx.ApicEoi.InterruptVector);
            bql_unlock();
            ret = 0;
            break;

        case WHvRunVpExitReasonX64Halt:
            ret = whpx_handle_halt(cpu);
            break;

        case WHvRunVpExitReasonCanceled:
            cpu->exception_index = EXCP_INTERRUPT;
            ret = 1;
            break;

        case WHvRunVpExitReasonX64MsrAccess: {
            WHV_REGISTER_VALUE reg_values[3] = {0};
            WHV_REGISTER_NAME reg_names[3];
            UINT32 reg_count;

            reg_names[0] = WHvX64RegisterRip;
            reg_names[1] = WHvX64RegisterRax;
            reg_names[2] = WHvX64RegisterRdx;

            reg_values[0].Reg64 =
                    vcpu->exit_ctx.VpContext.Rip + vcpu->exit_ctx.VpContext.InstructionLength;

            /*
             * For all unsupported MSR access we:
             *     ignore writes
             *     return 0 on read.
             */
            reg_count = vcpu->exit_ctx.MsrAccess.AccessInfo.IsWrite ? 1 : 3;

            hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index,
                                                              reg_names, reg_count, reg_values);

            if (FAILED(hr)) {
                error_report(
                        "WHPX: Failed to set MsrAccess state "
                        " registers, hr=%08lx",
                        hr);
            }
            ret = 0;
            break;
        }
        case WHvRunVpExitReasonX64Cpuid: {
            WHV_REGISTER_VALUE reg_values[5];
            WHV_REGISTER_NAME reg_names[5];
            UINT32 reg_count = 5;
            UINT64 rip, rax, rcx, rdx, rbx;
            UINT32 signature[3] = {0};

            memset(reg_values, 0, sizeof(reg_values));

            rip = vcpu->exit_ctx.VpContext.Rip + vcpu->exit_ctx.VpContext.InstructionLength;
            switch (vcpu->exit_ctx.CpuidAccess.Rax) {
            case 1:
                rax = vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                /* Advertise that we are running on a hypervisor */
                rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx | CPUID_EXT_HYPERVISOR;

                rdx = vcpu->exit_ctx.CpuidAccess.DefaultResultRdx;
                rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx;
                break;
            case 7:
                rax = vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                /* Disable SMAP support*/
                rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx & ~CPUID_7_0_EBX_SMAP;
                rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx;
                rdx = vcpu->exit_ctx.CpuidAccess.DefaultResultRdx;
                break;
            case WHPX_CPUID_SIGNATURE:
                memcpy(signature, whpx_x2apic ? "KVMKVMKVM\0\0" : "WHPXWHPXWHPX", 12);
                rax = whpx_x2apic ? WHPX_CPUID_KVM_FEATURES
                                  : vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                rbx = signature[0];
                rcx = signature[1];
                rdx = signature[2];
                break;
            case WHPX_CPUID_KVM_FEATURES:
                rax = rbx = rcx = rdx = 0;
                if (!whpx_x2apic) {
                    rax = vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                    rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx;
                    rdx = vcpu->exit_ctx.CpuidAccess.DefaultResultRdx;
                    rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx;
                }
                break;
            case 0x80000001:
                rax = vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                /* Remove any support of OSVW */
                rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx & ~CPUID_EXT3_OSVW;

                rdx = vcpu->exit_ctx.CpuidAccess.DefaultResultRdx;
                rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx;
                break;
            case 0x80000007:
                rax = vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx;
                rdx = whpx_cpuid_80000007_edx(vcpu->exit_ctx.CpuidAccess.DefaultResultRdx);
                rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx;
                break;
            case 0x80000021:
                rax = whpx_cpuid_80000021_eax(vcpu->exit_ctx.CpuidAccess.DefaultResultRax);
                rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx;
                rdx = vcpu->exit_ctx.CpuidAccess.DefaultResultRdx;
                rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx;
                break;
            default:
                rax = vcpu->exit_ctx.CpuidAccess.DefaultResultRax;
                rcx = vcpu->exit_ctx.CpuidAccess.DefaultResultRcx;
                rdx = vcpu->exit_ctx.CpuidAccess.DefaultResultRdx;
                rbx = vcpu->exit_ctx.CpuidAccess.DefaultResultRbx;
            }

            reg_names[0] = WHvX64RegisterRip;
            reg_names[1] = WHvX64RegisterRax;
            reg_names[2] = WHvX64RegisterRcx;
            reg_names[3] = WHvX64RegisterRdx;
            reg_names[4] = WHvX64RegisterRbx;

            reg_values[0].Reg64 = rip;
            reg_values[1].Reg64 = rax;
            reg_values[2].Reg64 = rcx;
            reg_values[3].Reg64 = rdx;
            reg_values[4].Reg64 = rbx;

            hr = whp_dispatch.WHvSetVirtualProcessorRegisters(whpx->partition, cpu->cpu_index,
                                                              reg_names, reg_count, reg_values);

            if (FAILED(hr)) {
                error_report(
                        "WHPX: Failed to set CpuidAccess state registers,"
                        " hr=%08lx",
                        hr);
            }
            ret = 0;
            break;
        }
        case WHvRunVpExitReasonNone:
        case WHvRunVpExitReasonUnrecoverableException:
        case WHvRunVpExitReasonInvalidVpRegisterValue:
        case WHvRunVpExitReasonUnsupportedFeature:
        case WHvRunVpExitReasonException:
        default:
            error_report("WHPX: Unexpected VP exit code %d", vcpu->exit_ctx.ExitReason);
            whpx_get_registers(cpu);
            bql_lock();
            qemu_system_guest_panicked(cpu_get_crash_info(cpu));
            bql_unlock();
            break;
        }

    } while (!ret);

    cpu_exec_end(cpu);
    bql_lock();
    current_cpu = cpu;

    qatomic_set(&cpu->exit_request, false);

    return ret < 0;
}

static void do_whpx_cpu_synchronize_state(CPUState* cpu, run_on_cpu_data arg) {
    whpx_get_registers(cpu);
    cpu->vcpu_dirty = true;
}

static void do_whpx_cpu_synchronize_post_reset(CPUState* cpu, run_on_cpu_data arg) {
    WHV_PARTITION_HANDLE partition = whpx_global.partition;
    WHV_REGISTER_NAME name = WHvX64RegisterTscDeadline;
    WHV_REGISTER_VALUE value = { 0 };
    HRESULT hr;

    /* cpu_synchronize_all_post_reset visits CPU 0 first. Older hosts do not
     * export WHvResetPartition; keep the per-vCPU reset on those hosts. */
    if (cpu->cpu_index == 0 && whp_dispatch.WHvResetPartition) {
        hr = whp_dispatch.WHvResetPartition(partition);
        if (FAILED(hr)) {
            error_report("WHPX: Failed to reset partition, hr=%08lx", hr);
        }
    }

    hr = whp_dispatch.WHvSetVirtualProcessorRegisters(partition, cpu->cpu_index,
                                                      &name, 1, &value);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to reset TSC deadline, hr=%08lx", hr);
    }

    /* The in-kernel APIC uses wait-for-SIPI, not QEMU's cpu->halted. */
    if (whpx_irqchip_in_kernel()) {
        name = WHvRegisterInternalActivityState;
        hr = whp_dispatch.WHvGetVirtualProcessorRegisters(partition, cpu->cpu_index,
                                                          &name, 1, &value);
        if (SUCCEEDED(hr)) {
            value.InternalActivity.StartupSuspend = !cpu_is_bsp(X86_CPU(cpu));
            value.InternalActivity.HaltSuspend = 0;
            hr = whp_dispatch.WHvSetVirtualProcessorRegisters(partition, cpu->cpu_index,
                                                              &name, 1, &value);
        }
        if (FAILED(hr)) {
            error_report("WHPX: Failed to reset VP activity, hr=%08lx", hr);
        }
    }

    whpx_set_registers(cpu, WHPX_LEVEL_RESET_STATE);
    cpu->vcpu_dirty = false;
}

static void do_whpx_cpu_synchronize_post_init(CPUState* cpu, run_on_cpu_data arg) {
    whpx_set_registers(cpu, WHPX_LEVEL_FULL_STATE);
    if (whpx_in_loadvm) {
        cpu->halted = false;
        whpx_vcpu_kick_out_of_hlt(cpu);
    }
    cpu->vcpu_dirty = false;
}

static void do_whpx_cpu_synchronize_pre_loadvm(CPUState* cpu, run_on_cpu_data arg) {
    whpx_in_loadvm = true;
    cpu->vcpu_dirty = true;
}

/*
 * CPU support.
 */

void whpx_cpu_synchronize_state(CPUState* cpu) {
    if (!cpu->vcpu_dirty) {
        run_on_cpu(cpu, do_whpx_cpu_synchronize_state, RUN_ON_CPU_NULL);
    }
}

void whpx_cpu_synchronize_post_reset(CPUState* cpu) {
    run_on_cpu(cpu, do_whpx_cpu_synchronize_post_reset, RUN_ON_CPU_NULL);
}

void whpx_cpu_synchronize_post_init(CPUState* cpu) {
    run_on_cpu(cpu, do_whpx_cpu_synchronize_post_init, RUN_ON_CPU_NULL);
}

void whpx_cpu_synchronize_pre_loadvm(CPUState* cpu) {
    run_on_cpu(cpu, do_whpx_cpu_synchronize_pre_loadvm, RUN_ON_CPU_NULL);
}

/*
 * Vcpu support.
 */

// static Error *whpx_migration_blocker;

static void whpx_cpu_update_state(void* opaque, bool running, RunState state) {
    CPUX86State* env = opaque;

    if (running) {
        env->tsc_valid = false;
    }
}

/*
 * The partition's time, which is the guest's TSC, runs on while the VM is
 * stopped. QEMU_CLOCK_VIRTUAL, and with it the HPET, does not. After a pause
 * (console "avd pause" and "avd stop", gRPC setVmState) or a savevm the guest
 * would see the TSC ahead of the HPET by the length of the stop, its
 * clocksource watchdog would drop the TSC, and every clock read would exit to
 * QEMU until the guest is rebooted. So stop and start the two together.
 *
 * do_vm_stop() stops the virtual clock first and then waits for every vCPU to
 * leave the hypervisor before it gets here; for that long the TSC runs on
 * alone. It cannot be set back, as the guest has read it. vm_prepare_start()
 * starts the virtual clock first as well, so leave the TSC stopped until the
 * virtual clock has made up for that.
 */
static void whpx_vm_state_change(void* opaque, bool running, RunState state) {
    int64_t now, until, left;
    HRESULT hr;

    if (!running) {
        now = get_clock();
        hr = whp_dispatch.WHvSuspendPartitionTime(whpx_global.partition);
        if (FAILED(hr)) {
            warn_report("WHPX: Failed to suspend partition time, hr=%08lx", hr);
            return;
        }
        whpx_vclock_stopped = cpu_get_clock();
        /* host time now, minus host time when the virtual clock stopped */
        now -= whpx_vclock_stopped - whpx_vclock_offset;
        whpx_tsc_lead = MIN(MAX(now, 0), NANOSECONDS_PER_SECOND);
        return;
    }

    if (whpx_tsc_lead > 0) {
        until = get_clock() + whpx_tsc_lead - (cpu_get_clock() - whpx_vclock_stopped);
        while ((left = until - get_clock()) > 0) {
            /* A sleep may take a timer tick (15.6 ms) longer, so spin at the end. */
            if (left > 20 * SCALE_MS) {
                g_usleep((left - 16 * SCALE_MS) / SCALE_US);
            }
        }
        whpx_tsc_lead = 0;
    }
    /* Without this function the first vCPU that runs starts the time again. */
    if (whp_dispatch.WHvResumePartitionTime) {
        hr = whp_dispatch.WHvResumePartitionTime(whpx_global.partition);
        if (FAILED(hr)) {
            warn_report("WHPX: Failed to resume partition time, hr=%08lx", hr);
        }
    }
    whpx_vclock_offset = cpu_get_clock() - get_clock();
}

int whpx_init_vcpu(CPUState* cpu) {
    HRESULT hr;
    struct whpx_state* whpx = &whpx_global;
    AccelCPUState* vcpu;
    Error* local_error = NULL;
    CPUX86State* env = cpu_env(cpu);

    // We temporarily disable the migration blocker, allowing emulator
    // Quick Boot to perform. This shouldn't be an issue, unless the
    // snapshot image is moved to a different host.
    //
    /* Add migration blockers for all unsupported features of the
     * Windows Hypervisor Platform
     */
    // if (whpx_migration_blocker == NULL) {
    //     error_setg(&whpx_migration_blocker,
    //            "State blocked due to non-migratable CPUID feature support,"
    //            "dirty memory tracking support, and XSAVE/XRSTOR support");

    //     (void)migrate_add_blocker(whpx_migration_blocker, &local_error);
    //     if (local_error) {
    //         error_report_err(local_error);
    //         migrate_del_blocker(whpx_migration_blocker);
    //         error_free(whpx_migration_blocker);
    //         return -EINVAL;
    //     }
    // }

    vcpu = g_malloc0(sizeof(AccelCPUState));

    if (!vcpu) {
        error_report("WHPX: Failed to allocte VCPU context.");
        return -ENOMEM;
    }

    hr = whp_dispatch.WHvEmulatorCreateEmulator(&whpx_emu_callbacks, &vcpu->emulator);
    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to setup instruction completion support,"
                " hr=%08lx",
                hr);
        g_free(vcpu);
        return -EINVAL;
    }

    hr = whp_dispatch.WHvCreateVirtualProcessor(whpx->partition, cpu->cpu_index, 0);
    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to create a virtual processor,"
                " hr=%08lx",
                hr);
        whp_dispatch.WHvEmulatorDestroyEmulator(vcpu->emulator);
        g_free(vcpu);
        return -EINVAL;
    }

    vcpu->interruptable = true;
    cpu->vcpu_dirty = true;
    cpu->accel = vcpu;
    max_vcpu_index = MAX(max_vcpu_index, cpu->cpu_index);
    qemu_add_vm_change_state_handler(whpx_cpu_update_state, env);

    return 0;
}

int whpx_vcpu_exec(CPUState* cpu) {
    int ret;
    int fatal;

    for (;;) {
        if (cpu->exception_index >= EXCP_INTERRUPT) {
            ret = cpu->exception_index;
            cpu->exception_index = -1;
            break;
        }

        fatal = whpx_vcpu_run(cpu);

        if (fatal) {
            error_report("WHPX: Failed to exec a virtual processor");
            abort();
        }
    }

    return ret;
}

void whpx_destroy_vcpu(CPUState* cpu) {
    struct whpx_state* whpx = &whpx_global;
    struct AccelCPUState* vcpu = get_whpx_vcpu(cpu);

    whp_dispatch.WHvDeleteVirtualProcessor(whpx->partition, cpu->cpu_index);
    whp_dispatch.WHvEmulatorDestroyEmulator(vcpu->emulator);
    g_free(cpu->accel);
    return;
}

void whpx_vcpu_kick(CPUState* cpu) {
    struct whpx_state* whpx = &whpx_global;
    whp_dispatch.WHvCancelRunVirtualProcessor(whpx->partition, cpu->cpu_index, 0);
}

/*
 * Memory support.
 */

/*
 * Main memory enters the partition in blocks of 2 MiB, each when the guest first
 * touches it, and leaves it when the guest gives it back. That way the block's
 * second-level page table is filled in one go. With all of memory mapped from the
 * start, the hypervisor does that page by page, as the guest touches them. On a
 * Ryzen AI MAX+ 395 with Windows 11 26300, Android 17 with 6 GB took 20.6 s to
 * boot like that, and 17.3 s with the blocks.
 *
 * QEMU itself uses the memory through its own mapping, which is always complete.
 *
 * ANDROID_EMU_WHPX_MAP_ON_TOUCH=0 maps all of it from the start.
 */
#define WHPX_BLOCK_SIZE (2 * MiB)

typedef struct WhpxRam {
    hwaddr pa;
    uint64_t size;
    uint8_t* host;
    unsigned long* mapped; /* one bit for each block that the range touches */
    QLIST_ENTRY(WhpxRam) next;
} WhpxRam;

/* Taken with and without the BQL, so do not take the BQL inside. */
static SRWLOCK whpx_ram_lock = SRWLOCK_INIT;
static QLIST_HEAD(, WhpxRam) whpx_ram = QLIST_HEAD_INITIALIZER(whpx_ram);

static WhpxRam* whpx_ram_find(hwaddr pa) {
    WhpxRam* ram;

    QLIST_FOREACH(ram, &whpx_ram, next) {
        if (pa >= ram->pa && pa - ram->pa < ram->size) {
            return ram;
        }
    }
    return NULL;
}

static uint64_t whpx_ram_blocks(const WhpxRam* ram) {
    return (ram->pa + ram->size - 1) / WHPX_BLOCK_SIZE - ram->pa / WHPX_BLOCK_SIZE + 1;
}

/* The part of the block that belongs to the range: its ends need not be aligned. */
static WHV_MEMORY_RANGE_ENTRY whpx_ram_block(const WhpxRam* ram, uint64_t block) {
    hwaddr start = (ram->pa / WHPX_BLOCK_SIZE + block) * WHPX_BLOCK_SIZE;
    hwaddr end = MIN(start + WHPX_BLOCK_SIZE, ram->pa + ram->size);

    start = MAX(start, ram->pa);
    return (WHV_MEMORY_RANGE_ENTRY){start, end - start};
}

static void whpx_ram_unmap_block(WhpxRam* ram, uint64_t block) {
    WHV_MEMORY_RANGE_ENTRY range = whpx_ram_block(ram, block);
    HRESULT hr;

    if (!test_bit(block, ram->mapped)) {
        return;
    }
    hr = whp_dispatch.WHvUnmapGpaRange(whpx_global.partition, range.GuestAddress,
                                       range.SizeInBytes);
    if (FAILED(hr)) {
        error_report_once("WHPX: Failed to unmap a block of memory, hr=%08lx", hr);
        return;
    }
    clear_bit(block, ram->mapped);
}

/* Returns true if the guest is to try the access again: it was to main memory. */
static bool whpx_ram_touched(hwaddr pa) {
    const WHV_ADVISE_GPA_RANGE_POPULATE populate = {.AccessType = WHvMemoryAccessWrite};
    WHV_MEMORY_RANGE_ENTRY range;
    HRESULT hr = S_OK;
    bool mapped = false;
    uint64_t block;
    WhpxRam* ram;

    /* Most exits are for devices. They need not wait for each other. */
    AcquireSRWLockShared(&whpx_ram_lock);
    ram = whpx_ram_find(pa);
    ReleaseSRWLockShared(&whpx_ram_lock);
    if (!ram) {
        return false;
    }

    AcquireSRWLockExclusive(&whpx_ram_lock);
    ram = whpx_ram_find(pa);
    if (ram) {
        block = pa / WHPX_BLOCK_SIZE - ram->pa / WHPX_BLOCK_SIZE;
        /* Another vCPU may have been faster. */
        if (!test_bit(block, ram->mapped)) {
            range = whpx_ram_block(ram, block);
            hr = whp_dispatch.WHvMapGpaRange(
                whpx_global.partition, ram->host + (range.GuestAddress - ram->pa),
                range.GuestAddress, range.SizeInBytes,
                WHvMapGpaRangeFlagRead | WHvMapGpaRangeFlagWrite | WHvMapGpaRangeFlagExecute);
            if (SUCCEEDED(hr)) {
                set_bit(block, ram->mapped);
                mapped = true;
            }
        }
    }
    ReleaseSRWLockExclusive(&whpx_ram_lock);

    if (mapped) {
        /* If this fails, the pages follow one by one. */
        whp_dispatch.WHvAdviseGpaRange(whpx_global.partition, &range, 1,
                                       WHvAdviseGpaRangeCodePopulate, &populate, sizeof(populate));
    } else if (FAILED(hr)) {
        /*
         * The host may be short of memory for the moment. Emulating the access is no way
         * out: that fails for page tables and for many instructions.
         */
        error_report_once("WHPX: Failed to map a block of memory, hr=%08lx", hr);
        Sleep(1);
    }
    return true;
}
void whpx_ram_given_back(void* host, size_t size) {
    uint8_t* start = host;
    WhpxRam* ram;

    AcquireSRWLockExclusive(&whpx_ram_lock);
    QLIST_FOREACH(ram, &whpx_ram, next) {
        if (start < ram->host || start - ram->host >= ram->size) {
            continue;
        }
        hwaddr pa = ram->pa + (start - ram->host);
        hwaddr end = MIN(pa + size, ram->pa + ram->size);

        for (pa = ROUND_UP(pa, WHPX_BLOCK_SIZE); pa + WHPX_BLOCK_SIZE <= end;
             pa += WHPX_BLOCK_SIZE) {
            whpx_ram_unmap_block(ram, pa / WHPX_BLOCK_SIZE - ram->pa / WHPX_BLOCK_SIZE);
        }
    }
    ReleaseSRWLockExclusive(&whpx_ram_lock);
}

static bool whpx_map_on_touch(const MemoryRegion* mr) {
    static int enabled = -1;

    if (enabled < 0) {
        const char* env = getenv("ANDROID_EMU_WHPX_MAP_ON_TOUCH");

        enabled = whp_dispatch.WHvAdviseGpaRange && (!env || strcmp(env, "0"));
    }
    return enabled && mr == current_machine->ram;
}

static void whpx_ram_add(hwaddr pa, uint64_t size, void* host) {
    WhpxRam* ram = g_new0(WhpxRam, 1);

    ram->pa = pa;
    ram->size = size;
    ram->host = host;
    ram->mapped = bitmap_new(whpx_ram_blocks(ram));
    AcquireSRWLockExclusive(&whpx_ram_lock);
    QLIST_INSERT_HEAD(&whpx_ram, ram, next);
    ReleaseSRWLockExclusive(&whpx_ram_lock);
}

static void whpx_ram_del(hwaddr pa, uint64_t size) {
    WhpxRam* ram;

    AcquireSRWLockExclusive(&whpx_ram_lock);
    QLIST_FOREACH(ram, &whpx_ram, next) {
        if (ram->pa == pa && ram->size == size) {
            for (uint64_t block = 0; block < whpx_ram_blocks(ram); block++) {
                whpx_ram_unmap_block(ram, block);
            }
            QLIST_REMOVE(ram, next);
            g_free(ram->mapped);
            g_free(ram);
            break;
        }
    }
    ReleaseSRWLockExclusive(&whpx_ram_lock);
}

static void whpx_update_mapping(hwaddr start_pa, ram_addr_t size, void* host_va, int add, int rom,
                                const char* name) {
    struct whpx_state* whpx = &whpx_global;
    HRESULT hr;

    /*
    if (add) {
        printf("WHPX: ADD PA:%p Size:%p, Host:%p, %s, '%s'\n",
               (void*)start_pa, (void*)size, host_va,
               (rom ? "ROM" : "RAM"), name);
    } else {
        printf("WHPX: DEL PA:%p Size:%p, Host:%p,      '%s'\n",
               (void*)start_pa, (void*)size, host_va, name);
    }
    */

    if (add) {
        hr = whp_dispatch.WHvMapGpaRange(whpx->partition,
                                         host_va,
                                         start_pa,
                                         size,
                                         (WHvMapGpaRangeFlagRead |
                                          WHvMapGpaRangeFlagExecute |
                                          (rom ? 0 : WHvMapGpaRangeFlagWrite)));
    } else {
        hr = whp_dispatch.WHvUnmapGpaRange(whpx->partition,
                                           start_pa,
                                           size);
    }

    if (FAILED(hr)) {
        error_report("WHPX: Failed to %s GPA range '%s' PA:%p, Size:%p bytes,"
                     " Host:%p, hr=%08lx",
                     (add ? "MAP" : "UNMAP"), name,
                     (void *)(uintptr_t)start_pa, (void *)size, host_va, hr);
    }
}

static void whpx_process_section(MemoryRegionSection* section, int add) {
    MemoryRegion* mr = section->mr;
    hwaddr start_pa = section->offset_within_address_space;
    ram_addr_t size = int128_get64(section->size);
    unsigned int delta;
    uint64_t host_va;

    if (!memory_region_is_ram(mr)) {
        return;
    }

    /*
    if (memory_region_is_user_backed(mr)) {
        return;
    }
    */

    delta = qemu_real_host_page_size() - (start_pa & ~qemu_real_host_page_mask());
    delta &= ~qemu_real_host_page_mask();
    if (delta > size) {
        return;
    }
    start_pa += delta;
    size -= delta;
    size &= qemu_real_host_page_mask();
    if (!size || (start_pa & ~qemu_real_host_page_mask())) {
        return;
    }

    host_va = (uintptr_t)memory_region_get_ram_ptr(mr) + section->offset_within_region + delta;

    if (whpx_map_on_touch(mr)) {
        if (add) {
            whpx_ram_add(start_pa, size, (void*)(uintptr_t)host_va);
        } else {
            whpx_ram_del(start_pa, size);
        }
        return;
    }

    whpx_update_mapping(start_pa, size, (void*)(uintptr_t)host_va, add, memory_region_is_romd(mr),
                        mr->name);
}

/*
// User backed memory region API
static WHV_MAP_GPA_RANGE_FLAGS
user_backed_flags_to_whpx(int flags) {
    WHV_MAP_GPA_RANGE_FLAGS whpx_flags = 0;
    if (flags & USER_BACKED_RAM_FLAGS_READ) {
        whpx_flags |= WHvMapGpaRangeFlagRead;
    }
    if (flags & USER_BACKED_RAM_FLAGS_WRITE) {
        whpx_flags |= WHvMapGpaRangeFlagWrite;
    }
    if (flags & USER_BACKED_RAM_FLAGS_EXEC) {
        whpx_flags |= WHvMapGpaRangeFlagExecute;
    }
    return whpx_flags;
}

static void whpx_user_backed_ram_map(uint64_t gpa, void* hva, uint64_t size, int
flags) { struct whpx_state *whpx = &whpx_global; HRESULT hr;

    hr = whpx_set_ram(hva, gpa, size, user_backed_flags_to_whpx(flags), 1 );

    if (FAILED(hr)) {
        error_report(
            "WHPX: Failed to map GPA range "
            "[0x%llx 0x%llx] to HVA %p. flags: 0x%x",
            (unsigned long long)gpa,
            (unsigned long long)(gpa + size),
            hva, flags);
    }
}

static void whpx_user_backed_ram_unmap(uint64_t gpa, uint64_t size) {
    struct whpx_state *whpx = &whpx_global;
    HRESULT hr;

    hr = whpx_set_ram(0, gpa, size, 0 , 0 );

    if (FAILED(hr)) {
        error_report(
            "WHPX: Failed to unmap GPA range "
            "[0x%llx 0x%llx]",
            (unsigned long long)gpa,
            (unsigned long long)(gpa + size));
    }
}
*/

static void whpx_region_add(MemoryListener* listener, MemoryRegionSection* section) {
    memory_region_ref(section->mr);
    whpx_process_section(section, 1);
}

static void whpx_region_del(MemoryListener* listener, MemoryRegionSection* section) {
    whpx_process_section(section, 0);
    memory_region_unref(section->mr);
}

static void whpx_transaction_begin(MemoryListener* listener) {}

static void whpx_transaction_commit(MemoryListener* listener) {}

static void whpx_log_sync(MemoryListener* listener, MemoryRegionSection* section) {
    MemoryRegion* mr = section->mr;

    /*
     * WHPX dirty-page tracking is not wired up in QEMU yet. When the VM is
     * stopped (e.g. save_snapshot()), ram_list_init_bitmaps() already sets the
     * initial migration bitmap to all-1s before the first sync, and vCPUs
     * cannot dirty further pages before ram_save_complete()'s final sync.
     */
    if (!memory_region_is_ram(mr) || !runstate_is_running()) {
        return;
    }

    memory_region_set_dirty(mr, 0, int128_get64(section->size));
}

static MemoryListener whpx_memory_listener = {
    .begin = whpx_transaction_begin,
    .commit = whpx_transaction_commit,
    .region_add = whpx_region_add,
    .region_del = whpx_region_del,
    .log_sync = whpx_log_sync,
    .priority = 10,
};

static void whpx_memory_init(void) {
    memory_listener_register(&whpx_memory_listener, &address_space_memory);
    /*
    qemu_set_user_backed_mapping_funcs(
        whpx_user_backed_ram_map,
        whpx_user_backed_ram_unmap);
    */
}

static void whpx_handle_interrupt(CPUState* cpu, int mask) {
    cpu->interrupt_request |= mask;

    if (!qemu_cpu_is_self(cpu)) {
        qemu_cpu_kick(cpu);
    }
}

/*
 * Partition support
 */
static void whpx_disable_xsave(struct whpx_state* whpx) {
    WHV_PROCESSOR_XSAVE_FEATURES xsave_cap;
    const char* keep;
    HRESULT hr;

    typedef int(CALLBACK * PFN_RTLGETVERSION)(PRTL_OSVERSIONINFOW lpVersionInformation);
    PFN_RTLGETVERSION pRtlGetVersion;
    HMODULE hDll = LoadLibrary("Ntdll.dll");
    pRtlGetVersion = (PFN_RTLGETVERSION)GetProcAddress(hDll, "RtlGetVersion");
    if (pRtlGetVersion) {
        RTL_OSVERSIONINFOW ovi = {0};
        ovi.dwOSVersionInfoSize = sizeof(ovi);
        int ntStatus = pRtlGetVersion(&ovi);
        // On Windows 11 (10.0.22000), CET will require xsave
        if (ntStatus == 0) {
            printf("WHPX on Windows %d.%d.%d detected.\n", ovi.dwMajorVersion, ovi.dwMinorVersion,
                   ovi.dwBuildNumber);
            if (ovi.dwMajorVersion >= 10 && ovi.dwBuildNumber >= 22000) return;
        }
    }

    if (!whpx_has_xsave()) {
        return;
    }

    /*
     * Keep XSAVE, and with it AVX, AVX2 and AVX-512 in the guest, on Windows 10
     * as well. It was turned off there because snapshots do not carry the XSAVE
     * state. Windows 11 cannot do without it and has always run like that
     * through this same code. ANDROID_EMU_WHPX_KEEP_XSAVE=0 turns it off again
     * on Windows 10; on Windows 11 the partition setup fails without XSAVE.
     */
    keep = getenv("ANDROID_EMU_WHPX_KEEP_XSAVE");
    if (!keep || keep[0] != '0') {
        /* Goldfish filters INFO by default; the launcher captures stderr. */
        fprintf(stderr, "WHPX: XSAVE and AVX kept on for the guest\n");
        return;
    }
    fprintf(stderr, "WHPX: XSAVE and AVX off (ANDROID_EMU_WHPX_KEEP_XSAVE=0)\n");

    xsave_cap.AsUINT64 = 0;
    hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                              WHvPartitionPropertyCodeProcessorXsaveFeatures,
                                              &xsave_cap, sizeof(xsave_cap));

    if (FAILED(hr)) {
        return;
    }

    whpx_xsave_cap.AsUINT64 = 0;
}

static void whpx_set_invariant_tsc_host(const char* what, HRESULT hr) {
    if (FAILED(hr)) {
        snprintf(whpx_invariant_tsc_host, sizeof(whpx_invariant_tsc_host), "%s (hr=%08lx)", what,
                 hr);
    } else {
        snprintf(whpx_invariant_tsc_host, sizeof(whpx_invariant_tsc_host), "%s", what);
    }
}

/*
 * Where the hypervisor offers the invariant TSC (processor feature bank 1) but
 * leaves it off for this partition, turn it on, so that the hypervisor treats
 * the guest's TSC accordingly. Everything else in the partition's own feature
 * banks is written back as it was read. Must run before WHvSetupPartition().
 *
 * Not every hypervisor offers this or knows the feature banks at all. That is
 * no error: whpx_cpuid_80000007_edx() gives the guest the bit in any case.
 *
 * Returns true if the property was changed. *defaults then holds the old value.
 */
static bool whpx_enable_invariant_tsc(struct whpx_state* whpx,
                                      WHV_PROCESSOR_FEATURES_BANKS* defaults) {
    WHV_PROCESSOR_FEATURES_BANKS banks = {.BanksCount = WHV_PROCESSOR_FEATURES_BANKS_COUNT};
    HRESULT hr;

    if (!whpx_invariant_tsc) {
        return false;
    }

    hr = whp_dispatch.WHvGetCapability(WHvCapabilityCodeProcessorFeaturesBanks, &banks,
                                       sizeof(banks), NULL);
    if (FAILED(hr)) {
        whpx_set_invariant_tsc_host("has no feature banks", hr);
        return false;
    }
    if (!banks.Bank1.TscInvariantSupport) {
        whpx_set_invariant_tsc_host("does not offer it", S_OK);
        return false;
    }

    memset(&banks, 0, sizeof(banks));
    banks.BanksCount = WHV_PROCESSOR_FEATURES_BANKS_COUNT;
    hr = whp_dispatch.WHvGetPartitionProperty(
            whpx->partition, WHvPartitionPropertyCodeProcessorFeaturesBanks, &banks,
            sizeof(banks), NULL);
    /* Without a complete value there is nothing safe to write back. */
    if (FAILED(hr) || banks.BanksCount < WHV_PROCESSOR_FEATURES_BANKS_COUNT) {
        whpx_set_invariant_tsc_host("offers it, partition features unreadable", hr);
        return false;
    }
    if (banks.Bank1.TscInvariantSupport) {
        whpx_set_invariant_tsc_host("offers it", S_OK);
        return false;
    }

    *defaults = banks;
    banks.Bank1.TscInvariantSupport = 1;
    hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                              WHvPartitionPropertyCodeProcessorFeaturesBanks,
                                              &banks, sizeof(banks));
    whpx_set_invariant_tsc_host(FAILED(hr) ? "refused to turn it on" : "turned it on", hr);
    return SUCCEEDED(hr);
}

/*
 * Controls whether we should intercept various exceptions on the guest,
 * namely breakpoint/single-step events.
 *
 * The 'exceptions' argument accepts a bitmask, e.g:
 * (1 << WHvX64ExceptionTypeDebugTrapOrFault) | (...)
 */
static HRESULT whpx_set_apic_mode(WHV_X64_LOCAL_APIC_EMULATION_MODE mode) {
    return whp_dispatch.WHvSetPartitionProperty(whpx_global.partition,
                                                WHvPartitionPropertyCodeLocalApicEmulationMode,
                                                &mode, sizeof(mode));
}

static HRESULT whpx_set_exception_exit_bitmap(UINT64 exceptions) {
    struct whpx_state* whpx = &whpx_global;
    WHV_PARTITION_PROPERTY prop = {
        0,
    };
    HRESULT hr;

    if (exceptions == whpx->exception_exit_bitmap) {
        return S_OK;
    }

    prop.ExceptionExitBitmap = exceptions;

    hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                              WHvPartitionPropertyCodeExceptionExitBitmap, &prop,
                                              sizeof(WHV_PARTITION_PROPERTY));

    if (SUCCEEDED(hr)) {
        whpx->exception_exit_bitmap = exceptions;
    }

    return hr;
}

static void whpx_set_kernel_irqchip(Object* obj, Visitor* v, const char* name, void* opaque,
                                    Error** errp) {
    struct whpx_state* whpx = &whpx_global;
    OnOffSplit mode;

    if (!visit_type_OnOffSplit(v, name, &mode, errp)) {
        return;
    }

    switch (mode) {
    case ON_OFF_SPLIT_ON:
        whpx->kernel_irqchip_allowed = true;
        whpx->kernel_irqchip_required = true;
        break;

    case ON_OFF_SPLIT_OFF:
        whpx->kernel_irqchip_allowed = false;
        whpx->kernel_irqchip_required = false;
        break;

    case ON_OFF_SPLIT_SPLIT:
        error_setg(errp, "WHPX: split irqchip currently not supported");
        error_append_hint(errp, "Try without kernel-irqchip or with kernel-irqchip=on|off");
        break;

    default:
        /*
         * The value was checked in visit_type_OnOffSplit() above. If
         * we get here, then something is wrong in QEMU.
         */
        abort();
    }
}

static int whpx_accel_init(AccelState* as, MachineState* ms) {
    struct whpx_state* whpx;
    int ret;
    HRESULT hr;
    WHV_CAPABILITY whpx_cap;
    UINT32 whpx_cap_size;
    WHV_PARTITION_PROPERTY prop;
    WHV_CAPABILITY_FEATURES features = {0};
    WHV_PROCESSOR_FEATURES_BANKS default_banks;
    const char* invtsc = getenv("ANDROID_EMU_WHPX_INVTSC");
    bool invtsc_enabled;

    whpx = &whpx_global;
    whpx_invariant_tsc = !invtsc || invtsc[0] != '0';

    if (!init_whp_dispatch()) {
        ret = -ENOSYS;
        goto error;
    }

    whpx->mem_quota = ms->ram_size;

    hr = whp_dispatch.WHvGetCapability(WHvCapabilityCodeHypervisorPresent, &whpx_cap,
                                       sizeof(whpx_cap), &whpx_cap_size);
    if (FAILED(hr) || !whpx_cap.HypervisorPresent) {
        error_report("WHPX: No accelerator found, hr=%08lx", hr);
        ret = -ENOSPC;
        goto error;
    }

    hr = whp_dispatch.WHvGetCapability(WHvCapabilityCodeFeatures, &features, sizeof(features),
                                       NULL);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to query capabilities, hr=%08lx", hr);
        ret = -EINVAL;
        goto error;
    }

    hr = whp_dispatch.WHvCreatePartition(&whpx->partition);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to create partition, hr=%08lx", hr);
        ret = -EINVAL;
        goto error;
    }

    /* Query the XSAVE capability of the partition. */
    hr = whp_dispatch.WHvGetPartitionProperty(
            whpx->partition, WHvPartitionPropertyCodeProcessorXsaveFeatures, &whpx_xsave_cap,
            sizeof(whpx_xsave_cap), &whpx_cap_size);

    /*
     * Windows version which don't support this property will return with the
     * specific error code.
     */
    if (FAILED(hr) && hr != WHV_E_UNKNOWN_PROPERTY) {
        error_report("WHPX: Failed to query XSAVE capability, hr=%08lx", hr);
        ret = -EINVAL;
        goto error;
    }

    /* Disable xsave until the WHPX xsave API's have not been plumbed in */
    whpx_disable_xsave(whpx);

    memset(&prop, 0, sizeof(WHV_PARTITION_PROPERTY));
    prop.ProcessorCount = ms->smp.cpus;
    hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                              WHvPartitionPropertyCodeProcessorCount, &prop,
                                              sizeof(WHV_PARTITION_PROPERTY));

    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to set partition core count to %d,"
                " hr=%08lx",
                ms->smp.cores, hr);
        ret = -EINVAL;
        goto error;
    }

    /* Keep using the software APIC if the full kernel APIC requires
     * supplemental entry points that this version of Windows lacks. */
    bool kernel_irqchip_available =
        features.LocalApicEmulation &&
        whp_dispatch.WHvGetVirtualProcessorInterruptControllerState2 &&
        whp_dispatch.WHvSetVirtualProcessorInterruptControllerState2 &&
        whp_dispatch.WHvRequestInterrupt;

    if (whpx->kernel_irqchip_required && !kernel_irqchip_available) {
        error_report(
                "WHPX: kernel irqchip requested, but unavailable. "
                "Try without kernel-irqchip or with kernel-irqchip=off");
        ret = -EINVAL;
        goto error;
    }

    if (whpx->kernel_irqchip_allowed && kernel_irqchip_available) {
        const char* x2apic = getenv("ANDROID_EMU_WHPX_X2APIC");
        warn_report("WHPX: setting APIC emulation mode in the hypervisor");
        whpx_x2apic = (!x2apic || strcmp(x2apic, "0")) &&
                      SUCCEEDED(whpx_set_apic_mode(WHvX64LocalApicEmulationModeX2Apic));
        hr = whpx_x2apic ? S_OK : whpx_set_apic_mode(WHvX64LocalApicEmulationModeXApic);
        if (FAILED(hr)) {
            error_report("WHPX: Failed to enable kernel irqchip hr=%08lx", hr);
            if (whpx->kernel_irqchip_required) {
                error_report("WHPX: kernel irqchip requested, but unavailable");
                ret = -EINVAL;
                goto error;
            }
        } else {
            whpx_irqchip_in_kernel = true;
        }
    }

    memset(&prop, 0, sizeof(WHV_PARTITION_PROPERTY));
    prop.ExtendedVmExits.X64MsrExit = 1;
    prop.ExtendedVmExits.X64CpuidExit = 1;
    /*if (whpx_apic_in_platform()) {
        prop.ExtendedVmExits.X64ApicInitSipiExitTrap = 1;
    }*/

    hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                              WHvPartitionPropertyCodeExtendedVmExits, &prop,
                                              sizeof(WHV_PARTITION_PROPERTY));

    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to enable partition extended X64MsrExit and"
                " X64CpuidExit hr=%08lx",
                hr);
        ret = -EINVAL;
        goto error;
    }

    UINT32 cpuidExitList[] = {1, 7, WHPX_CPUID_SIGNATURE, WHPX_CPUID_KVM_FEATURES,
                              0x80000001, 0x80000007, 0x80000021};
    hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                              WHvPartitionPropertyCodeCpuidExitList, cpuidExitList,
                                              RTL_NUMBER_OF(cpuidExitList) * sizeof(UINT32));

    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to enable partition extended CpuidExitList"
                " hr=%08lx",
                hr);
        ret = -EINVAL;
        goto error;
    }

    if (FAILED(hr)) {
        error_report(
                "WHPX: Failed to enable partition extended X64MsrExit and CpuidExit's"
                " hr=%08lx",
                hr);
        ret = -EINVAL;
        goto error;
    }

    whpx->exception_exit_bitmap = -1;
    hr = whpx_set_exception_exit_bitmap(0);
    if (FAILED(hr)) {
        error_report("WHPX: Failed to set exception exit bitmap, hr=%08lx", hr);
        ret = -EINVAL;
        goto error;
    }

    invtsc_enabled = whpx_enable_invariant_tsc(whpx, &default_banks);
    hr = whp_dispatch.WHvSetupPartition(whpx->partition);
    if (FAILED(hr) && invtsc_enabled) {
        /* Do not lose the VM over it: go back to the defaults and try again. */
        whpx_set_invariant_tsc_host("fails setup with it on", hr);
        hr = whp_dispatch.WHvSetPartitionProperty(whpx->partition,
                                                  WHvPartitionPropertyCodeProcessorFeaturesBanks,
                                                  &default_banks, sizeof(default_banks));
        if (SUCCEEDED(hr)) {
            hr = whp_dispatch.WHvSetupPartition(whpx->partition);
        }
    }
    if (FAILED(hr) && whpx_x2apic) {
        /* The hypervisor creates the partition only now, so it may refuse x2APIC only now. */
        warn_report("WHPX: no partition with x2APIC, hr=%08lx", hr);
        whpx_x2apic = false;
        hr = whpx_set_apic_mode(WHvX64LocalApicEmulationModeXApic);
        if (SUCCEEDED(hr)) {
            hr = whp_dispatch.WHvSetupPartition(whpx->partition);
        }
    }
    if (FAILED(hr)) {
        error_report("WHPX: Failed to setup partition, hr=%08lx", hr);
        ret = -EINVAL;
        goto error;
    }

    /* Goldfish filters INFO by default; the launcher captures stderr. */
    fprintf(stderr, "WHPX: guest APIC mode: %s\n",
            whpx_x2apic ? "x2APIC" : whpx_irqchip_in_kernel() ? "xAPIC" : "in QEMU");

    whpx_memory_init();

    if (whp_dispatch.WHvSuspendPartitionTime) {
        /* A prepare callback runs ahead of all devices; stopping the GPU takes time. */
        qemu_add_vm_change_state_handler_prio_full(NULL, whpx_vm_state_change, NULL, NULL, 0);
    }

    /* cpu_interrupt_handler = whpx_handle_interrupt; */

    printf("Windows Hypervisor Platform accelerator is operational\n");
    return 0;

error:

    if (NULL != whpx->partition) {
        whp_dispatch.WHvDeletePartition(whpx->partition);
        whpx->partition = NULL;
    }

    return ret;
}

void whpx_cpu_synchronize_pre_resume(bool step_pending) {
    whpx_global.step_pending = step_pending;
}

static void whpx_accel_class_init(ObjectClass* oc, const void* data) {
    AccelClass* ac = ACCEL_CLASS(oc);
    ac->name = "WHPX";
    ac->init_machine = whpx_accel_init;
    ac->allowed = &whpx_allowed;

    object_class_property_add(oc, "kernel-irqchip", "on|off|split", NULL, whpx_set_kernel_irqchip,
                              NULL, NULL);
    object_class_property_set_description(oc, "kernel-irqchip", "Configure WHPX in-kernel irqchip");
}

static void whpx_accel_instance_init(Object* obj) {
    struct whpx_state* whpx = &whpx_global;

    memset(whpx, 0, sizeof(struct whpx_state));
    /* Turn on kernel-irqchip, by default */
    whpx->kernel_irqchip_allowed = true;
}

static const TypeInfo whpx_accel_type = {
    .name = ACCEL_CLASS_NAME("whpx"),
    .parent = TYPE_ACCEL,
    .instance_init = whpx_accel_instance_init,
    .class_init = whpx_accel_class_init,
};

static void whpx_type_init(void) {
    type_register_static(&whpx_accel_type);
}

bool init_whp_dispatch() {
    char* lib_name;
    HMODULE hLib;

    if (whp_dispatch_initialized) return true;

#define WHP_LOAD_FIELD(return_type, function_name, signature)                                  \
    whp_dispatch.function_name = (function_name##_t)GetProcAddress(hLib, #function_name);      \
    if (!whp_dispatch.function_name) {                                                         \
        error_report("Could not load function %s from library %s.", #function_name, lib_name); \
        goto error;                                                                            \
    }

#define WHP_LOAD_FIELD_OPTIONAL(return_type, function_name, signature) \
    whp_dispatch.function_name = \
        (function_name##_t)GetProcAddress(hLib, #function_name); \
    if (!whp_dispatch.function_name) { \
        warn_report("WHPX: Optional API %s is unavailable; skipping", \
                    #function_name); \
    }

    lib_name = "WinHvPlatform.dll";
    hWinHvPlatform = LoadLibrary(lib_name);
    if (!hWinHvPlatform) {
        error_report("Could not load library %s.", lib_name);
        goto error;
    }
    hLib = hWinHvPlatform;
    LIST_WINHVPLATFORM_FUNCTIONS(WHP_LOAD_FIELD)

    WHV_CAPABILITY_FEATURES features = {0};
    UINT32 written_size = 0;
    HRESULT hr = whp_dispatch.WHvGetCapability(WHvCapabilityCodeFeatures, &features,
                                               sizeof(features), &written_size);
    if (SUCCEEDED(hr) && features.LocalApicEmulation) {
        warn_report("WHPX: Loading supplemental APIs (APIC emulation supported)");
        LIST_WINHVPLATFORM_FUNCTIONS_SUPPLEMENTAL(WHP_LOAD_FIELD_OPTIONAL)
    } else {
        warn_report("WHPX: Supplemental APIs NOT loaded (APIC emulation NOT supported)");
    }

    lib_name = "WinHvEmulation.dll";
    HMODULE hWinHvEmulation = LoadLibrary(lib_name);
    if (!hWinHvEmulation) {
        error_report("Could not load library %s.", lib_name);
        goto error;
    }
    hLib = hWinHvEmulation;
    LIST_WINHVEMULATION_FUNCTIONS(WHP_LOAD_FIELD)

    whp_dispatch_initialized = true;
    return true;

error:

    if (hWinHvPlatform) FreeLibrary(hWinHvPlatform);
    if (hWinHvEmulation) FreeLibrary(hWinHvEmulation);
    return false;
}

type_init(whpx_type_init);
