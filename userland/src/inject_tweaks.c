/*
 * libhakios.tweaks.dylib: the tweak loader of this port.
 *
 * A tweak is a dylib that a package manager put in /var/jb/usr/lib/TweakInject, beside a property
 * list of the same name whose Filter says which programs it belongs in. Something has to be inside
 * every program to read that directory and open the tweaks that name it; on a jailbroken phone the
 * jailbreak's own hook does it, and ElleKit ships one (ellekit/libinjector.dylib). That one opens
 * here but loads nothing and says nothing about why, so this is ours, which says what it does.
 *
 * ElleKit is still what does the work a tweak asks for: the tweaks link against
 * /var/jb/usr/lib/libsubstrate.dylib (libhooker, CydiaSubstrate), which is ElleKit's libellekit,
 * and that is the engine that replaces functions and methods. Only the finding and opening is ours.
 *
 * It goes into a program either as the one library the kernel inserts (etc/inject.conf, see
 * src/init.c) or because a library of ours that is already there opens it (src/inject_sb.c does,
 * for SpringBoard). Loading it twice is harmless: the second time does nothing.
 *
 * A Filter says any of:
 *   Bundles       the identifier of the program's main bundle (com.apple.springboard)
 *   Executables   the file name of the program (SpringBoard)
 *   Classes       an Objective-C class the program has
 * and takes the tweak if any of them matches, unless Mode is "Any", where all must. A list with no
 * Filter at all belongs in every program, as it does on a phone.
 */
#include <CoreFoundation/CoreFoundation.h>
#include "hakios_cellular_icon.h"
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <notify.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

/*
 * Both places a package may put a tweak: the one ElleKit uses now, and the one Cydia Substrate used,
 * which is a symbolic link to it on a phone -- but a package unpacked on this machine can leave it a
 * real directory, and some packages still write there. Looking in both costs nothing.
 */
static const char *const tweak_dirs[] = {
	"/var/jb/usr/lib/TweakInject",
	"/var/jb/Library/MobileSubstrate/DynamicLibraries",
};

static void
say(const char *format, ...)
{
	char line[512];
	va_list args;
	int n, fd;

	va_start(args, format);
	n = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (n <= 0) {
		return;
	}
	fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		(void)write(fd, line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
		close(fd);
	}
}

/* The name this program was started as, and its bundle identifier when it has one yet. */
static const char *
executable_name(void)
{
	static char path[1024];
	uint32_t size = sizeof(path);
	char *slash;

	if (_NSGetExecutablePath(path, &size) != 0) {
		return NULL;
	}
	slash = strrchr(path, '/');
	return slash != NULL ? slash + 1 : path;
}

static bool
bundle_identifier(char *out, size_t size)
{
	CFBundleRef bundle = CFBundleGetMainBundle();
	CFStringRef identifier;

	if (bundle == NULL) {
		return false;
	}
	identifier = CFBundleGetIdentifier(bundle);
	return identifier != NULL && CFStringGetCString(identifier, out, (CFIndex)size, kCFStringEncodingUTF8);
}

/* Does this array of strings hold `want`? */
static bool
array_has(CFArrayRef array, const char *want)
{
	CFIndex count = array != NULL ? CFArrayGetCount(array) : 0;

	for (CFIndex i = 0; i < count; i++) {
		CFStringRef string = CFArrayGetValueAtIndex(array, i);
		char text[256];

		if (CFGetTypeID(string) == CFStringGetTypeID() &&
		    CFStringGetCString(string, text, sizeof(text), kCFStringEncodingUTF8) && strcmp(text, want) == 0) {
			return true;
		}
	}
	return false;
}

static bool
array_has_class(CFArrayRef array)
{
	CFIndex count = array != NULL ? CFArrayGetCount(array) : 0;

	for (CFIndex i = 0; i < count; i++) {
		CFStringRef string = CFArrayGetValueAtIndex(array, i);
		char text[256];

		if (CFGetTypeID(string) == CFStringGetTypeID() &&
		    CFStringGetCString(string, text, sizeof(text), kCFStringEncodingUTF8) && objc_getClass(text) != NULL) {
			return true;
		}
	}
	return false;
}

static CFArrayRef
filter_array(CFDictionaryRef filter, const char *key)
{
	CFStringRef name = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFArrayRef array = NULL;

	if (name != NULL) {
		CFTypeRef value = CFDictionaryGetValue(filter, name);

		if (value != NULL && CFGetTypeID(value) == CFArrayGetTypeID()) {
			array = value;
		}
		CFRelease(name);
	}
	return array;
}

