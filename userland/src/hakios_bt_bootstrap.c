#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct _xpc_object_s *xpc_object_t;
typedef struct _xpc_connection_s *xpc_connection_t;
struct _xpc_type_s;
extern const struct _xpc_type_s _xpc_type_dictionary, _xpc_type_connection;
extern const struct _xpc_type_s *xpc_get_type(xpc_object_t);
extern xpc_connection_t xpc_connection_create_mach_service(const char *, dispatch_queue_t, uint64_t);
extern void xpc_connection_set_event_handler(xpc_connection_t, void (^)(xpc_object_t));
extern void xpc_connection_resume(xpc_connection_t);
extern void xpc_connection_cancel(xpc_connection_t);
extern uid_t xpc_connection_get_euid(xpc_connection_t);
extern void xpc_connection_send_message(xpc_connection_t, xpc_object_t);
extern xpc_object_t xpc_dictionary_create_reply(xpc_object_t);
extern xpc_object_t xpc_dictionary_get_value(xpc_object_t, const char *);
extern const char *xpc_dictionary_get_string(xpc_object_t, const char *);
extern void xpc_dictionary_set_int64(xpc_object_t, const char *, int64_t);
extern void xpc_dictionary_set_string(xpc_object_t, const char *, const char *);
extern void xpc_release(xpc_object_t);

static bool
native_mode(void)
{
	char args[2048] = {0};
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0)) return false;
	const char *mode = strstr(args, "bt_native=1");
	if (mode && (mode == args || mode[-1] == ' ') && (!mode[11] || mode[11] == ' ')) return true;
	mode = strstr(args, "bt_h4bc=1");
	return mode && (mode == args || mode[-1] == ' ') && (!mode[9] || mode[9] == ' ');
}

static bool
ready(void)
{
	io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault,
	    IOServiceMatching("HakiosBluetooth"));
	if (!service) return false;
	CFTypeRef compatible = IORegistryEntryCreateCFProperty(service, CFSTR("compatible"),
	    kCFAllocatorDefault, 0);
	CFTypeRef state = IORegistryEntryCreateCFProperty(service, CFSTR("HakiosTransportReady"),
	    kCFAllocatorDefault, 0);
	const char expected[] = "qcom,wcn6855-bt";
	bool ok = compatible && CFGetTypeID(compatible) == CFDataGetTypeID() &&
	    CFDataGetLength(compatible) == sizeof(expected) &&
	    !memcmp(CFDataGetBytePtr(compatible), expected, sizeof(expected)) && state &&
	    CFGetTypeID(state) == CFBooleanGetTypeID() && CFBooleanGetValue(state);
	if (compatible) CFRelease(compatible);
	if (state) CFRelease(state);
	IOObjectRelease(service);
	return ok;
}

static void
request(xpc_connection_t peer, xpc_object_t event)
{
	if (xpc_get_type(event) != &_xpc_type_dictionary) return;
	const char *operation = xpc_dictionary_get_string(event, "kMsgId");
	xpc_object_t args = xpc_dictionary_get_value(event, "kMsgArgs");
	const char *script = args && xpc_get_type(args) == &_xpc_type_dictionary ?
	    xpc_dictionary_get_string(args, "script") : NULL;
	bool supported = operation && !strcmp(operation, "RunBuiltinScript") && script &&
	    (!strcmp(script, "boot") || !strcmp(script, "init"));
	bool verified = false;
	if (supported) {
		for (unsigned i = 0; i < 100 && !(verified = ready()); i++) usleep(250000);
	}
	xpc_object_t reply = xpc_dictionary_create_reply(event);
	if (!reply) return;
	xpc_dictionary_set_int64(reply, "result", verified ? 0 : 1);
	if (verified) {
		xpc_dictionary_set_int64(reply, "manufacturer", 0);
		xpc_dictionary_set_string(reply, "firmware", "Qualcomm WCN6855; kernel-verified RAM firmware");
	}
	xpc_connection_send_message(peer, reply);
	xpc_release(reply);
	printf("bt-bootstrap: request=%s kernel_firmware_ready=%u result=%u\n",
	    supported ? script : "unsupported", verified, verified ? 0 : 1);
}


static void
ensure_device_name(void)
{
	static const char host[] = "HakiOS-Mars";
	static const char plist[] =
	    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	    "<plist version=\"1.0\"><dict>\n"
	    "<key>System</key><dict>\n"
	    "<key>Network</key><dict><key>HostNames</key><dict>"
	    "<key>LocalHostName</key><string>HakiOS-Mars</string></dict></dict>\n"
	    "<key>System</key><dict>"
	    "<key>ComputerName</key><string>HakiOS Mars</string>"
	    "<key>ComputerNameEncoding</key><integer>134217984</integer></dict>\n"
	    "</dict></dict></plist>\n";
	const char *path = "/private/var/preferences/SystemConfiguration/preferences.plist";
	struct stat st;

	(void)sethostname(host, (int)(sizeof(host) - 1));
	if (stat(path, &st) != 0) {
		(void)mkdir("/private/var/preferences", 0755);
		(void)mkdir("/private/var/preferences/SystemConfiguration", 0755);
		int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd >= 0) {
			(void)write(fd, plist, sizeof(plist) - 1);
			close(fd);
			printf("bt-bootstrap: seeded default device name\n");
		}
	}
}

int
main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	printf("bt-bootstrap: process started\n");
	ensure_device_name();
	if (!native_mode()) {
		fprintf(stderr, "bt-bootstrap: native mode required\n");
		return 1;
	}
	xpc_connection_t listener = xpc_connection_create_mach_service("com.apple.BlueTool", NULL, 1);
	if (!listener) {
		fprintf(stderr, "bt-bootstrap: could not create BlueTool Mach service\n");
		return 1;
	}
	xpc_connection_set_event_handler(listener, ^(xpc_object_t object) {
		if (xpc_get_type(object) != &_xpc_type_connection) return;
		xpc_connection_t peer = (xpc_connection_t)object;
		uid_t uid = xpc_connection_get_euid(peer);
		if (uid != 0 && uid != 501) {
			xpc_connection_cancel(peer);
			return;
		}
		xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { request(peer, event); });
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);
	printf("bt-bootstrap: board service listening; real firmware readiness required\n");
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60LL * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
		printf("bt-bootstrap: service still listening; real firmware readiness required\n");
	});
	dispatch_main();
}
