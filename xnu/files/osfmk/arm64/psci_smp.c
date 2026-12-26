/*
 * More than one processor on generic (non-Apple) ARMv8 boards.
 *
 * On Apple hardware the other cores are powered up by closed drivers. Here
 * the firmware does it, through the standard power interface of ARM systems
 * (PSCI): CPU_ON starts a core at an address of the caller's choice, CPU_OFF
 * stops the calling core for good. The address we give is the kernel's own
 * reset vector (LowResetVectorBase in start.s), so that a new core takes the
 * path Apple's cores take: it finds its cpu data by its MPIDR, turns the MMU
 * on and comes out in arm_init_cpu(). The calls are made with SMC or, under
 * a hypervisor that implements them itself, with HVC; the boot loader says
 * which (/chosen/psci-method).
 *
 * The platform expert (iokit/Kernel/GenericARMPE.cpp) registers the cores of
 * the device tree and starts them here, one after the other. Signals between
 * processors are interrupts of the GIC (gic_v3_irq.c).
 *
 * A new core begins with its MMU and caches off, and what it reads then it
 * reads from memory. On real hardware that is not the same as what the
 * running processors see: under Qualcomm's hypervisor (the phone this was
 * written for) a line that is dirty in another core's cache is simply not
 * there yet. QEMU has no cache and shows none of this. So before CPU_ON
 * everything that core will read before its MMU is on is written back to
 * memory (psci_smp_start_cpu()), and what it writes in that state is read
 * only after throwing away the reader's cached copy.
 *
 * The other half is the way out. The kernel ends by returning to the boot
 * loader (loader_return.c), and the loader gets back only what it started:
 * one core, the boot processor's. psci_smp_stop_others() makes every other
 * core switch itself off first, wherever it is.
 */
#include <mach/mach_types.h>
#include <kern/clock.h>
#include <kern/cpu_number.h>
#include <kern/debug.h>
#include <kern/kalloc.h>
#include <kern/misc_protos.h>
#include <libkern/kernel_mach_header.h>
#include <machine/atomic.h>
#include <arm/caches_internal.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/machine_routines.h>
#include <arm64/proc_reg.h>
#include <arm64/psci_smp.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/board_config.h>
#include <vm/pmap.h>

#if defined(GENERIC_PSCI_SMP)

#define PSCI_CPU_OFF            0x84000002u
#define PSCI_CPU_ON             0xC4000003u
#define PSCI_VERSION            0x84000000u
#define PSCI_FEATURES           0x8400000Au
#define PSCI_CPU_SUSPEND        0xC4000001u
#define PSCI_AFFINITY_INFO      0xC4000004u
#define PSCI_IDLE_CORE_STATE    0x40000004u
#define PSCI_IDLE_MIN_RES_C0_US (3934u + 1000u)
#define PSCI_IDLE_MIN_RES_C1_US (4488u + 1000u)
#define PSCI_AFFINITY_OFF       1

#define PSCI_SMP_START_SECONDS  5       /* how long a started core is waited for */
#define PSCI_SMP_STOP_SECONDS   3       /* ... and the cores that were told to stop */

extern void loader_return(void);
extern void loader_log_putc(char c);
extern unsigned long gVirtBase, gPhysBase;

/* The firmware is called with HVC, not SMC. (start.s reads this too, at its physical address.) */
uint32_t psci_smp_hvc;

/*
 * Left by a core that took an exception between its first instruction and the kernel's vectors
 * (Lsecondary_early_exception in start.s). That core writes it with its cache off; it has a
 * cache line to itself so that looking at memory does not disturb anything else.
 */
struct psci_smp_start_fault {
	uint64_t valid, mpidr, esr, elr, far, lr, sp, unused;
} psci_smp_start_fault __attribute__((aligned(64)));
_Static_assert(sizeof(struct psci_smp_start_fault) == 64, "one cache line");

static uint32_t psci_smp_cpu_stage[MAX_CPUS];   /* PSCI_SMP_CPU_*, by cpu number */
static uint32_t psci_smp_started;               /* a bit per core that CPU_ON was granted for */

static int      psci_smp_stop_owner = -1;       /* the processor that began the return to the boot loader */
static bool     psci_smp_boot_wanted;           /* it was not the boot processor: that one is to finish */
static bool     psci_smp_boot_busy;             /* ... and has begun to */
static bool     psci_smp_stopping;              /* every other core switches itself off */