/* Whether the list at `path` names this program. */
static bool
wanted_here(const char *path, const char *name, const char *identifier)
{
	CFDictionaryRef plist, filter;
	CFArrayRef bundles, executables, classes;
	CFStringRef mode_key, filter_key;
	CFDataRef data;
	CFTypeRef mode;
	bool all, hits[3], wanted;
	int fd, used = 0;
	uint8_t buffer[65536];
	ssize_t n;

	fd = open(path, O_RDONLY);
	n = fd >= 0 ? read(fd, buffer, sizeof(buffer)) : -1;
	if (fd >= 0) {
		close(fd);
	}
	if (n <= 0) {
		return false;
	}
	data = CFDataCreate(NULL, buffer, (CFIndex)n);
	if (data == NULL) {
		return false;
	}
	plist = (CFDictionaryRef)CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
	CFRelease(data);
	if (plist == NULL || CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
		if (plist != NULL) {
			CFRelease(plist);
		}
		say("hakios: tweaks: %s is not a property list\n", path);
		return false;
	}
	filter_key = CFSTR("Filter");
	filter = CFDictionaryGetValue(plist, filter_key);
	if (filter == NULL || CFGetTypeID(filter) != CFDictionaryGetTypeID()) {
		CFRelease(plist);                       /* no Filter: it belongs everywhere */
		return true;
	}
	bundles = filter_array(filter, "Bundles");
	executables = filter_array(filter, "Executables");
	classes = filter_array(filter, "Classes");
	hits[0] = bundles != NULL && identifier != NULL && array_has(bundles, identifier);
	hits[1] = executables != NULL && name != NULL && array_has(executables, name);
	hits[2] = classes != NULL && array_has_class(classes);
	/* Mode "Any" means every kind that is given has to match; by default one is enough. */
	mode_key = CFSTR("Mode");
	mode = CFDictionaryGetValue(filter, mode_key);
	all = mode != NULL && CFGetTypeID(mode) == CFStringGetTypeID() &&
	    CFStringCompare(mode, CFSTR("Any"), 0) == kCFCompareEqualTo;
	used = (bundles != NULL) + (executables != NULL) + (classes != NULL);
	if (used == 0) {
		wanted = true;
	} else if (all) {
		wanted = (bundles == NULL || hits[0]) && (executables == NULL || hits[1]) && (classes == NULL || hits[2]);
	} else {
		wanted = hits[0] || hits[1] || hits[2];
	}
	CFRelease(plist);
	return wanted;
}

static void
load_the_tweaks(void)
{
	char identifier[256];
	const char *name = executable_name();
	const char *who = bundle_identifier(identifier, sizeof(identifier)) ? identifier : NULL;
	int opened = 0, tried = 0;

	for (unsigned d = 0; d < sizeof(tweak_dirs) / sizeof(tweak_dirs[0]); d++) {
		const char *where = tweak_dirs[d];
		struct dirent *entry;
		struct stat st;
		DIR *dir;

		/* the second is usually a link to the first: then it is the same directory, done already */
		if (d > 0 && lstat(where, &st) == 0 && S_ISLNK(st.st_mode)) {
			continue;
		}
		dir = opendir(where);
		if (dir == NULL) {
			continue;                       /* no prefix, or no tweaks in it */
		}
		while ((entry = readdir(dir)) != NULL) {
			char plist[1024], dylib[1024];
			size_t length = strlen(entry->d_name);

			if (length < 7 || strcmp(entry->d_name + length - 6, ".plist") != 0) {
				continue;
			}
			snprintf(plist, sizeof(plist), "%s/%s", where, entry->d_name);
			snprintf(dylib, sizeof(dylib), "%s/%.*s.dylib", where, (int)(length - 6), entry->d_name);
			if (!wanted_here(plist, name, who)) {
				continue;
			}
			tried++;
			if (dlopen(dylib, RTLD_NOW | RTLD_GLOBAL) != NULL) {
				opened++;
				say("hakios: tweaks: %s\n", dylib);
			} else {
				say("hakios: tweaks: %s: %s\n", dylib, dlerror());
			}
		}
		closedir(dir);
	}
	if (tried > 0) {
		say("hakios: tweaks: %s (%s): %d of %d opened\n", name != NULL ? name : "?",
		    who != NULL ? who : "no bundle", opened, tried);
	}
}

static bool
modem_enabled(void)
{
	char args[2048] = {0};
	size_t size = sizeof(args) - 1;
	const char *mode;

	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) return false;
	mode = strstr(args, "modem=1");
	return mode && (mode == args || mode[-1] == ' ') && (!mode[7] || mode[7] == ' ');
}

static BOOL
cellular_supported(id self, SEL selector)
{
	(void)self;
	(void)selector;
	return modem_enabled();
}

/* hakios-cellentry: load the frameworks that could hold PSCellularDataSettingsDetail before the
 * Settings root list is built; a class in the dyld shared cache is only visible once its image is
 * loaded, and Preferences never loads this one on a phone without a modem. */


/* hakios-diagfile: the console of a program started after ~130 s never reaches the run log, so
 * leave progress in a file and let SpringBoard say it at the end of the run. */
