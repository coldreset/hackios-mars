#include "mini.h"

#define SYSPROTO_CONTROL 2
#define PF_SYSTEM_NUMBER 32
#define SOL_SOCKET_NUMBER 0xffff
#define MAX_KCTL_NAME 96
#define BT_GET_TERMIOS 0x40487413u
#define BT_SET_TERMIOS 0x80487414u
#define SYS_connect_number 98
#define SYS_setsockopt_number 105
#define SYS_getsockopt_number 118
#define SYS_poll_number 230
#define CSIZE_NUMBER 0x00000300u
#define CS8_NUMBER 0x00000300u
#define CSTOPB_NUMBER 0x00000400u
#define CREAD_NUMBER 0x00000800u
#define PARENB_NUMBER 0x00001000u
#define CLOCAL_NUMBER 0x00008000u
#define CRTSCTS_NUMBER 0x00030000u
#define CTLIOCGINFO_NUMBER 0xc0644e03ul

struct ctl_info_local {
	uint32_t ctl_id;
	char ctl_name[MAX_KCTL_NAME];
};

struct sockaddr_ctl_local {
	uint8_t sc_len;
	uint8_t sc_family;
	uint16_t ss_sysaddr;
	uint32_t sc_id;
	uint32_t sc_unit;
	uint32_t sc_reserved[5];
};

struct termios_local {
	uint64_t c_iflag, c_oflag, c_cflag, c_lflag;
	uint8_t c_cc[20];
	uint8_t c_pad[4];
	uint64_t c_ispeed, c_ospeed;
};

struct pollfd_local {
	int fd;
	short events, revents;
};

_Static_assert(sizeof(struct ctl_info_local) == 100, "kernel-control info ABI");
_Static_assert(sizeof(struct termios_local) == 72, "termios ABI");

static int
send_command(int fd, const uint8_t *command, size_t size)
{
	return write(fd, command, size) == (ssize_t)size ? 0 : -1;
}

static void
report_stage(int stage)
{
	sysctlbyname("kern.hakios.bt_native_test_result", NULL, NULL, &stage, sizeof(stage));
}

static int
command_complete(int fd, uint16_t opcode, uint8_t *parameters, size_t minimum)
{
	struct pollfd_local descriptor = { fd, 1, 0 };
	uint8_t packet[260];

	for (;;) {
		int ready = (int)mini_syscall(SYS_poll_number, (long)&descriptor, 1, 3000, 0, 0, 0);
		ssize_t size;

		if (ready <= 0) {
			printf("bt-native-test: timeout waiting for opcode %#x\n", opcode);
			return -1;
		}
		size = read(fd, packet, sizeof(packet));
		if (size < 7) {
			printf("bt-native-test: short HCI packet %zd\n", size);
			return -1;
		}
		if (packet[0] != 4 || packet[1] != 0x0e || size != 3 + packet[2]) {
			continue;
		}
		if ((uint16_t)(packet[4] | (uint16_t)packet[5] << 8) != opcode) {
			continue;
		}
		if (packet[6] != 0) {
			printf("bt-native-test: opcode %#x status %u\n", opcode, packet[6]);
			return -1;
		}
		if ((size_t)packet[2] < minimum) {
			printf("bt-native-test: opcode %#x has too few parameters\n", opcode);
			return -1;
		}
		if (parameters != NULL && minimum != 0) {
			memcpy(parameters, packet + 7, minimum);
		}
		return 0;
	}
}