static int64_t
psci_call(uint64_t function, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
	register uint64_t x0 __asm__("x0") = function;
	register uint64_t x1 __asm__("x1") = arg1;
	register uint64_t x2 __asm__("x2") = arg2;
	register uint64_t x3 __asm__("x3") = arg3;

	if (psci_smp_hvc) {
		__asm__ volatile ("hvc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
                    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	} else {
		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
                    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	}
	return (int64_t)x0;
}

static const char *
psci_error(int64_t status)
{
	static const char *const names[] = {
		"success", "not supported", "invalid parameters", "denied", "already on", "on pending",
		"internal failure", "not present", "disabled", "invalid address",
	};

	return (status <= 0 && status > -(int64_t)(sizeof(names) / sizeof(names[0]))) ? names[-status] : "?";
}

void
psci_smp_init(void)
{
	DTEntry chosen;
	void const *prop;
	unsigned int size;

	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	    SecureDTGetProperty(chosen, "psci-method", &prop, &size) == kSuccess &&
	    size >= 3 && strncmp((const char *)prop, "hvc", 3) == 0) {
		psci_smp_hvc = 1;
	}
}

/* A processor other than the boot processor says how far it has come. */
void
psci_smp_cpu_reached(uint32_t stage)
{
	os_atomic_store(&psci_smp_cpu_stage[cpu_number()], stage, release);
}

/* ... all the way: from GenericARMCPU::initCPU(), where the scheduler takes it. */
void
psci_smp_cpu_running(void)
{
	psci_smp_cpu_reached(PSCI_SMP_CPU_RUNNING);
}

static void
psci_smp_clean_segment(const char *name)
{
	unsigned long size = 0;
	vm_offset_t start = (vm_offset_t)getsegdatafromheader(&_mh_execute_header, name, &size);

	if (start != 0 && size != 0) {
		CleanPoC_DcacheRegion(start, size);
	}
}

/*
 * Start a registered processor: the platform's half of cpu_start(). Waits until the core has
 * joined the scheduler, and says what became of it if it has not: on a phone the log is all
 * there is to go by.
 */
kern_return_t
psci_smp_start_cpu(int cpu)
{
	cpu_data_t *cdp = cpu_datap(cpu);
	uint32_t phys_id = cdp->cpu_phys_id, stage;
	uint64_t entry = ml_static_vtop((vm_offset_t)&LowResetVectorBase);
	uint64_t now, deadline;
	int64_t status;

	/*
	 * What that core reads with its MMU off: the code and the page tables of start.s, and what
	 * the reset vector finds its way by (ResetHandlerData, CpuDataEntries, the boot arguments,
	 * cpu_ttep, psci_smp_hvc ...), all of it in the kernel's own segments; and the cpu data of
	 * every processor, which the reset vector goes through looking for its own.
	 * Clean, not flush: the processors that are running keep using all of it.
	 */
	psci_smp_start_fault.valid = 0;
	psci_smp_clean_segment("__TEXT");
	psci_smp_clean_segment("__DATA_CONST");
	psci_smp_clean_segment("__TEXT_EXEC");
	psci_smp_clean_segment("__DATA");
	psci_smp_clean_segment("__BOOTDATA");
	for (int other = 0; other <= ml_get_max_cpu_number(); other++) {
		if (cpu_datap(other) != NULL) {
			CleanPoC_DcacheRegion((vm_offset_t)cpu_datap(other), sizeof(cpu_data_t));
		}
	}
	__builtin_arm_dsb(DSB_SY);

	os_atomic_store(&psci_smp_cpu_stage[cpu], PSCI_SMP_CPU_ASKED, release);
	status = psci_call(PSCI_CPU_ON, phys_id, entry, 0);
	if (status != 0) {
		os_atomic_store(&psci_smp_cpu_stage[cpu], 0, release);
		printf("psci: cpu %d (MPIDR 0x%x) was not started: the firmware answers %lld (%s)\n",
		    cpu, phys_id, status, psci_error(status));
		return KERN_FAILURE;
	}
	os_atomic_or(&psci_smp_started, 1u << cpu, relaxed);

	clock_interval_to_deadline(PSCI_SMP_START_SECONDS, NSEC_PER_SEC, &deadline);
	do {
		stage = os_atomic_load(&psci_smp_cpu_stage[cpu], acquire);
		if (stage >= PSCI_SMP_CPU_RUNNING) {
			return KERN_SUCCESS;
		}
		/* memory, not this processor's copy of it */
		FlushPoC_DcacheRegion((vm_offset_t)&psci_smp_start_fault, sizeof(psci_smp_start_fault));
		if (psci_smp_start_fault.valid != 0) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
		now = mach_absolute_time();
	} while (now < deadline);

	if (psci_smp_start_fault.valid != 0) {
		struct psci_smp_start_fault *f = &psci_smp_start_fault;
		uint64_t to_virtual = gVirtBase - gPhysBase;

		printf("psci: cpu %d (MPIDR 0x%llx) took an exception on its way in and has switched itself off: "
		    "ESR 0x%llx ELR 0x%llx FAR 0x%llx LR 0x%llx SP 0x%llx (ELR and LR as kernel addresses: 0x%llx 0x%llx)\n",
		    cpu, f->mpidr, f->esr, f->elr, f->far, f->lr, f->sp, f->elr + to_virtual, f->lr + to_virtual);
		os_atomic_andnot(&psci_smp_started, 1u << cpu, relaxed);        /* nothing of it is left to stop */
	} else {
		printf("psci: cpu %d (MPIDR 0x%x) was started %d seconds ago and has not joined: %s\n",
		    cpu, phys_id, PSCI_SMP_START_SECONDS,
		    stage >= PSCI_SMP_CPU_IN_KERNEL ? "it got as far as arm_init_cpu()" : "no sign of it since the firmware took the request");
	}
	return KERN_FAILURE;
}