static void
diag_file(const char *line)
{
	int fd = open("/private/var/tmp/hakios-diag", O_WRONLY | O_CREAT | O_APPEND, 0644);

	if (fd < 0) {
		fd = open("/tmp/hakios-diag", O_WRONLY | O_CREAT | O_APPEND, 0644);
	}
	if (fd >= 0) {
		(void)write(fd, line, strlen(line));
		close(fd);
	}
}

/* hakios-prefsdiag: the console of a sandboxed program is not in the run log, so report progress
 * by notify(3) instead; SpringBoard turns it into a console line (see inject_sb.c). */
static void
diag_step(unsigned step)
{
	int token;
	char line[64];

	snprintf(line, sizeof(line), "prefs: step %u\n", step);
	diag_file(line);
	if (notify_register_check("com.hakios.prefsdiag", &token) != NOTIFY_STATUS_OK) return;
	notify_set_state(token, step);
	notify_post("com.hakios.prefsdiag");
}


/* hakios-cellrow: the stock root list leaves the Cellular row out when the capability gate cannot
 * see a modem; put the row in ourselves so the entry is on screen.  Written in C with the runtime
 * calls, so this file does not need the Objective-C front end. */
#define CELLROW_TITLE "\xe8\x9c\x82\xe7\xaa\x9d\xe7\xbd\x91\xe7\xbb\x9c"   /* 蜂窝网络 */
#define CELLROW_TRUE "\xe9\xa3\x9e\xe8\xa1\x8c\xe6\xa8\xa1\xe5\xbc\x8f"    /* 飞行模式 */
#define CELLROW_GENERAL "\xe9\x80\x9a\xe7\x94\xa8"                          /* 通用 */
#define CELLROW_BLUETOOTH "\xe8\x93\x9d\xe7\x89\x99"                        /* 蓝牙 */

static IMP cellrow_original;
static id cellrow_specifiers(id self, SEL selector);

static void
cellrow_iconify(id row)
{
	Class image_class = objc_getClass("UIImage"), data_class = objc_getClass("NSData");
	id data, image;

	if (row == nil || image_class == NULL || data_class == NULL) return;
	data = ((id (*)(Class, SEL, const void *, unsigned long))objc_msgSend)(data_class,
	       sel_registerName("dataWithBytes:length:"), hakios_cellular_icon, sizeof(hakios_cellular_icon));
	/* The asset is 87x87 (@3x), so scale 3 makes it the same 29 pt as the rows around it. */
	image = data != nil ? ((id (*)(Class, SEL, id, double))objc_msgSend)(image_class,
	        sel_registerName("imageWithData:scale:"), data, 3.0) : nil;
	if (image != nil) {
		((void (*)(id, SEL, id, id))objc_msgSend)(row, sel_registerName("setProperty:forKey:"),
		    image, (id)CFSTR("iconImage"));
	}
}

static bool
cellrow_has(id list, const char *title)
{
	unsigned long count = ((unsigned long (*)(id, SEL))objc_msgSend)(list, sel_registerName("count"));

	for (unsigned long i = 0; i < count; i++) {
		id specifier = ((id (*)(id, SEL, unsigned long))objc_msgSend)(list,
		                sel_registerName("objectAtIndex:"), i);
		SEL name = sel_registerName("name");
		id string;

		if (specifier == nil) continue;
		string = ((id (*)(id, SEL))objc_msgSend)(specifier, name);
		if (string != nil && strcmp(((const char *(*)(id, SEL))objc_msgSend)(string,
		                sel_registerName("UTF8String")), title) == 0) {
			return true;
		}
	}
	return false;
}

/* hakios-cellpage: PSCellularDataSettingsDetail aborts without CommCenter, so the row opens a
 * read-only PSListController built at runtime.  Preferences owns the grouped table, its scrolling
 * and the safe area; this block only supplies specifiers.  Do not draw a table or set frames. */

#define CELLPAGE_UP       "\xe5\xb7\xb2\xe8\xbf\x9e\xe6\x8e\xa5"          /* 已连接 */
#define CELLPAGE_DOWN     "\xe6\x9c\xaa\xe8\xbf\x9e\xe6\x8e\xa5"          /* 未连接 */
#define CELLPAGE_READY    "\xe5\xb7\xb2\xe5\xb0\xb1\xe7\xbb\xaa"          /* 已就绪 */
#define CELLPAGE_NOTREADY "\xe6\x9c\xaa\xe5\xb0\xb1\xe7\xbb\xaa"          /* 未就绪 */

static Class cell_detail_class_cache;

static int
cellpage_int(const char *name)
{
	int value = 0;
	size_t size = sizeof(value);

	if (sysctlbyname(name, &value, &size, NULL, 0) != 0) return 0;
	return value;
}

static void
cellpage_string(const char *name, char *to, size_t size)
{
	size_t length = size;

	if (to == NULL || size == 0) return;
	to[0] = 0;
	if (sysctlbyname(name, to, &length, NULL, 0) != 0) to[0] = 0;
	to[size - 1] = 0;
}

