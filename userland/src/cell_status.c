#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int
number(const char *name)
{
	int value = -1;
	size_t size = sizeof(value);
	if (sysctlbyname(name, &value, &size, NULL, 0) != 0) return -1;
	return value;
}

static void
text(const char *name)
{
	char value[256] = {0};
	size_t size = sizeof(value);
	if (sysctlbyname(name, value, &size, NULL, 0) != 0) value[0] = 0;
	printf("cell-status: %s=%s\n", name, value);
}

static void
interface(void)
{
	struct ifaddrs *list = NULL, *item;
	if (getifaddrs(&list) != 0) return;
	for (item = list; item != NULL; item = item->ifa_next) {
		if (item->ifa_addr == NULL || item->ifa_addr->sa_family != AF_INET ||
		    strcmp(item->ifa_name, "en1") != 0) continue;
		char address[INET_ADDRSTRLEN];
		if (inet_ntop(AF_INET, &((struct sockaddr_in *)item->ifa_addr)->sin_addr,
		    address, sizeof(address)) != NULL)
			printf("cell-status: en1_ipv4=%s flags=%#x\n", address, item->ifa_flags);
	}
	freeifaddrs(list);
}

int
main(int argc, char **argv)
{
	int delay = argc > 1 ? atoi(argv[1]) : 60;
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (unsigned sample = 0; sample < 3; sample++) {
		if (delay > 0) sleep((unsigned)delay);
		printf("cell-status: sample=%u\n", sample);
	text("kern.hakios.cellular_operator");
	text("kern.hakios.cellular_mcfg_active");
	text("kern.hakios.cellular_mcfg_description");
	text("kern.hakios.cellular_ims_profile_name");
	text("kern.hakios.cellular_ims_profile_apn");
	text("kern.hakios.cellular_ims_ip");
	text("kern.hakios.cellular_ims_pcscf");
	printf("cell-status: up=%d registered=%d bars=%d dbm=%d radio=%d data=%d mtu=%d\n",
	    number("kern.hakios.cellular_up"), number("kern.hakios.cellular_registered"),
	    number("kern.hakios.cellular_bars"), number("kern.hakios.cellular_dbm"),
	    number("kern.hakios.cellular_radio"), number("kern.hakios.cellular_data"),
	    number("kern.hakios.cellular_mtu"));
	printf("cell-status: ims_ready=%d ims_result=%d ims_error=%d family=%d profile_index=%d profile_result=%d profile_error=%d pdp=%d\n",
	    number("kern.hakios.cellular_ims_ready"), number("kern.hakios.cellular_ims_result"),
	    number("kern.hakios.cellular_ims_error"), number("kern.hakios.cellular_ims_family"),
	    number("kern.hakios.cellular_ims_profile_index"), number("kern.hakios.cellular_ims_profile_result"),
	    number("kern.hakios.cellular_ims_profile_error"), number("kern.hakios.cellular_ims_profile_pdp_type"));
	interface();
	}
	return 0;
}