/*
 * The calling processor switches itself off. Its interrupted work, if any, is abandoned where
 * it was: only for the end of the system.
 */
void
psci_smp_cpu_off(void)
{
	__builtin_arm_wsr("DAIFSet", DAIFSC_ALL);
	/* leave nothing behind that would interrupt a core that is no longer there */
	__builtin_arm_wsr64("CNTV_CTL_EL0", CNTV_CTL_EL0_IMASKED);
	gic_v3_irq_cpu_shutdown();
	os_atomic_store(&psci_smp_cpu_stage[cpu_number()], PSCI_SMP_CPU_OFF, release);
	__builtin_arm_dsb(DSB_SY);

	(void) psci_call(PSCI_CPU_OFF, 0, 0, 0);
	for (;;) {
		__builtin_arm_wfi();    /* the firmware refused: stay out of the way all the same */
	}
}

static void
psci_smp_note(const char *what, int cpu)
{
	static const char prefix[] = "\npsci: cpu ";

	for (const char *c = prefix; *c; c++) {
		loader_log_putc(*c);
	}
	loader_log_putc((char)('0' + cpu));
	for (const char *c = what; *c; c++) {
		loader_log_putc(*c);
	}
}

/* Tell every core but this one to switch itself off (psci_smp_stop_here() is where they hear it). */
static void
psci_smp_stop_rest(void)
{
	int me = cpu_number(), max_cpu = ml_get_max_cpu_number();

	os_atomic_store(&psci_smp_stopping, true, release);
	__builtin_arm_dsb(DSB_SY);
	for (int cpu = 0; cpu <= max_cpu; cpu++) {
		cpu_data_t *cdp = cpu_datap(cpu);

		if (cpu != me && cdp != NULL && (cpu == master_cpu || (psci_smp_started & (1u << cpu)))) {
			gic_v3_irq_signal_stop(cdp->cpu_phys_id);
		}
	}
	/* for those that wait with their interrupts off (wait_while_mp_kdp_trap(), after a panic) */
	__builtin_arm_sev();
}

/*
 * The system is going back to the boot loader (loader_return()). Returns on the boot processor
 * only, once the other cores are off -- or have been given up on. On any other processor it
 * does not return: that one hands the job to the boot processor, which the loader's side of
 * the return belongs to, and switches itself off like the rest.
 */