static id
cellpage_string_value(const char *text)
{
	if (text == NULL) return nil;
	return ((id (*)(Class, SEL, const char *, unsigned long))objc_msgSend)(objc_getClass("NSString"),
	       sel_registerName("stringWithUTF8String:"), text, 0);
}

static const char *
cellpage_carrier(const char *operator_name)
{
	if (operator_name == NULL || operator_name[0] == 0) return "无服务";
	if (strcmp(operator_name, "CT") == 0) return "中国电信";
	if (strcmp(operator_name, "CU") == 0) return "中国联通";
	if (strcmp(operator_name, "CMCC") == 0 || strcmp(operator_name, "CM") == 0) return "中国移动";
	return operator_name;
}

static id
cellpage_title(id self, SEL selector)
{
	(void)self;
	(void)selector;
	return cellpage_string_value(CELLROW_TITLE);
}

/* PSCellType in Preferences/PSSpecifier.h: PSGroupCell is 0, PSTitleValueCell is 4. */
#define CELLPAGE_GROUP_CELL       0L
#define CELLPAGE_TITLE_VALUE_CELL 4L

static id
cellpage_make_specifier(Class specifier_class, id name, id target, SEL get, long cell)
{
	return ((id (*)(Class, SEL, id, id, SEL, SEL, id, long, id))objc_msgSend)(specifier_class,
	       sel_registerName("preferenceSpecifierNamed:target:set:get:detail:cell:edit:"),
	       name, target, (SEL)NULL, get, nil, cell, nil);
}

static id
cellpage_group(Class specifier_class, const char *title, const char *footer)
{
	id group = cellpage_make_specifier(specifier_class, cellpage_string_value(title),
	           nil, (SEL)NULL, CELLPAGE_GROUP_CELL);

	if (group != nil && footer != NULL && footer[0] != 0) {
		((void (*)(id, SEL, id, id))objc_msgSend)(group, sel_registerName("setProperty:forKey:"),
		    cellpage_string_value(footer), (id)CFSTR("footerText"));
	}
	return group;
}

static id
cellpage_value_get(id self, SEL selector, id specifier)
{
	(void)self;
	(void)selector;
	if (specifier == nil) return nil;
	return ((id (*)(id, SEL, id))objc_msgSend)(specifier, sel_registerName("propertyForKey:"),
	       (id)CFSTR("hakiosValue"));
}

static id
cellpage_value(Class specifier_class, id target, const char *label, const char *value)
{
	id spec = cellpage_make_specifier(specifier_class, cellpage_string_value(label), target,
	           sel_registerName("cellpage_value:"), CELLPAGE_TITLE_VALUE_CELL);

	if (spec != nil) {
		((void (*)(id, SEL, id, id))objc_msgSend)(spec, sel_registerName("setProperty:forKey:"),
		    cellpage_string_value(value), (id)CFSTR("hakiosValue"));
	}
	return spec;
}

static void
cellpage_add(id list, id specifier)
{
	if (list != nil && specifier != nil) {
		((void (*)(id, SEL, id))objc_msgSend)(list, sel_registerName("addObject:"), specifier);
	}
}

/* PSListController keeps its rows in the _specifiers ivar; a specifiers method that only returns
 * an array leaves the table with none.  Find the ivar so the list can be stored there too. */
static Ivar
cellpage_specifiers_ivar(void)
{
	Class cls;

	for (cls = objc_getClass("PSListController"); cls != Nil; cls = class_getSuperclass(cls)) {
		Ivar ivar = class_getInstanceVariable(cls, "_specifiers");

		if (ivar != NULL) return ivar;
	}
	return NULL;
}

