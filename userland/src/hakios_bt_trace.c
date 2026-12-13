#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/termios.h>
#include <unistd.h>

#define PF_SYSTEM_VALUE 32
#define SYSPROTO_CONTROL_VALUE 2
#define FD_LIMIT 4096
#define TRACE_LIMIT 3000u

extern void objc_exception_throw(id);

static int enabled;
static unsigned records;
static unsigned char tracked[FD_LIMIT];

static void
say(const char *format, ...)
{
	char line[512];
	va_list args;
	int saved = errno;

	if (!enabled || __atomic_fetch_add(&records, 1, __ATOMIC_RELAXED) >= TRACE_LIMIT) return;
	va_start(args, format);
	int count = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (count > 0) {
		if (count >= (int)sizeof(line)) count = (int)sizeof(line) - 1;
		(void)write(STDERR_FILENO, line, (size_t)count);
	}
	errno = saved;
}

static void
redact_addresses(char *text)
{
	for (size_t i = 0; i + 16 < strlen(text); i++) {
		bool address = true;
		for (size_t group = 0; group < 6; group++) {
			size_t offset = i + group * 3;
			if (!isxdigit((unsigned char)text[offset]) || !isxdigit((unsigned char)text[offset + 1]) ||
			    (group < 5 && text[offset + 2] != ':')) {
				address = false;
				break;
			}
		}
		if (address) {
			for (size_t group = 0; group < 6; group++) {
				text[i + group * 3] = '0';
				text[i + group * 3 + 1] = '0';
			}
		}
	}
}

static void
observed_exception_throw(id exception)
{
	static void (*original)(id);
	if (original == NULL) original = dlsym(RTLD_NEXT, "objc_exception_throw");
	static __thread int active;
	if (enabled && !active) {
		active = 1;
		Class class = object_getClass(exception);
		const char *name = class ? class_getName(class) : "unknown";
		SEL reason_selector = sel_registerName("reason");
		id reason = ((id (*)(id, SEL))objc_msgSend)(exception, reason_selector);
		SEL string_selector = sel_registerName("UTF8String");
		const char *text = reason ? ((const char *(*)(id, SEL))objc_msgSend)(reason, string_selector) : NULL;
		char redacted[256];
		if (text != NULL) {
			strncpy(redacted, text, sizeof(redacted) - 1);
			redacted[sizeof(redacted) - 1] = 0;
			redact_addresses(redacted);
			say("bt-exit-trace: exception class=%s reason=%s\n", name, redacted);
		} else {
			say("bt-exit-trace: exception class=%s reason=[non-string]\n", name);
		}
		active = 0;
	}
	original(exception);
}

static void
trace_exit(int status)
{
	void *frames[24];
	int count = backtrace(frames, 24);

	say("bt-exit-trace: status=%d frames=%d\n", status, count);
	for (int i = 0; i < count; i++) {
		Dl_info info = {0};
		if (!dladdr(frames[i], &info) || info.dli_fbase == NULL) continue;
		const char *name = info.dli_fname ? strrchr(info.dli_fname, '/') : NULL;
		name = name ? name + 1 : info.dli_fname;
		say("bt-exit-trace: frame=%d image=%s offset=%#lx\n", i,
		    name ? name : "unknown", (unsigned long)((uintptr_t)frames[i] - (uintptr_t)info.dli_fbase));
	}
}

static void
observed_exit(int status)
{
	trace_exit(status);
	exit(status);
}

static void
observed_immediate_exit(int status)
{
	trace_exit(status);
	_exit(status);
}

extern void __exit(int);
static void
observed_internal_exit(int status)
{
	trace_exit(status);
	__exit(status);
}

static int
observed_socket(int domain, int type, int protocol)
{
	static int (*original)(int, int, int);
	if (original == NULL) original = dlsym(RTLD_NEXT, "socket");
	int result = original(domain, type, protocol);
	int saved = errno;
	if (domain == PF_SYSTEM_VALUE && protocol == SYSPROTO_CONTROL_VALUE) {
		if (result >= 0 && result < FD_LIMIT) tracked[result] = 1;
		say("bt-exit-trace: socket domain=%d type=%d protocol=%d result=%d errno=%d\n",
		    domain, type, protocol, result, result < 0 ? saved : 0);
	}
	errno = saved;
	return result;
}