void
psci_smp_stop_others(void)
{
	int me, max_cpu;
	uint64_t now, deadline;

	if (psci_smp_started == 0) {
		return;                 /* there is only this one */
	}
	__builtin_arm_wsr("DAIFSet", DAIFSC_ALL);
	me = cpu_number();
	max_cpu = ml_get_max_cpu_number();
	if (!os_atomic_cmpxchg(&psci_smp_stop_owner, -1, me, acq_rel) && psci_smp_stop_owner != me && me != master_cpu) {
		psci_smp_cpu_off();     /* another processor is at it already */
	}

	if (me != master_cpu) {
		/*
		 * Nobody is stopped before the boot processor has answered: a core that is switched
		 * off while it holds a lock the boot processor is waiting for would take the return
		 * with it.
		 */
		psci_smp_note(" ends the system: the return to the boot loader is the boot processor's to make\n", me);
		os_atomic_store(&psci_smp_boot_wanted, true, release);
		__builtin_arm_dsb(DSB_SY);
		gic_v3_irq_signal_stop(cpu_datap(master_cpu)->cpu_phys_id);
		__builtin_arm_sev();
		now = mach_absolute_time();
		nanoseconds_to_absolutetime(PSCI_SMP_STOP_SECONDS * NSEC_PER_SEC, &deadline);
		deadline += now;
		while (!os_atomic_load(&psci_smp_stopping, acquire) && now < deadline) {
			now = mach_absolute_time();
		}
		if (!os_atomic_load(&psci_smp_stopping, acquire)) {
			/*
			 * It does not hear (stuck with its interrupts off). There is no return without
			 * it; a loader that watches from its own core will find the kernel silent and
			 * take the log as it is, and so this goes into the log.
			 */
			psci_smp_note(" cannot return to the boot loader and the boot processor does not answer: all cores stop here\n", me);
			psci_smp_stop_rest();
		}
		psci_smp_cpu_off();
	}

	psci_smp_stop_rest();
	now = mach_absolute_time();
	nanoseconds_to_absolutetime(PSCI_SMP_STOP_SECONDS * NSEC_PER_SEC, &deadline);
	deadline += now;
	for (int cpu = 0; cpu <= max_cpu; cpu++) {
		cpu_data_t *cdp = cpu_datap(cpu);

		if (cpu == me || cdp == NULL || !(psci_smp_started & (1u << cpu))) {
			continue;
		}
		while (now < deadline) {
			if (os_atomic_load(&psci_smp_cpu_stage[cpu], acquire) == PSCI_SMP_CPU_OFF) {
				/* it has said it is going; the firmware knows when it has gone (if it can tell at all) */
				int64_t state = psci_call(PSCI_AFFINITY_INFO, cdp->cpu_phys_id, 0, 0);

				if (state == PSCI_AFFINITY_OFF || state < 0) {
					break;
				}
			}
			now = mach_absolute_time();
		}
		if (os_atomic_load(&psci_smp_cpu_stage[cpu], acquire) != PSCI_SMP_CPU_OFF &&
		    psci_call(PSCI_AFFINITY_INFO, cdp->cpu_phys_id, 0, 0) != PSCI_AFFINITY_OFF) {
			psci_smp_note(" did not stop: it is left running\n", cpu);
		}
	}
}

/*
 * Where a processor learns that the system is ending: the interrupt psci_smp_stop_rest() sends,
 * and the loop in which the processors wait while another one panics (they have their
 * interrupts off there). Comes back if there is nothing of the kind going on.
 */
void
psci_smp_stop_here(void)
{
	if (psci_smp_started == 0) {
		return;
	}
	if (cpu_number() != master_cpu) {
		if (os_atomic_load(&psci_smp_stopping, acquire)) {
			psci_smp_cpu_off();
		}
		return;
	}
	if (os_atomic_load(&psci_smp_boot_wanted, acquire) && !psci_smp_boot_busy) {
		psci_smp_boot_busy = true;
		loader_return();        /* stops the rest (psci_smp_stop_others()); back only if no loader listens */
		for (;;) {
			__builtin_arm_wfi();
		}
	}
}


/*
 * Idle processors: per-core PSCI power collapse (boot-arg psci_idle=1, default 0 WFI).
 *
 * SM8350 rail-pc (0x40000004) loses core context and stops the local timer; cores wake
 * through LowResetVectorBase -> resume_idle_cpu -> arm_init_idle_cpu -> psci_smp_idle_resume().
 * The boot processor (master_cpu) acts as keeper: it never enters power collapse, keeps its
 * timer, and wakes sleeping cores with GIC SGI at their deadlines.
 */