static id
cellpage_specifiers(id self, SEL selector)
{
	Class specifier_class = objc_getClass("PSSpecifier");
	Class array_class = objc_getClass("NSMutableArray");
	Ivar ivar = cellpage_specifiers_ivar();
	id list;
	unsigned long count;
	char operator_name[40], ims_ip[64], pcscf[256];
	const char *data, *ims_state;

	(void)selector;
	if (ivar != NULL) {
		id existing = object_getIvar(self, ivar);

		if (existing != nil) return existing;
	}
	if (specifier_class == NULL || array_class == NULL) return nil;
	list = ((id (*)(Class, SEL))objc_msgSend)(array_class, sel_registerName("alloc"));
	if (list == nil) return nil;
	list = ((id (*)(id, SEL))objc_msgSend)(list, sel_registerName("init"));
	if (list == nil) return nil;
	cellpage_string("kern.hakios.cellular_operator", operator_name, sizeof(operator_name));
	cellpage_string("kern.hakios.cellular_ims_ip", ims_ip, sizeof(ims_ip));
	cellpage_string("kern.hakios.cellular_ims_pcscf", pcscf, sizeof(pcscf));
	data = cellpage_int("kern.hakios.cellular_data") != 0 ? CELLPAGE_UP : CELLPAGE_DOWN;
	ims_state = cellpage_int("kern.hakios.cellular_ims_ready") != 0 ?
	    CELLPAGE_READY : CELLPAGE_NOTREADY;

	cellpage_add(list, cellpage_group(specifier_class, "",
	    "关闭蜂窝数据，通过无线局域网使用电子邮件、网页浏览和推送通知等所有数据。"));
	cellpage_add(list, cellpage_value(specifier_class, self, "蜂窝数据", data));
	cellpage_add(list, cellpage_value(specifier_class, self, "蜂窝数据选项", "—"));
	cellpage_add(list, cellpage_value(specifier_class, self, "个人热点", "关闭"));

	cellpage_add(list, cellpage_group(specifier_class, "运营商", NULL));
	cellpage_add(list, cellpage_value(specifier_class, self, "网络选择",
	    cellpage_carrier(operator_name)));
	cellpage_add(list, cellpage_value(specifier_class, self, "在其他设备上通话", "关闭"));
	cellpage_add(list, cellpage_value(specifier_class, self, "SIM 卡 PIN 码", "—"));
	cellpage_add(list, cellpage_value(specifier_class, self, "SIM 卡应用程序", "—"));

	cellpage_add(list, cellpage_group(specifier_class, "使用蜂窝数据的App", NULL));
	cellpage_add(list, cellpage_value(specifier_class, self, "已用蜂窝数据", "不可用"));

	cellpage_add(list, cellpage_group(specifier_class, "IMS", NULL));
	cellpage_add(list, cellpage_value(specifier_class, self, "状态", ims_state));
	cellpage_add(list, cellpage_value(specifier_class, self, "IP 地址",
	    ims_ip[0] != 0 ? ims_ip : "-"));
	cellpage_add(list, cellpage_value(specifier_class, self, "P-CSCF",
	    pcscf[0] != 0 ? pcscf : "-"));

	count = ((unsigned long (*)(id, SEL))objc_msgSend)(list, sel_registerName("count"));
	diag_step(500 + (unsigned)count);   /* how many specifiers were built */
	if (ivar != NULL) {
		object_setIvar(self, ivar, list);
		diag_step(56);                  /* the list is in PSListController._specifiers */
	} else {
		diag_step(67);                  /* no _specifiers ivar to store it in */
	}
	diag_step(55);                  /* the specifier list was built */
	return list;
}

static Class
cellpage_class(void)
{
	Class base, cls = cell_detail_class_cache;

	if (cls != NULL) return cls;
	cls = objc_getClass("HakiosCellularDetailController");
	if (cls != NULL) {
		cell_detail_class_cache = cls;
		return cls;
	}
	base = objc_getClass("PSListController");
	if (base == NULL) {
		diag_step(66);          /* Preferences without PSListController */
		return Nil;
	}
	cls = objc_allocateClassPair(base, "HakiosCellularDetailController", 0);
	if (cls == Nil) return Nil;
	class_addMethod(cls, sel_registerName("specifiers"), (IMP)cellpage_specifiers, "@@:");
	class_addMethod(cls, sel_registerName("title"), (IMP)cellpage_title, "@@:");
	class_addMethod(cls, sel_registerName("cellpage_value:"), (IMP)cellpage_value_get, "@@:@");
	objc_registerClassPair(cls);
	cell_detail_class_cache = cls;
	diag_step(54);
	return cls;
}

static id
cellrow_specifiers(id self, SEL selector)
{
	id list = ((id (*)(id, SEL))cellrow_original)(self, selector);
	Class specifier_class;
	id row;

	if (list == nil) return list;
	if (!cellrow_has(list, CELLROW_TRUE) || !cellrow_has(list, CELLROW_GENERAL)) return list;  /* not the root */
	if (cellrow_has(list, CELLROW_TITLE)) return list;                                         /* already there */
	/* hakios-cellrow9: a normal link row, not a group header. */
	specifier_class = objc_getClass("PSSpecifier");
	if (specifier_class == nil) return list;
	row = ((id (*)(Class, SEL, id, id, void *, void *, id, long, id))objc_msgSend)(specifier_class,
	       sel_registerName("preferenceSpecifierNamed:target:set:get:detail:cell:edit:"),
	       (id)CFStringCreateWithCString(NULL, CELLROW_TITLE, kCFStringEncodingUTF8),
	       nil, NULL, NULL, (id)cellpage_class(), 1L /* PSLinkCell */, nil);
	if (row == nil) return list;
	cellrow_iconify(row);
	((void (*)(id, SEL, id))objc_msgSend)(list, sel_registerName("addObject:"), row);
	diag_step(50);                    /* the row was added */
	return list;
}