static int
observed_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	static int (*original)(int, const struct sockaddr *, socklen_t);
	if (original == NULL) original = dlsym(RTLD_NEXT, "connect");
	int result = original(fd, address, length);
	int saved = errno;
	if (fd >= 0 && fd < FD_LIMIT && tracked[fd])
		say("bt-exit-trace: connect fd=%d family=%d length=%u result=%d errno=%d\n",
		    fd, address && length >= 2 ? address->sa_family : -1, length,
		    result, result < 0 ? saved : 0);
	errno = saved;
	return result;
}

static int
observed_getsockopt(int fd, int level, int name, void *value, socklen_t *length)
{
	static int (*original)(int, int, int, void *, socklen_t *);
	if (original == NULL) original = dlsym(RTLD_NEXT, "getsockopt");
	int result = original(fd, level, name, value, length);
	int saved = errno;
	if (fd >= 0 && fd < FD_LIMIT && tracked[fd])
		say("bt-exit-trace: getsockopt fd=%d level=%d option=%#x length=%u result=%d errno=%d\n",
		    fd, level, name, length ? *length : 0, result, result < 0 ? saved : 0);
	errno = saved;
	return result;
}

static int
observed_setsockopt(int fd, int level, int name, const void *value, socklen_t length)
{
	static int (*original)(int, int, int, const void *, socklen_t);
	if (original == NULL) original = dlsym(RTLD_NEXT, "setsockopt");
	int result = original(fd, level, name, value, length);
	int saved = errno;
	if (fd >= 0 && fd < FD_LIMIT && tracked[fd]) {
		if (name == 0x80487414 && value != NULL && length == sizeof(struct termios)) {
			const struct termios *termios = value;
			say("bt-exit-trace: termios speed=%lu/%lu flags=%#lx\n",
			    (unsigned long)termios->c_ispeed, (unsigned long)termios->c_ospeed,
			    (unsigned long)termios->c_cflag);
		}
		say("bt-exit-trace: setsockopt fd=%d level=%d option=%#x length=%u result=%d errno=%d\n",
		    fd, level, name, length, result, result < 0 ? saved : 0);
	}
	errno = saved;
	return result;
}

__attribute__((used, section("__DATA,__interpose"))) static const struct {
	void (*replacement)(int);
	void (*original)(int);
} exit_interpose = {observed_exit, exit};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	void (*replacement)(int);
	void (*original)(int);
} immediate_exit_interpose = {observed_immediate_exit, _exit};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	void (*replacement)(int);
	void (*original)(int);
} internal_exit_interpose = {observed_internal_exit, __exit};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	void (*replacement)(id);
	void (*original)(id);
} exception_interpose = {observed_exception_throw, objc_exception_throw};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	int (*replacement)(int, int, int);
	int (*original)(int, int, int);
} socket_interpose = {observed_socket, socket};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	int (*replacement)(int, const struct sockaddr *, socklen_t);
	int (*original)(int, const struct sockaddr *, socklen_t);
} connect_interpose = {observed_connect, connect};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	int (*replacement)(int, int, int, void *, socklen_t *);
	int (*original)(int, int, int, void *, socklen_t *);
} getsockopt_interpose = {observed_getsockopt, getsockopt};
__attribute__((used, section("__DATA,__interpose"))) static const struct {
	int (*replacement)(int, int, int, const void *, socklen_t);
	int (*original)(int, int, int, const void *, socklen_t);
} setsockopt_interpose = {observed_setsockopt, setsockopt};

__attribute__((constructor)) static void
install(void)
{
	const char *program = getprogname();
	if (strcmp(program, "bluetoothd") != 0 && strcmp(program, "BlueTool") != 0) return;
	char args[2048] = {0};
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) return;
	const char *mode = strstr(args, "bt_native=1");
	if (mode == NULL || (mode != args && mode[-1] != ' ') || (mode[11] && mode[11] != ' ')) return;
	enabled = 1;
	say("bt-exit-trace: observation enabled\n");
}
