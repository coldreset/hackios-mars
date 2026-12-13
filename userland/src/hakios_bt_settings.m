#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <grp.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern void xpc_transaction_begin(void);
extern void xpc_transaction_end(void);

static NSInvocation *
invocation(id target, NSString *name, NSUInteger arguments)
{
	SEL selector = NSSelectorFromString(name);
	NSMethodSignature *signature = [target methodSignatureForSelector:selector];
	if (!signature || signature.numberOfArguments != arguments + 2) return nil;
	NSInvocation *call = [NSInvocation invocationWithMethodSignature:signature];
	call.target = target;
	call.selector = selector;
	return call;
}

static void
open_bluetooth_settings(void)
{
	dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
	dlopen("/System/Library/Frameworks/MobileCoreServices.framework/MobileCoreServices", RTLD_NOW);
	Class cls = NSClassFromString(@"LSApplicationWorkspace");
	if (!cls) {
		puts("bt-settings: Settings launcher class unavailable");
		return;
	}
	NSInvocation *shared = invocation(cls, @"defaultWorkspace", 0);
	if (!shared || strcmp(shared.methodSignature.methodReturnType, @encode(id))) {
		puts("bt-settings: Settings workspace signature unavailable");
		return;
	}
	[shared invoke];
	__unsafe_unretained id workspace = nil;
	[shared getReturnValue:&workspace];
	NSInvocation *open = invocation(workspace, @"openSensitiveURL:withOptions:", 2);
	if (!open || strcmp([open.methodSignature getArgumentTypeAtIndex:2], @encode(id)) ||
	    strcmp([open.methodSignature getArgumentTypeAtIndex:3], @encode(id))) {
		puts("bt-settings: Settings URL signature unavailable");
		return;
	}
	NSURL *url = [NSURL URLWithString:@"prefs:root=Bluetooth"];
	NSDictionary *options = @{};
	[open setArgument:&url atIndex:2];
	[open setArgument:&options atIndex:3];
	[open invoke];
	BOOL result = NO;
	[open getReturnValue:&result];
	printf("bt-settings: native Bluetooth Settings launch requested result=%u\n", result);
}

int
main(void)
{
	char args[2048] = {0};
	size_t length = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &length, NULL, 0)) return 1;
	const char *mode = strstr(args, "bt_native=1");
	if (!mode || (mode != args && mode[-1] != ' ') || (mode[11] && mode[11] != ' ')) return 1;
	if (geteuid() == 0 && (setgid(501) != 0 || setuid(501) != 0)) {
		perror("bt-settings: drop to mobile");
		return 1;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	xpc_transaction_begin();
	alarm(160);
	puts("bt-settings: waiting for native UI");
	sleep(90);
	@autoreleasepool {
		open_bluetooth_settings();
	}
	xpc_transaction_end();
	puts("bt-settings: one-shot launcher ended; no BluetoothManager requests sent");
	return 0;
}