/* hakios-cellrow2: insert the Cellular row into whatever list controller is on screen, instead of
 * guessing the class of Settings' root list.  Steps reported: 61 no top view controller, 62 it has
 * no -specifiers, 63 not the root list, 64 the specifier class is missing, 50 the row went in. */
static id
cellrow2_send(id object, const char *selector)
{
	return ((id (*)(id, SEL))objc_msgSend)(object, sel_registerName(selector));
}

static id
cellrow2_top_controller(void)
{
	Class app_class = objc_getClass("UIApplication");
	id app, window, vc;

	if (app_class == NULL) return nil;
	app = ((id (*)(Class, SEL))objc_msgSend)(app_class, sel_registerName("sharedApplication"));
	if (app == nil) return nil;
	window = cellrow2_send(app, "keyWindow");
	if (window == nil) {
		id windows = cellrow2_send(app, "windows");
		unsigned long count = windows ? ((unsigned long (*)(id, SEL))objc_msgSend)(windows,
		                      sel_registerName("count")) : 0;

		if (count > 0) {
			window = ((id (*)(id, SEL, unsigned long))objc_msgSend)(windows,
			         sel_registerName("objectAtIndex:"), 0);
		}
	}
	if (window == nil) return nil;
	vc = cellrow2_send(window, "rootViewController");
	while (vc != nil) {
		id presented = cellrow2_send(vc, "presentedViewController");
		id children;
		unsigned long count;

		if (presented != nil) {
			vc = presented;
			continue;
		}
		children = cellrow2_send(vc, "childViewControllers");
		count = children ? ((unsigned long (*)(id, SEL))objc_msgSend)(children,
		                 sel_registerName("count")) : 0;
		if (count == 0) break;
		vc = ((id (*)(id, SEL, unsigned long))objc_msgSend)(children,
		     sel_registerName("objectAtIndex:"), count - 1);
	}
	return vc;
}


/* hakios-cellrow4: install -specifiers on the class of the controller on screen. */
static Class cellrow4_class;
static IMP cellrow4_original;
static id cellrow4_specifiers(id self, SEL selector);

static id
cellrow4_specifiers(id self, SEL selector)
{
	id list = ((id (*)(id, SEL))cellrow4_original)(self, selector);
	Class specifier_class;
	id row;

	if (list == nil) return nil;
	if (cellrow_has(list, CELLROW_TITLE)) return list;
	if (!cellrow_has(list, CELLROW_TRUE) || !cellrow_has(list, CELLROW_GENERAL)) return list;
	/* hakios-cellrow9: a normal link row inside the top group, after Bluetooth as iOS has it. */
	specifier_class = objc_getClass("PSSpecifier");
	if (specifier_class == nil) return list;
	row = ((id (*)(Class, SEL, id, id, void *, void *, id, long, id))objc_msgSend)(specifier_class,
	       sel_registerName("preferenceSpecifierNamed:target:set:get:detail:cell:edit:"),
	       (id)CFStringCreateWithCString(NULL, CELLROW_TITLE, kCFStringEncodingUTF8),
	       nil, NULL, NULL, (id)cellpage_class(), 1L /* PSLinkCell */, nil);
	if (row == nil) return list;
	cellrow_iconify(row);
	{
		/* hakios-cellrow9: inside the Airplane/Wi-Fi/Bluetooth group, right after Bluetooth. */
		unsigned long count = ((unsigned long (*)(id, SEL))objc_msgSend)(list,
		                     sel_registerName("count"));
		unsigned long at = count, bluetooth = count;

		for (unsigned long i = 0; i < count; i++) {
			id specifier = ((id (*)(id, SEL, unsigned long))objc_msgSend)(list,
			                sel_registerName("objectAtIndex:"), i);
			id name;
			const char *text;

			if (specifier == nil) continue;
			name = ((id (*)(id, SEL))objc_msgSend)(specifier, sel_registerName("name"));
			if (name == nil) continue;
			text = ((const char *(*)(id, SEL))objc_msgSend)(name, sel_registerName("UTF8String"));
			if (text != NULL && strcmp(text, CELLROW_BLUETOOTH) == 0) { bluetooth = i; break; }
		}
		if (bluetooth < count) at = bluetooth + 1;
		else {
			for (unsigned long i = 0; i < count; i++) {
				id specifier = ((id (*)(id, SEL, unsigned long))objc_msgSend)(list,
				                sel_registerName("objectAtIndex:"), i);
				id name;
				const char *text;

				if (specifier == nil) continue;
				name = ((id (*)(id, SEL))objc_msgSend)(specifier, sel_registerName("name"));
				if (name == nil) continue;
				text = ((const char *(*)(id, SEL))objc_msgSend)(name, sel_registerName("UTF8String"));
				if (text != NULL && strcmp(text, CELLROW_TRUE) == 0) { at = i + 1; break; }
			}
		}
		((void (*)(id, SEL, id, unsigned long))objc_msgSend)(list,
		    sel_registerName("insertObject:atIndex:"), row, at);
		diag_step(at == count ? 53 : 51);
	}
	return list;
}

