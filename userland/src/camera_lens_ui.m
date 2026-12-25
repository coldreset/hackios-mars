/*
 * camera_lens_ui.m: lightweight floating lens selector pill (0.5x / 1x / 2x)
 * injected into stock Camera.app (libhakios.camera-ui.dylib).
 *
 * iOS 16.5 D22 (iPhone X) has no Ultra Wide device entry in AVCaptureSession.plist
 * and its dual-camera synchronized stream group stalls on our single-sensor kernel
 * driver. Tapping a lens button here posts a Darwin notification handled by
 * camera_device.c inside mediaserverd, which switches the physical rear sensor
 * (OV13B10 / S5KGN2 / OV08A10) cleanly on the active Back Camera stream.
 */
#import <UIKit/UIKit.h>
#include <dispatch/dispatch.h>
#include <notify.h>
#include <unistd.h>

@interface HakiosLensPill : UIView
@property (nonatomic, strong) NSArray<UIButton *> *buttons;
@property (nonatomic, assign) NSInteger selectedSensor;
- (void)selectSensor:(NSInteger)sensor notify:(BOOL)send;
@end

@implementation HakiosLensPill

- (instancetype)initWithFrame:(CGRect)frame {
	self = [super initWithFrame:frame];
	if (self) {
		self.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.65];
		self.layer.cornerRadius = frame.size.height * 0.5;
		self.layer.borderWidth = 0.75;
		self.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.25].CGColor;
		self.clipsToBounds = YES;
		self.userInteractionEnabled = YES;

		NSArray<NSString *> *titles = @[ @"0.5×", @"1×", @"2×" ];
		NSArray<NSNumber *> *sensors = @[ @2, @0, @3 ];
		NSMutableArray<UIButton *> *btns = [NSMutableArray array];
		CGFloat w = frame.size.width / 3.0;
		for (NSUInteger i = 0; i < 3; i++) {
			UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
			b.frame = CGRectMake(w * i, 0, w, frame.size.height);
			b.tag = sensors[i].integerValue;
			[b setTitle:titles[i] forState:UIControlStateNormal];
			b.titleLabel.font = [UIFont systemFontOfSize:13.0 weight:UIFontWeightSemibold];
			[b addTarget:self action:@selector(lensTapped:) forControlEvents:UIControlEventTouchUpInside];
			[self addSubview:b];
			[btns addObject:b];
		}
		self.buttons = btns;
		[self selectSensor:0 notify:NO];
	}
	return self;
}

- (void)lensTapped:(UIButton *)sender {
	[self selectSensor:sender.tag notify:YES];
}

- (void)selectSensor:(NSInteger)sensor notify:(BOOL)send {
	self.selectedSensor = sensor;
	for (UIButton *b in self.buttons) {
		BOOL active = (b.tag == sensor);
		if (active) {
			b.backgroundColor = [UIColor colorWithWhite:0.25 alpha:0.85];
			b.layer.cornerRadius = self.frame.size.height * 0.42;
			[b setTitleColor:[UIColor colorWithRed:1.0 green:0.84 blue:0.04 alpha:1.0] forState:UIControlStateNormal];
		} else {
			b.backgroundColor = [UIColor clearColor];
			[b setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
		}
	}
	if (send) {
		char name[64];
		snprintf(name, sizeof(name), "com.hakios.camera.lens.%ld", (long)sensor);
		notify_post(name);
	}
}

@end

static HakiosLensPill *gPill = nil;

static UIWindow *
hakios_find_key_window(void)
{
	UIApplication *app = [UIApplication sharedApplication];
	if (app == nil) return nil;
	for (UIScene *scene in app.connectedScenes) {
		if (![scene isKindOfClass:[UIWindowScene class]]) continue;
		UIWindowScene *ws = (UIWindowScene *)scene;
		for (UIWindow *w in ws.windows) {
			if (w.isKeyWindow && !w.hidden) return w;
		}
		if (ws.windows.count > 0) return ws.windows.firstObject;
	}
	return nil;
}

static void
hakios_install_pill(int tries)
{
	UIWindow *win = hakios_find_key_window();
	if (win == nil || win.bounds.size.width < 100 || win.bounds.size.height < 200) {
		if (tries < 40) {
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(500 * NSEC_PER_MSEC)),
			    dispatch_get_main_queue(), ^{ hakios_install_pill(tries + 1); });
		}
		return;
	}
	if (gPill != nil) return;
	CGFloat pillW = win.bounds.size.width * 0.44;
	CGFloat pillH = 38.0;
	/* Align over the single 1x circle (centered, ~66.3% down the screen in Camera.app). */
	CGFloat cx = win.bounds.size.width * 0.5;
	CGFloat cy = win.bounds.size.height * 0.663;
	gPill = [[HakiosLensPill alloc] initWithFrame:CGRectMake(cx - pillW * 0.5, cy - pillH * 0.5, pillW, pillH)];
	gPill.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
	    UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
	[win addSubview:gPill];
	[win bringSubviewToFront:gPill];

	/* Also allow external tools/tests (rwtouch notify) to keep pill state in sync. */
	int tok = 0;
	const int sensors[3] = { 0, 2, 3 };
	for (int i = 0; i < 3; i++) {
		char name[64];
		int s = sensors[i];
		snprintf(name, sizeof(name), "com.hakios.camera.lens.%d", s);
		notify_register_dispatch(name, &tok, dispatch_get_main_queue(), ^(int t) {
			(void)t;
			if (gPill != nil && gPill.selectedSensor != s) {
				[gPill selectSensor:s notify:NO];
			}
		});
	}
}

__attribute__((constructor))
static void
hakios_camera_ui_init(void)
{
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1200 * NSEC_PER_MSEC)),
	    dispatch_get_main_queue(), ^{ hakios_install_pill(0); });
}
