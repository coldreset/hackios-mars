/*
 * pdp_netd — configure pdp_ip0 and SCDynamicStore IPv4/DNS from kern.hakios.cellular_* sysctls.
 *
 * Carrier-agnostic: contains no hardcoded IP addresses, DNS servers, APNs, or carrier names.
 * Leaves any active Wi-Fi (en0) primary service undisturbed.
 */
#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

typedef const struct __SCDynamicStore *SCDynamicStoreRef;
extern SCDynamicStoreRef SCDynamicStoreCreate(CFAllocatorRef allocator, CFStringRef name, void *callout, void *context);
extern CFPropertyListRef SCDynamicStoreCopyValue(SCDynamicStoreRef store, CFStringRef key);
extern Boolean SCDynamicStoreSetValue(SCDynamicStoreRef store, CFStringRef key, CFPropertyListRef value);
extern Boolean SCDynamicStoreRemoveValue(SCDynamicStoreRef store, CFStringRef key);

static volatile sig_atomic_t running = 1;

/* Minimal XNU route.h subset (iPhoneOS16.5.sdk omits <net/route.h>). */
#define HAK_RTM_ADD     0x1
#define HAK_RTM_DELETE  0x2
#define HAK_RTM_VERSION 5
#define HAK_RTF_UP      0x1
#define HAK_RTF_STATIC  0x800
#define HAK_RTA_DST     0x1
#define HAK_RTA_GATEWAY 0x2
#define HAK_RTA_NETMASK 0x4
struct hak_rt_metrics {
	uint32_t rmx_locks, rmx_mtu, rmx_hopcount, rmx_expire;
	uint32_t rmx_recvpipe, rmx_sendpipe, rmx_ssthresh, rmx_rtt;
	uint32_t rmx_rttvar, rmx_pksent, rmx_state, rmx_filler[3];
};
struct hak_rt_msghdr {
	uint16_t rtm_msglen;
	uint8_t  rtm_version, rtm_type;
	uint16_t rtm_index;
	int32_t  rtm_flags, rtm_addrs;
	int32_t  rtm_pid, rtm_seq, rtm_errno, rtm_use;
	uint32_t rtm_inits;
	struct hak_rt_metrics rtm_rmx;
};
struct hak_sockaddr_dl {
	uint8_t  sdl_len, sdl_family;
	uint16_t sdl_index;
	uint8_t  sdl_type, sdl_nlen, sdl_alen, sdl_slen;
	char     sdl_data[16];
};
static int
add_default_route(const char *ifname, int cmd)
{
	unsigned int idx = if_nametoindex(ifname);
	if (idx == 0) return -1;
	int rs = socket(PF_ROUTE, SOCK_RAW, AF_INET);
	if (rs < 0) return -1;
	struct {
		struct hak_rt_msghdr hdr;
		struct sockaddr_in dst;
		struct hak_sockaddr_dl gw;
		struct sockaddr_in mask;
	} msg;
	memset(&msg, 0, sizeof(msg));
	msg.hdr.rtm_msglen = sizeof(msg);
	msg.hdr.rtm_version = HAK_RTM_VERSION;
	msg.hdr.rtm_type = (uint8_t)cmd;
	msg.hdr.rtm_index = (uint16_t)idx;
	msg.hdr.rtm_flags = HAK_RTF_UP | HAK_RTF_STATIC;
	msg.hdr.rtm_addrs = HAK_RTA_DST | HAK_RTA_GATEWAY | HAK_RTA_NETMASK;
	msg.hdr.rtm_seq = 1;
	msg.dst.sin_len = sizeof(msg.dst);
	msg.dst.sin_family = AF_INET;
	msg.gw.sdl_len = sizeof(msg.gw);
	msg.gw.sdl_family = AF_LINK;
	msg.gw.sdl_index = (uint16_t)idx;
	msg.mask.sin_len = sizeof(msg.mask);
	msg.mask.sin_family = AF_INET;
	ssize_t wr = write(rs, &msg, sizeof(msg));
	int err = errno;
	close(rs);
	return (wr == (ssize_t)sizeof(msg) || err == EEXIST) ? 0 : -1;
}
static void on_sig(int __unused sig) { running = 0; }

static int
sysctl_int(const char *name, int fallback)
{
	int v = fallback;
	size_t n = sizeof(v);
	return sysctlbyname(name, &v, &n, NULL, 0) == 0 ? v : fallback;
}

static void
sysctl_str(const char *name, char *buf, size_t len)
{
	size_t n = len;
	buf[0] = 0;
	if (sysctlbyname(name, buf, &n, NULL, 0) != 0) {
		buf[0] = 0;
	} else if (len > 0) {
		buf[len - 1] = 0;
	}
}

