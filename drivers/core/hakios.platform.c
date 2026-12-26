/*
 * What the drivers share, kept apart from any one of them, so that each can be left out of the kernel on its own
 * (drivers/<subsystem>/conf, CONFIG_HAKIOS_*: docs/drivers-config.md).
 *
 *   the locks      of the hardware several drivers take turns at: the PMIC arbiter (the buttons, the flashlight, the
 *                  camera's regulators, the PMIC survey), the always-on processor's mailbox, the shared memory's
 *                  allocation and RPMh's sequencer (the Wi-Fi, audio DSP and modem bring-ups, the touch screen's
 *                  supply), and the SMMU's free match registers (Wi-Fi, sound, camera, modem). They were in
 *                  hakios.buttons.c and hakios.wifi.c, which the others then needed in the kernel to link.
 *   kern.hakios    the sysctl node the drivers hang theirs under (it was hakios.battery.c's)
 *   the list       of the drivers this kernel was built with: sysctl kern.hakios.drivers, and a line in the boot log,
 *                  so that a run says what was in it (hakios.drivers.h is made by tools/hakios-config.py kernel).
 */
#include <kern/locks.h>
#include <kern/startup.h>
#include <libkern/libkern.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "hakios.drivers.h"

/* kern.hakios: the node every driver of this port hangs its sysctls under (it was hakios.battery.c's) */
SYSCTL_NODE(_kern, OID_AUTO, hakios, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "redwood phone bits");

static LCK_GRP_DECLARE(hakios_platform_lock_group, "hakios-platform");

/*
 * One transfer at a time through the PMIC arbiter for this system, whoever asks: with two at once the arbiter drops
 * one ("the transfer was dropped"), as Linux never lets happen (one lock for the bus). A spin lock: it is taken
 * around a transfer of some tens of microseconds.
 */
static LCK_SPIN_DECLARE(spmi_lock, &hakios_platform_lock_group);

void
hakios_spmi_lock(void)
{
	lck_spin_lock(&spmi_lock);
}

void
hakios_spmi_unlock(void)
{
	lck_spin_unlock(&spmi_lock);
}

/*
 * What the DSPs' starts use while another may be at work beside them: the mailbox to the always-on processor, one
 * message at a time, and the allocation of items in the shared memory (whose hardware lock both take under the same
 * number, so it does not keep the two apart); RPMh's sequencer (TCS 0 of the RSC); a free match register and context
 * of the SMMU, found and taken.
 */
LCK_MTX_DECLARE(hakios_aop_mailbox_lock, &hakios_platform_lock_group);
LCK_MTX_DECLARE(hakios_smem_alloc_lock, &hakios_platform_lock_group);
LCK_MTX_DECLARE(hakios_rsc_lock, &hakios_platform_lock_group);
LCK_MTX_DECLARE(hakios_smmu_lock, &hakios_platform_lock_group);

static char hakios_drivers_string[] = HAKIOS_DRIVERS_LIST;

SYSCTL_STRING(_kern_hakios, OID_AUTO, drivers, CTLFLAG_RD | CTLFLAG_LOCKED, hakios_drivers_string, 0,
    "the drivers this kernel was built with (CONFIG_HAKIOS_* of its configuration, lowercase)");

static void
hakios_platform_init(void)
{
	printf("hakios-kernel: %d drivers built in (%s): %s\n", HAKIOS_DRIVERS_COUNT, HAKIOS_DRIVERS_CONFIG, hakios_drivers_string);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, hakios_platform_init);


#include <pexpert/arm64/board_config.h>
#if defined(GENERIC_PSCI_SMP)
extern int psci_smp_idle_depth(void);
extern int psci_smp_set_idle(int depth);
extern int psci_smp_idle_report(char *buf, size_t size);

static int
cpu_idle_depth_sysctl SYSCTL_HANDLER_ARGS
{
	int val = psci_smp_idle_depth();
	int error = sysctl_handle_int(oidp, &val, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	return psci_smp_set_idle(val) == KERN_SUCCESS ? 0 : EINVAL;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_idle_depth, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cpu_idle_depth_sysctl, "I", "CPU idle depth: 0 WFI, 1 PSCI core power collapse");

static int
cpu_idle_report_sysctl SYSCTL_HANDLER_ARGS
{
	char buf[1024];
	int len = psci_smp_idle_report(buf, sizeof(buf));
	if (len < 0) len = 0;
	if (len >= (int)sizeof(buf)) len = (int)sizeof(buf) - 1;
	buf[len] = '\0';
	return SYSCTL_OUT(req, buf, (size_t)len);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_idle, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cpu_idle_report_sysctl, "A", "PSCI per-core idle statistics");

static int
cpu_idle_print_sysctl SYSCTL_HANDLER_ARGS
{
	int val = 0;
	int error = sysctl_handle_int(oidp, &val, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL || val == 0) {
		return error;
	}
	char buf[1024];
	int len = psci_smp_idle_report(buf, sizeof(buf));
	if (len > 0) {
		if (len >= (int)sizeof(buf)) len = (int)sizeof(buf) - 1;
		buf[len] = '\0';
		printf("cpu_idle:\n%s", buf);
	}
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_idle_print, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cpu_idle_print_sysctl, "I", "write 1 to print PSCI idle statistics to kernel log");
#endif