extern uintptr_t resume_idle_cpu;
extern bool cpu_interrupt_is_pending(void);
extern int setPop(uint64_t time);
extern void ClearIdlePop(boolean_t wfi);

static int64_t
psci_suspend_call(uint64_t state, uint64_t entry)
{
	register uint64_t x0 __asm__("x0") = PSCI_CPU_SUSPEND;
	register uint64_t x1 __asm__("x1") = 0;
	register uint64_t x2 __asm__("x2") = state;
	register uint64_t x3 __asm__("x3") = entry;
	register uint64_t x4 __asm__("x4") = 0;

	if (psci_smp_hvc) {
		__asm__ volatile ("hvc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4) : :
		    "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	} else {
		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4) : :
		    "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	}
	return (int64_t)(int32_t)(uint32_t)x0;
}

static uint32_t psci_idle_init_state; /* 0 = uninit, 1 = initializing, 2 = ready */
static bool psci_idle_possible;
static uint32_t psci_idle_depth;
static uint32_t psci_idle_state = PSCI_IDLE_CORE_STATE;
static uint64_t psci_idle_min_ticks[2];
static uint64_t psci_idle_entry;
static vm_address_t psci_resume_idle_paddr;

struct psci_idle_cpu {
	volatile uint64_t wake_at;
	volatile uint64_t start;
	volatile uint32_t state;
	volatile uint32_t armed;
	volatile uint32_t last_ret;
	uint64_t count, ticks, err_count;
} __attribute__((aligned(64)));
static struct psci_idle_cpu psci_idle_cpu[MAX_CPUS];
static volatile uint32_t psci_idle_asleep;

static unsigned
psci_idle_cluster(const cpu_data_t *cdp)
{
	return ((cdp->cpu_phys_id >> 8) & 0xffu) >= 4u ? 1u : 0u;
}

static void
psci_idle_init(void)
{
	uint32_t expected = 0;
	int64_t ver, feat;
	uint32_t depth = PSCI_DEPTH_WFI;

	if (__atomic_load_n(&psci_idle_init_state, __ATOMIC_ACQUIRE) == 2u) {
		return;
	}
	if (!__atomic_compare_exchange_n(&psci_idle_init_state, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return;
	}
	if (PE_parse_boot_argn("psci_idle", &depth, sizeof(depth))) {
		if (depth > PSCI_DEPTH_CORE) {
			depth = PSCI_DEPTH_CORE;
		}
		psci_idle_depth = depth;
	}
	(void)PE_parse_boot_argn("psci_state", &psci_idle_state, sizeof(psci_idle_state));
	nanoseconds_to_absolutetime((uint64_t)PSCI_IDLE_MIN_RES_C0_US * NSEC_PER_USEC, &psci_idle_min_ticks[0]);
	nanoseconds_to_absolutetime((uint64_t)PSCI_IDLE_MIN_RES_C1_US * NSEC_PER_USEC, &psci_idle_min_ticks[1]);
	ver = psci_call(PSCI_VERSION, 0, 0, 0);
	feat = (int32_t)ver >= 0x10000 ? psci_call(PSCI_FEATURES, PSCI_CPU_SUSPEND, 0, 0) : -1;
	if ((int32_t)feat >= 0) {
		psci_idle_entry = ml_static_vtop((vm_offset_t)&LowResetVectorBase);
		psci_resume_idle_paddr = ml_static_vtop((vm_offset_t)&resume_idle_cpu);
		__atomic_store_n(&psci_idle_possible, true, __ATOMIC_RELEASE);
		kprintf("psci: idle: version %u.%u cpu_suspend=0x%x state=%#x min=%u/%u us psci_idle=%u\n",
		    ((uint32_t)ver >> 16) & 0x7fffu, (uint32_t)ver & 0xffffu, (uint32_t)feat, psci_idle_state,
		    PSCI_IDLE_MIN_RES_C0_US, PSCI_IDLE_MIN_RES_C1_US, psci_idle_depth);
	} else {
		psci_idle_depth = PSCI_DEPTH_WFI;
		kprintf("psci: idle: version=%lld cpu_suspend=%lld: WFI only\n",
		    (long long)(int32_t)ver, (long long)(int32_t)feat);
	}
	__atomic_store_n(&psci_idle_init_state, 2u, __ATOMIC_RELEASE);
}

int
psci_smp_idle_depth(void)
{
	psci_idle_init();
	return (int)__atomic_load_n(&psci_idle_depth, __ATOMIC_RELAXED);
}

int
psci_smp_set_idle(int depth)
{
	psci_idle_init();
	if (depth < PSCI_DEPTH_WFI || depth > PSCI_DEPTH_CORE) {
		return KERN_INVALID_ARGUMENT;
	}
	if (depth > PSCI_DEPTH_WFI && !__atomic_load_n(&psci_idle_possible, __ATOMIC_ACQUIRE)) {
		return KERN_NOT_SUPPORTED;
	}
	__atomic_store_n(&psci_idle_depth, (uint32_t)depth, __ATOMIC_RELEASE);
	return KERN_SUCCESS;
}

void
psci_smp_idle_keeper_tick(void)
{
	cpu_data_t *cdp = getCpuDatap();
	int keeper = master_cpu;
	uint64_t now, next = UINT64_MAX, own;
	uint32_t mask;

	if (__atomic_load_n(&psci_idle_init_state, __ATOMIC_ACQUIRE) != 2u ||
	    !__atomic_load_n(&psci_idle_possible, __ATOMIC_RELAXED) || cpu_number() != keeper) {
		return;
	}
	now = mach_absolute_time();
	mask = __atomic_load_n(&psci_idle_asleep, __ATOMIC_ACQUIRE);
	for (int cpu = 0; cpu <= ml_get_max_cpu_number() && cpu < MAX_CPUS; cpu++) {
		uint64_t wake;
		cpu_data_t *other;

		if ((mask & (1u << cpu)) == 0u || cpu == keeper) {
			continue;
		}
		wake = __atomic_load_n(&psci_idle_cpu[cpu].wake_at, __ATOMIC_ACQUIRE);
		if (wake == 0) {
			continue;
		}
		if (wake <= now) {
			other = cpu_datap(cpu);
			if (other != NULL) {
				gic_v3_irq_signal(other->cpu_phys_id);
			}
		} else if (wake < next) {
			next = wake;
		}
	}
	if (next == UINT64_MAX || ml_get_timer_pending()) {
		return;
	}
	own = cdp->rtcPop;
	if (cdp->cpu_idle_pop != 0 && cdp->cpu_idle_pop < own) {
		own = cdp->cpu_idle_pop;
	}
	if (next < own) {
		uint64_t delta = next > now ? next - now : 1;

		if (delta > 0x7fffffffULL) {
			delta = 0x7fffffffULL;
		}
		ml_set_decrementer((uint32_t)delta);
	}
}

void
psci_smp_idle_resume(void)
{
	int cpu = cpu_number();
	struct psci_idle_cpu *slot;

	if (cpu < 0 || cpu >= MAX_CPUS) {
		return;
	}
	slot = &psci_idle_cpu[cpu];
	if (__atomic_load_n(&slot->armed, __ATOMIC_ACQUIRE) == 0u) {
		return;
	}
	__atomic_store_n(&slot->armed, 0u, __ATOMIC_RELEASE);
	__atomic_fetch_and(&psci_idle_asleep, ~(1u << cpu), __ATOMIC_ACQ_REL);
	gic_v3_irq_cpu_resume();
	ClearIdlePop(FALSE);
	slot->last_ret = 0;
	slot->count++;
	slot->ticks += mach_absolute_time() - slot->start;
}

void
psci_smp_cpu_idle(void)
{
	cpu_data_t *cdp = getCpuDatap();
	int cpu = cpu_number();
	int keeper = master_cpu;
	struct psci_idle_cpu *slot;
	uint64_t now, pop;
	uint32_t depth;
	int64_t status;

	psci_idle_init();
	if (__atomic_load_n(&psci_idle_init_state, __ATOMIC_ACQUIRE) != 2u) {
		__builtin_arm_wfi();
		return;
	}
	depth = __atomic_load_n(&psci_idle_depth, __ATOMIC_RELAXED);
	if (cpu == keeper) {
		if (depth >= PSCI_DEPTH_CORE && __atomic_load_n(&psci_idle_possible, __ATOMIC_ACQUIRE)) {
			psci_smp_idle_keeper_tick();
		}
		__builtin_arm_wfi();
		return;
	}
	if (cpu < 0 || cpu >= MAX_CPUS || depth < PSCI_DEPTH_CORE ||
	    !__atomic_load_n(&psci_idle_possible, __ATOMIC_ACQUIRE)) {
		__builtin_arm_wfi();
		return;
	}
	now = mach_absolute_time();
	pop = cdp->rtcPop;
	if (cdp->cpu_idle_pop > now && (pop <= now || cdp->cpu_idle_pop < pop)) {
		pop = cdp->cpu_idle_pop;
	}
	if (pop <= now || (pop - now) < psci_idle_min_ticks[psci_idle_cluster(cdp)] || cpu_interrupt_is_pending()) {
		__builtin_arm_wfi();
		return;
	}
	/* Ensure reset vector jumps to resume_idle_cpu (not cold start_cpu) on rail-pc wake. */
	if (cdp->cpu_reset_handler != psci_resume_idle_paddr) {
		cdp->cpu_reset_handler = psci_resume_idle_paddr;
		CleanPoC_DcacheRegion((vm_offset_t)&cdp->cpu_reset_handler, sizeof(cdp->cpu_reset_handler));
	}
	slot = &psci_idle_cpu[cpu];
	slot->wake_at = pop;
	slot->start = now;
	slot->state = psci_idle_state;
	__atomic_store_n(&slot->armed, 1u, __ATOMIC_RELEASE);
	__atomic_fetch_or(&psci_idle_asleep, 1u << cpu, __ATOMIC_RELEASE);
	{
		cpu_data_t *k = cpu_datap(keeper);
		if (k != NULL) {
			gic_v3_irq_signal(k->cpu_phys_id);
		}
	}
	gic_v3_irq_cpu_suspend();
	__builtin_arm_dsb(DSB_SY);
	status = psci_suspend_call(slot->state, psci_idle_entry);

	__atomic_store_n(&slot->armed, 0u, __ATOMIC_RELEASE);
	__atomic_fetch_and(&psci_idle_asleep, ~(1u << cpu), __ATOMIC_ACQ_REL);
	gic_v3_irq_cpu_resume();
	slot->last_ret = (uint32_t)(int32_t)status;
	if (status == 0) {
		slot->count++;
		slot->ticks += mach_absolute_time() - slot->start;
		return;
	}
	slot->err_count++;
	kprintf("psci: idle: cpu %d (MPIDR 0x%x) state %#x failed: %lld; WFI from now on\n",
	    cpu, cdp->cpu_phys_id, slot->state, (long long)(int32_t)status);
	__atomic_store_n(&psci_idle_depth, PSCI_DEPTH_WFI, __ATOMIC_RELEASE);
	__builtin_arm_wfi();
}

int
psci_smp_idle_report(char *buf, size_t size)
{
	size_t n = 0;

	psci_idle_init();
	n += (size_t)scnprintf(buf + n, size - n, "depth=%u possible=%u state=%#x asleep=%#x\n",
	    __atomic_load_n(&psci_idle_depth, __ATOMIC_RELAXED),
	    __atomic_load_n(&psci_idle_possible, __ATOMIC_RELAXED), psci_idle_state,
	    __atomic_load_n(&psci_idle_asleep, __ATOMIC_RELAXED));
	for (int cpu = 0; cpu <= ml_get_max_cpu_number() && cpu < MAX_CPUS; cpu++) {
		struct psci_idle_cpu *slot = &psci_idle_cpu[cpu];
		cpu_data_t *cdp = cpu_datap(cpu);
		if (cdp == NULL) {
			continue;
		}
		n += (size_t)scnprintf(buf + n, size - n, "cpu%d phys=%#x count=%llu ticks=%llu err=%llu last=%d\n", cpu,
		    cdp->cpu_phys_id, slot->count, slot->ticks, slot->err_count, (int32_t)slot->last_ret);
	}
	return (int)n;
}

#endif /* defined(GENERIC_PSCI_SMP) */