static void
cellrow4_install(id vc)
{
	Class cls;
	Method method;

	if (cellrow4_original != NULL) return;
	cls = object_getClass(vc);
	if (cls == Nil) return;
	method = class_getInstanceMethod(cls, sel_registerName("specifiers"));
	if (method == NULL) { diag_step(62); return; }
	if (method_getImplementation(method) == (IMP)cellrow4_specifiers) return;
	cellrow4_original = method_setImplementation(method, (IMP)cellrow4_specifiers);
	cellrow4_class = cls;
	diag_step(50);
}

static void
cellrow2_try(void)
{
	static bool inserted;
	id vc, list;
	Class specifier_class;
	bool responds;
	SEL specifier_selector = sel_registerName("specifiers");
	unsigned long count;

	if (inserted) return;
	if (cellrow_original == NULL) return;   /* the class-name path found no list controller */
	vc = cellrow2_top_controller();
	if (vc == nil) { diag_step(61); return; }
	responds = ((bool (*)(id, SEL, SEL))objc_msgSend)(vc, sel_registerName("respondsToSelector:"),
	           specifier_selector);
	if (!responds) { diag_step(62); return; }
	list = ((id (*)(id, SEL))objc_msgSend)(vc, specifier_selector);
	if (list == nil) { diag_step(62); return; }
	if (cellrow_has(list, CELLROW_TITLE)) { inserted = true; return; }
	if (!cellrow_has(list, CELLROW_TRUE) || !cellrow_has(list, CELLROW_GENERAL)) { diag_step(63); return; }
	/* hakios-cellrow9: a normal link row inside the top group, not its own group header. */
	specifier_class = objc_getClass("PSSpecifier");
	if (specifier_class == nil) { diag_step(64); return; }
	{
		id row = ((id (*)(Class, SEL, id, id, void *, void *, id, long, id))objc_msgSend)(specifier_class,
		          sel_registerName("preferenceSpecifierNamed:target:set:get:detail:cell:edit:"),
		          (id)CFStringCreateWithCString(NULL, CELLROW_TITLE, kCFStringEncodingUTF8),
		          nil, NULL, NULL, objc_getClass("PSCellularDataSettingsDetail"), 1L /* PSLinkCell */, nil);

		if (row == nil) { diag_step(64); return; }
		cellrow_iconify(row);
		/* hakios-cellrow4: hook the class that is really on screen, then reload so it asks us */
		{
			/* hakios-cellrow5: only touch the list once its view is in a window */
			id view = cellrow2_send(vc, "view");
			id window = view != nil ? cellrow2_send(view, "window") : nil;

			if (window == nil) { diag_step(65); return; }
		}
		cellrow4_install(vc);
		if (cellrow4_original != NULL) {
			((void (*)(id, SEL))objc_msgSend)(vc, sel_registerName("reloadSpecifiers"));
			list = ((id (*)(id, SEL))objc_msgSend)(vc, specifier_selector);
			if (list != nil && cellrow_has(list, CELLROW_TITLE)) {
				inserted = true;
			} else {
				diag_step(52);
			}
		}
		(void)row;
	}
}

static void
cellrow2_schedule(void)
{
	static const int delays[] = {3, 6, 10, 15, 22};

	for (unsigned i = 0; i < sizeof(delays) / sizeof(delays[0]); i++) {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)delays[i] * NSEC_PER_SEC),
		    dispatch_get_main_queue(), ^{
			cellrow2_try();
		});
	}
}

static void
install_cellrow_hook(void)
{
	static const char *const classes[] = {
		"PSRootSettingsListController", "PSRootController", "PSListController",
	};

	if (cellrow_original != NULL) return;
	for (unsigned i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
		Class cls = objc_getClass(classes[i]);
		Method method;

		if (cls == NULL) continue;
		method = class_getInstanceMethod(cls, sel_registerName("specifiers"));
		if (method == NULL) continue;
		cellrow_original = method_setImplementation(method, (IMP)cellrow_specifiers);
		diag_step(41 + i);
		return;
	}
	diag_step(49);                    /* no list controller class found */
}

static void
load_cellular_frameworks(void)
{
	static const char *const frameworks[] = {
		"/System/Library/PrivateFrameworks/SettingsCellularUI.framework/SettingsCellularUI",
		"/System/Library/PrivateFrameworks/SettingsCellular.framework/SettingsCellular",
		"/System/Library/PrivateFrameworks/TelephonyPreferences.framework/TelephonyPreferences",
		"/System/Library/PrivateFrameworks/PreferencesUI.framework/PreferencesUI",
		"/System/Library/PrivateFrameworks/CellularPlanManager.framework/CellularPlanManager",
		"/System/Library/PreferenceBundles/SettingsCellular.bundle/SettingsCellular",
	};

	unsigned opened = 0;

	for (unsigned i = 0; i < sizeof(frameworks) / sizeof(frameworks[0]); i++) {
		void *handle = dlopen(frameworks[i], RTLD_NOW | RTLD_GLOBAL);

		if (handle != NULL) opened++;
		say("hakios: cellular: load %s: %s\n", frameworks[i], handle != NULL ? "ok" : dlerror());
	}
	diag_step(10 + opened);
}