static int
configure_if(const char *ifname, const char *ip_s, const char *gw_s, int mtu)
{
	struct ifreq ifr;
	struct sockaddr_in *sin;
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	int rc = 0;

	if (fd < 0) return -1;
	memset(&ifr, 0, sizeof(ifr));
	strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));
	sin = (struct sockaddr_in *)&ifr.ifr_addr;
	sin->sin_len = sizeof(*sin);
	sin->sin_family = AF_INET;
	if (inet_pton(AF_INET, ip_s, &sin->sin_addr) != 1 || ioctl(fd, SIOCSIFADDR, &ifr) != 0) {
		rc = -1;
		goto out;
	}
	if (gw_s[0] != 0) {
		memset(&ifr.ifr_dstaddr, 0, sizeof(ifr.ifr_dstaddr));
		sin = (struct sockaddr_in *)&ifr.ifr_dstaddr;
		sin->sin_len = sizeof(*sin);
		sin->sin_family = AF_INET;
		if (inet_pton(AF_INET, gw_s, &sin->sin_addr) == 1) {
			(void)ioctl(fd, SIOCSIFDSTADDR, &ifr);
		}
	}
	memset(&ifr.ifr_addr, 0, sizeof(ifr.ifr_addr));
	sin = (struct sockaddr_in *)&ifr.ifr_addr;
	sin->sin_len = sizeof(*sin);
	sin->sin_family = AF_INET;
	sin->sin_addr.s_addr = htonl(0xffffffffu);
	(void)ioctl(fd, SIOCSIFNETMASK, &ifr);

	if (mtu < 1280) mtu = 1280;
	if (mtu > 1492) mtu = 1492;
	ifr.ifr_mtu = mtu;
	(void)ioctl(fd, SIOCSIFMTU, &ifr);

	if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags |= IFF_UP;
		(void)ioctl(fd, SIOCSIFFLAGS, &ifr);
	}
out:
	close(fd);
	return rc;
}