int
main(int argc, char **argv, char **envp)
{
	static const uint8_t reset[] = { 1, 3, 0x0c, 0 };
	static const uint8_t version[] = { 1, 1, 0x10, 0 };
	static const uint8_t address[] = { 1, 9, 0x10, 0 };
	struct sockaddr_ctl_local address_ctl;
	struct ctl_info_local info;
	struct termios_local termios;
	uint8_t returned[16];
	unsigned nonzero = 0;
	uint32_t count = sizeof(termios), control_id;
	size_t control_id_size = sizeof(control_id);
	int fd, result = 1, connected = 0, last_error = 0, last_stage = 1;

	(void)argc;
	(void)argv;
	(void)envp;
	printf("bt-native-test: start\n");
	report_stage(1);
	for (unsigned attempt = 0; attempt < 90 && !connected; attempt++) {
		fd = socket(PF_SYSTEM_NUMBER, SOCK_STREAM, SYSPROTO_CONTROL);
		if (fd < 0) {
			report_stage(-2);
			printf("bt-native-test: socket failed %d\n", errno);
			return 1;
		}
		report_stage(2);
		last_stage = 2;
		control_id = 0;
		memset(&info, 0, sizeof(info));
		strcpy(info.ctl_name, "com.apple.uart.bluetooth");
		if (mini_syscall(SYS_ioctl, fd, CTLIOCGINFO_NUMBER, (long)&info, 0, 0, 0) == 0) {
			control_id = info.ctl_id;
		}
		if (control_id == 0) {
			control_id_size = sizeof(control_id);
			sysctlbyname("kern.hakios.bt_native_control_id", &control_id, &control_id_size, NULL, 0);
		}
		if (control_id != 0) {
			report_stage(3);
			last_stage = 3;
			memset(&address_ctl, 0, sizeof(address_ctl));
			address_ctl.sc_len = sizeof(address_ctl);
			address_ctl.sc_family = PF_SYSTEM_NUMBER;
			address_ctl.ss_sysaddr = SYSPROTO_CONTROL;
			address_ctl.sc_id = control_id;
			if (mini_syscall(SYS_connect_number, fd, (long)&address_ctl, sizeof(address_ctl), 0, 0, 0) == 0) {
				report_stage(4);
				last_stage = 4;
				connected = 1;
				break;
			}
		}
		last_error = errno;
		if (attempt == 0 || attempt == 44 || attempt == 89) {
			printf("bt-native-test: attempt %u lookup/connect errno=%d\n", attempt, last_error);
		}
		close(fd);
		fd = -1;
		usleep(1000000);
	}
	if (!connected) {
		report_stage(last_stage * 1000 + last_error);
		printf("bt-native-test: H4 controller did not become ready within 90 seconds; last errno=%d\n", last_error);
		goto out;
	}
	report_stage(4);
	if (mini_syscall(SYS_getsockopt_number, fd, SYSPROTO_CONTROL, BT_GET_TERMIOS, (long)&termios, (long)&count, 0) != 0 ||
	    count != sizeof(termios) || termios.c_ispeed != 115200 || termios.c_ospeed != 115200 ||
	    (termios.c_cflag & (CSIZE_NUMBER | PARENB_NUMBER | CSTOPB_NUMBER)) != CS8_NUMBER ||
	    (termios.c_cflag & CRTSCTS_NUMBER) != CRTSCTS_NUMBER) {
		report_stage(-3);
		printf("bt-native-test: termios contract is not 115200/8N1/CTS\n");
		goto out;
	}
	if (mini_syscall(SYS_setsockopt_number, fd, SYSPROTO_CONTROL, BT_SET_TERMIOS, (long)&termios, sizeof(termios), 0) != 0) {
		report_stage(-4);
		printf("bt-native-test: set termios failed %d\n", errno);
		goto out;
	}
	if (send_command(fd, reset, sizeof(reset)) != 0 || command_complete(fd, 0x0c03, NULL, 0) != 0) {
		report_stage(-5);
		goto out;
	}
	report_stage(5);
	if (send_command(fd, version, sizeof(version)) != 0 || command_complete(fd, 0x1001, returned, 8) != 0) {
		report_stage(-6);
		goto out;
	}
	report_stage(6);
	if (send_command(fd, address, sizeof(address)) != 0 || command_complete(fd, 0x1009, returned, 6) != 0) {
		report_stage(-7);
		goto out;
	}
	report_stage(7);
	for (unsigned i = 0; i < 6; i++) {
		nonzero |= returned[i];
	}
	if (nonzero == 0) {
		report_stage(-8);
		printf("bt-native-test: all-zero address\n");
		goto out;
	}
	report_stage(100);
	printf("bt-native-test: HCI Reset, Read Local Version and BD_ADDR readback passed; address not printed\n");
	result = 0;
out:
	close(fd);
	return result;
}