static void
install_cellular_settings(void)
{
	static unsigned attempts;
	static bool installed;
	static bool loaded;
	Class cls;
	Method method;
	SEL selector = sel_registerName("deviceSupportsCellularData");

	if (installed) return;
	if (!loaded) {
		loaded = true;
		load_cellular_frameworks();
	}
	cls = objc_getClass("PSCellularDataSettingsDetail");
	method = cls ? class_getClassMethod(cls, selector) : NULL;
	if (!method) {
		if (attempts < 60) {
			if (attempts % 15 == 0) {
				say("hakios: cellular: the capability class is %s after %u tries\n",
				    cls != NULL ? "there but the method is not" : "not there", attempts);
				diag_step(20 + attempts / 15);
			}
			attempts++;
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
				install_cellular_settings();
			});
		} else {
			say("hakios: cellular: gave up on the Settings capability class after %u tries\n", attempts);
			diag_step(60);
		}
		return;
	}
	method_setImplementation(method, (IMP)cellular_supported);
	installed = true;
	diag_step(30);
	say("hakios: cellular: Settings capability bound to real modem state\n");
}

__attribute__((constructor))
static void
hakios_tweaks_init(void)
{
	static bool done;

	if (done) {
		return;
	}
	done = true;
	char line[64];

	diag_file("prefs: the tweak library is in this program\n");
	snprintf(line, sizeof(line), "prefs: pid %d, name %s\n", (int)getpid(),
	    executable_name() != NULL ? executable_name() : "?");
	diag_file(line);
	diag_step(1);
	load_the_tweaks();
	install_cellrow_hook();
	cellrow2_schedule();
	const char *name = executable_name();
	if (name && strcmp(name, "Preferences") == 0) install_cellular_settings();
}

/* ---- Settings -> Display & Brightness slider -> hw.backlight.level ---- */
#include <sys/sysctl.h>
extern Boolean BKSDisplayBrightnessIsBrightnessLevelControlAvailable(void);
extern float BKSDisplayBrightnessGetCurrent(void);
extern void BKSDisplayBrightnessSet(float level, int commit);
extern void BKSDisplayBrightnessSetWithImplicitTransaction(float level, int commit);

static int
hakios_tw_bl_get_int(const char *name)
{
	int v = -1;
	size_t sz = sizeof(v);
	return sysctlbyname(name, &v, &sz, NULL, 0) == 0 ? v : -1;
}

static Boolean
hakios_tw_bks_avail(void)
{
	return hakios_tw_bl_get_int("hw.backlight.power") >= 0 ? 1 : BKSDisplayBrightnessIsBrightnessLevelControlAvailable();
}

static float
hakios_tw_bks_get(void)
{
	int level = hakios_tw_bl_get_int("hw.backlight.level");
	return level >= 0 ? (float)level / 1000.0f : BKSDisplayBrightnessGetCurrent();
}

static void
hakios_tw_bks_set_impl(float f, int commit, void (*orig)(float, int))
{
	if (hakios_tw_bl_get_int("hw.backlight.power") >= 0 && f == f) {
		int level;
		if (f < 0.0f) f = 0.0f;
		if (f > 1.0f) f = 1.0f;
		level = (int)(f * 1000.0f + 0.5f);
		(void)sysctlbyname("hw.backlight.level", NULL, NULL, &level, sizeof(level));
	}
	if (orig != NULL) orig(f, commit);
}

static void
hakios_tw_bks_set(float f, int commit)
{
	hakios_tw_bks_set_impl(f, commit, BKSDisplayBrightnessSet);
}

static void
hakios_tw_bks_set_imp(float f, int commit)
{
	hakios_tw_bks_set_impl(f, commit, BKSDisplayBrightnessSetWithImplicitTransaction);
}

__attribute__((used, section("__DATA,__interpose"))) static const struct {
	const void *replacement;
	const void *replacee;
} hakios_tw_bks_interpose[] = {
	{ (const void *)hakios_tw_bks_avail, (const void *)BKSDisplayBrightnessIsBrightnessLevelControlAvailable },
	{ (const void *)hakios_tw_bks_get, (const void *)BKSDisplayBrightnessGetCurrent },
	{ (const void *)hakios_tw_bks_set, (const void *)BKSDisplayBrightnessSet },
	{ (const void *)hakios_tw_bks_set_imp, (const void *)BKSDisplayBrightnessSetWithImplicitTransaction },
};