static bool
publish_sc(const char *ip_s, const char *gw_s, const char *dns_s)
{
	SCDynamicStoreRef store = SCDynamicStoreCreate(NULL, CFSTR("hakios-pdp-netd"), NULL, NULL);
	if (store == NULL) return false;

	@autoreleasepool {
		NSString *ip = [NSString stringWithUTF8String:ip_s];
		NSString *gw = gw_s[0] ? [NSString stringWithUTF8String:gw_s] : ip;
		NSMutableDictionary *ipv4 = [@{
			@"Addresses": @[ip],
			@"SubnetMasks": @[@"255.255.255.255"],
			@"Router": gw,
			@"InterfaceName": @"pdp_ip0",
		} mutableCopy];
		Boolean ok = SCDynamicStoreSetValue(store, CFSTR("State:/Network/Service/hakios-pdp0/IPv4"), (__bridge CFDictionaryRef)ipv4);
		(void)SCDynamicStoreSetValue(store, CFSTR("State:/Network/Interface/pdp_ip0/Link"), (__bridge CFDictionaryRef)@{ @"Active": @YES });
		NSDictionary *cc = @{ @"Active": @YES, @"InterfaceName": @"pdp_ip0", @"PDP": @0 };
		(void)SCDynamicStoreSetValue(store, CFSTR("State:/Network/Service/hakios-pdp0/com.apple.CommCenter"), (__bridge CFDictionaryRef)cc);
		NSDictionary *iface = @{
			@"DeviceName": @"pdp_ip0",
			@"Hardware": @"com.apple.CommCenter",
			@"Type": @"com.apple.CommCenter",
			@"SubType": @"com.apple.CommCenter",
		};
		(void)SCDynamicStoreSetValue(store, CFSTR("Setup:/Network/Service/hakios-pdp0/Interface"), (__bridge CFDictionaryRef)iface);
		CFPropertyListRef scur = SCDynamicStoreCopyValue(store, CFSTR("Setup:/Network/Global/IPv4"));
		NSMutableDictionary *sg4 = [NSMutableDictionary dictionary];
		NSMutableArray *order = [NSMutableArray array];
		if (scur != NULL) {
			if (CFGetTypeID(scur) == CFDictionaryGetTypeID()) {
				NSDictionary *sd = (__bridge NSDictionary *)scur;
				[sg4 addEntriesFromDictionary:sd];
				if ([sd[@"ServiceOrder"] isKindOfClass:[NSArray class]]) {
					[order addObjectsFromArray:sd[@"ServiceOrder"]];
				}
			}
			CFRelease(scur);
		}
		if (![order containsObject:@"hakios-pdp0"]) {
			[order addObject:@"hakios-pdp0"];
			sg4[@"ServiceOrder"] = order;
			(void)SCDynamicStoreSetValue(store, CFSTR("Setup:/Network/Global/IPv4"), (__bridge CFDictionaryRef)sg4);
		}

		if (dns_s[0] != 0) {
			NSArray *parts = [[NSString stringWithUTF8String:dns_s] componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
			NSMutableArray *servers = [NSMutableArray array];
			for (NSString *tok in parts) {
				if (tok.length > 0) [servers addObject:tok];
			}
			if (servers.count > 0) {
				NSDictionary *dns = @{ @"ServerAddresses": servers };
				ok = SCDynamicStoreSetValue(store, CFSTR("State:/Network/Service/hakios-pdp0/DNS"), (__bridge CFDictionaryRef)dns) && ok;
			}
		}
		/* Do not clobber an active Wi-Fi primary interface. */
		CFPropertyListRef cur = SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv4"));
		bool has_en0 = false;
		if (cur != NULL) {
			if (CFGetTypeID(cur) == CFDictionaryGetTypeID()) {
				NSDictionary *cd = (__bridge NSDictionary *)cur;
				NSString *prim = cd[@"PrimaryInterface"];
				if ([prim isKindOfClass:[NSString class]] && [prim isEqualToString:@"en0"]) {
					has_en0 = true;
				}
			}
			CFRelease(cur);
		}
		if (!has_en0) {
			NSDictionary *g4 = @{
				@"PrimaryInterface": @"pdp_ip0",
				@"PrimaryService": @"hakios-pdp0",
				@"Router": gw,
			};
			(void)SCDynamicStoreSetValue(store, CFSTR("State:/Network/Global/IPv4"), (__bridge CFDictionaryRef)g4);
		}
		CFRelease(store);
		return ok != 0;
	}
}

static void
clear_sc(void)
{
	SCDynamicStoreRef store = SCDynamicStoreCreate(NULL, CFSTR("hakios-pdp-netd"), NULL, NULL);
	if (store == NULL) return;
	(void)SCDynamicStoreRemoveValue(store, CFSTR("State:/Network/Service/hakios-pdp0/IPv4"));
	(void)SCDynamicStoreRemoveValue(store, CFSTR("State:/Network/Service/hakios-pdp0/DNS"));
	(void)SCDynamicStoreRemoveValue(store, CFSTR("State:/Network/Service/hakios-pdp0/com.apple.CommCenter"));
	(void)SCDynamicStoreRemoveValue(store, CFSTR("State:/Network/Interface/pdp_ip0/Link"));
	(void)SCDynamicStoreRemoveValue(store, CFSTR("Setup:/Network/Service/hakios-pdp0/Interface"));
	@autoreleasepool {
		CFPropertyListRef scur = SCDynamicStoreCopyValue(store, CFSTR("Setup:/Network/Global/IPv4"));
		if (scur != NULL && CFGetTypeID(scur) == CFDictionaryGetTypeID()) {
			NSMutableDictionary *sg4 = [(__bridge NSDictionary *)scur mutableCopy];
			if ([sg4[@"ServiceOrder"] isKindOfClass:[NSArray class]]) {
				NSMutableArray *order = [sg4[@"ServiceOrder"] mutableCopy];
				[order removeObject:@"hakios-pdp0"];
				sg4[@"ServiceOrder"] = order;
				(void)SCDynamicStoreSetValue(store, CFSTR("Setup:/Network/Global/IPv4"), (__bridge CFDictionaryRef)sg4);
			}
		}
		if (scur != NULL) CFRelease(scur);
	}
	CFRelease(store);
}

int
main(void)
{
	char last_ip[64] = {0}, ip[64], gw[64], dns[128];
	bool applied = false;

	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);
	while (running) {
		int up = sysctl_int("kern.hakios.cellular_data", 0);
		sysctl_str("kern.hakios.cellular_ip", ip, sizeof(ip));
		if (up == 1 && ip[0] != 0) {
			if (!applied || strcmp(ip, last_ip) != 0) {
				int mtu = sysctl_int("kern.hakios.cellular_mtu", 1492);
				sysctl_str("kern.hakios.cellular_gateway", gw, sizeof(gw));
				sysctl_str("kern.hakios.cellular_dns", dns, sizeof(dns));
				if (configure_if("pdp_ip0", ip, gw, mtu) == 0 && publish_sc(ip, gw, dns)) {
					int rrc = add_default_route("pdp_ip0", HAK_RTM_ADD);
					printf("pdp_netd: default route rc=%d\n", rrc);
					strlcpy(last_ip, ip, sizeof(last_ip));
					applied = true;
					printf("pdp_netd: configured pdp_ip0 (mtu=%d, cc-state=1)\n", mtu);
					fflush(stdout);
				}
			}
		} else if (applied) {
			(void)add_default_route("pdp_ip0", HAK_RTM_DELETE);
			clear_sc();
			last_ip[0] = 0;
			applied = false;
			printf("pdp_netd: cleared pdp_ip0 dynamic store state\n");
			fflush(stdout);
		}
		sleep(1);
	}
	return 0;
}
