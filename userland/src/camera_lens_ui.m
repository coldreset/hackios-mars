/*
 * camera_lens_ui.m: stock iOS Camera-style rear lens selector (0.5 / 1 / 2)
 * with curved semi-circular arc zoom dial (0.5x -> 10x), direct slide,
 * pinch-to-zoom, live optical sensor crossover with hysteresis, front-camera
 * auto-hide, and Retina Flash white-screen pulse (libhakios.camera-ui.dylib).
 */
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <math.h>
#include <notify.h>
#include <stdint.h>
#include <stdio.h>

static inline double
hakios_zoom_base(int sensor)
{
	if (sensor == 2) return 0.5;
	if (sensor == 3) return 2.0;
	return 1.0;
}

/* Hysteresis prevents bouncing back and forth right on 1.0x or 2.0x while dragging. */
static inline int
hakios_zoom_sensor_hysteresis(double z, int current)
{
	if (current == 2) {
		if (z >= 1.98) return 3;
		if (z >= 0.98) return 0;
		return 2;
	}
	if (current == 0) {
		if (z <= 0.90) return 2;
		if (z >= 1.98) return 3;
		return 0;
	}
	/* current == 3 */
	if (z <= 0.90) return 2;
	if (z <= 1.85) return 0;
	return 3;
}

static uint64_t
now_ms(void)
{
	return (uint64_t)(CACurrentMediaTime() * 1000.0);
}

static int
zoom_haptic_step(double z)
{
	if (z < 0.75) return 0;
	if (z < 1.0) return 1;
	return 1 + (int)floor(z);
}

static NSString *
format_zoom_label(double z)
{
	if (fabs(z - round(z)) < 0.03 && z >= 1.0) {
		return [NSString stringWithFormat:@"%.0f×", round(z)];
	}
	return [NSString stringWithFormat:@"%.1f×", z];
}

/* Curved semi-circular arc zoom dial matching stock iOS 16.5 Camera layout. */
@interface HakiosArcZoomDial : UIView
@property (nonatomic, assign) double zoom;
@property (nonatomic, strong) UILabel *readout;
@end

static void hakios_hide_stock_zoom(UIView *v);

@implementation HakiosArcZoomDial

- (instancetype)initWithFrame:(CGRect)frame {
	self = [super initWithFrame:frame];
	if (self) {
		self.backgroundColor = [UIColor clearColor];
		self.opaque = NO;
		self.userInteractionEnabled = NO;
		self.alpha = 0.0;
		self.hidden = YES;

		_zoom = 1.0;
		_readout = [[UILabel alloc] initWithFrame:CGRectMake((frame.size.width - 76.0) * 0.5, 4.0, 76.0, 26.0)];
		_readout.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.55];
		_readout.layer.cornerRadius = 13.0;
		_readout.layer.masksToBounds = YES;
		_readout.textAlignment = NSTextAlignmentCenter;
		_readout.font = [UIFont monospacedDigitSystemFontOfSize:14.0 weight:UIFontWeightBold];
		_readout.textColor = [UIColor colorWithRed:1.0 green:0.84 blue:0.04 alpha:1.0];
		_readout.text = @"1×";
		[self addSubview:_readout];
	}
	return self;
}

- (void)setZoom:(double)z {
	if (z < 0.5) z = 0.5;
	if (z > 10.0) z = 10.0;
	_zoom = z;
	self.readout.text = format_zoom_label(z);
	[self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect {
	CGContextRef ctx = UIGraphicsGetCurrentContext();
	if (!ctx) return;

	CGFloat w = rect.size.width;
	CGFloat h = rect.size.height;
	CGFloat cx = w * 0.5;
	/* Place the arc center below the shutter bar so only the gentle top curve shows. */
	CGFloat radius = w * 0.62;
	CGFloat cy = h + radius - 58.0;
	const double radPerLog = 0.58;
	double logCur = log(_zoom);
	double logMin = log(0.5), logMax = log(10.0);

	/* Solid-soft dark arc band behind the ticks */
	CGContextSaveGState(ctx);
	CGContextSetRGBStrokeColor(ctx, 0.0, 0.0, 0.0, 0.62);
	CGContextSetLineWidth(ctx, 58.0);
	CGContextAddArc(ctx, cx, cy, radius - 22.0, -M_PI_2 - 0.62, -M_PI_2 + 0.62, 0);
	CGContextStrokePath(ctx);
	CGContextRestoreGState(ctx);

	/* Fine rotating tick marks */
	const int totalSteps = 56;
	for (int i = 0; i <= totalSteps; i++) {
		double lv = logMin + (logMax - logMin) * ((double)i / totalSteps);
		double ang = -M_PI_2 + (lv - logCur) * radPerLog;
		if (fabs(ang + M_PI_2) > 0.56) continue;
		BOOL isMajor = (i % 7 == 0);
		CGFloat rOuter = radius - 2.0;
		CGFloat rInner = rOuter - (isMajor ? 15.0 : 8.5);
		CGContextSetRGBStrokeColor(ctx, 1.0, 1.0, 1.0, isMajor ? 0.92 : 0.45);
		CGContextSetLineWidth(ctx, isMajor ? 1.5 : 1.0);
		CGContextMoveToPoint(ctx, cx + rInner * cos(ang), cy + rInner * sin(ang));
		CGContextAddLineToPoint(ctx, cx + rOuter * cos(ang), cy + rOuter * sin(ang));
		CGContextStrokePath(ctx);
	}

	/* Curved major labels (0.5, 1, 2, 5, 10) */
	const double majors[5] = { 0.5, 1.0, 2.0, 5.0, 10.0 };
	NSArray<NSString *> *labels = @[ @"0.5", @"1", @"2", @"5", @"10" ];
	NSDictionary *attrs = @{
		NSFontAttributeName: [UIFont monospacedDigitSystemFontOfSize:11.0 weight:UIFontWeightSemibold],
		NSForegroundColorAttributeName: [UIColor colorWithWhite:1.0 alpha:0.90],
	};
	for (int i = 0; i < 5; i++) {
		double ang = -M_PI_2 + (log(majors[i]) - logCur) * radPerLog;
		if (fabs(ang + M_PI_2) > 0.50) continue;
		CGFloat rText = radius - 31.0;
		CGFloat tx = cx + rText * cos(ang);
		CGFloat ty = cy + rText * sin(ang);
		NSString *t = labels[i];
		CGSize sz = [t sizeWithAttributes:attrs];
		CGContextSaveGState(ctx);
		CGContextTranslateCTM(ctx, tx, ty);
		CGContextRotateCTM(ctx, ang + M_PI_2);
		[t drawAtPoint:CGPointMake(-sz.width * 0.5, -sz.height * 0.5) withAttributes:attrs];
		CGContextRestoreGState(ctx);
	}

	/* Fixed yellow center needle */
	CGFloat rTip = radius + 4.0;
	CGFloat rBase = radius - 22.0;
	CGContextSetRGBStrokeColor(ctx, 1.0, 0.84, 0.04, 1.0);
	CGContextSetLineWidth(ctx, 2.4);
	CGContextMoveToPoint(ctx, cx, cy - rBase);
	CGContextAddLineToPoint(ctx, cx, cy - rTip);
	CGContextStrokePath(ctx);
}

@end

@interface HakiosLensPill : UIView <UIGestureRecognizerDelegate>
@property (nonatomic, strong) NSArray<UIButton *> *buttons;
@property (nonatomic, assign) NSInteger selectedSensor;
@property (nonatomic, assign) double currentZoom;
@property (nonatomic, assign) double dragStartZoom;
@property (nonatomic, assign) CGFloat dragStartX;
@property (nonatomic, assign) int lastHapticStep;
@property (nonatomic, assign) int lastSentSensor;
@property (nonatomic, assign) uint64_t lastSendMs;
@property (nonatomic, assign) uint64_t lastSwitchMs;
@property (nonatomic, assign) int zoomNotifyToken;
@property (nonatomic, assign) BOOL dialActive;
@property (nonatomic, assign) BOOL isFrontCamera;
@property (nonatomic, assign) NSUInteger collapseGen;
@property (nonatomic, strong) HakiosArcZoomDial *dial;
@property (nonatomic, strong) UISelectionFeedbackGenerator *haptic;
- (void)selectSensor:(NSInteger)sensor notify:(BOOL)send;
- (void)showDial;
- (void)scheduleCollapse:(double)delaySec;
- (void)applyZoom:(double)totalZoom allowSensorSwitch:(BOOL)switchSensor;
@end

@implementation HakiosLensPill

- (instancetype)initWithFrame:(CGRect)frame {
	self = [super initWithFrame:frame];
	if (self) {
		self.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.62];
		self.layer.cornerRadius = frame.size.height * 0.5;
		self.layer.borderWidth = 0.75;
		self.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.22].CGColor;
		self.clipsToBounds = YES;
		self.userInteractionEnabled = YES;

		_zoomNotifyToken = -1;
		notify_register_check("com.hakios.camera.zoom", &_zoomNotifyToken);
		_currentZoom = 1.0;
		_lastSentSensor = 0;
		_haptic = [[UISelectionFeedbackGenerator alloc] init];

		NSArray<NSString *> *titles = @[ @"0.5", @"1×", @"2" ];
		NSArray<NSNumber *> *sensors = @[ @2, @0, @3 ];
		NSMutableArray<UIButton *> *btns = [NSMutableArray array];
		CGFloat w = frame.size.width / 3.0;
		for (NSUInteger i = 0; i < 3; i++) {
			UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
			b.frame = CGRectMake(w * i + 2.0, 2.0, w - 4.0, frame.size.height - 4.0);
			b.tag = sensors[i].integerValue;
			[b setTitle:titles[i] forState:UIControlStateNormal];
			b.titleLabel.font = [UIFont monospacedDigitSystemFontOfSize:13.0 weight:UIFontWeightSemibold];
			[b addTarget:self action:@selector(lensTapped:) forControlEvents:UIControlEventTouchUpInside];
			[self addSubview:b];
			[btns addObject:b];
		}
		self.buttons = btns;
		[self selectSensor:0 notify:NO];

		/* Direct horizontal slide opens the arc dial immediately (stock iOS Camera feel). */
		UIPanGestureRecognizer *pan = [[UIPanGestureRecognizer alloc]
		    initWithTarget:self action:@selector(handlePan:)];
		pan.delegate = self;
		pan.cancelsTouchesInView = YES;
		[self addGestureRecognizer:pan];

		/* Quick long-press (0.15 s) also opens the arc dial even before sliding. */
		UILongPressGestureRecognizer *lp = [[UILongPressGestureRecognizer alloc]
		    initWithTarget:self action:@selector(handleLongPress:)];
		lp.minimumPressDuration = 0.15;
		lp.allowableMovement = 1000.0;
		lp.delegate = self;
		lp.cancelsTouchesInView = YES;
		[self addGestureRecognizer:lp];
	}
	return self;
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)a shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer *)b {
	(void)a; (void)b;
	return NO;
}

- (void)lensTapped:(UIButton *)sender {
	[self selectSensor:sender.tag notify:YES];
}

- (void)updateLabelsForSensor:(NSInteger)sensor zoom:(double)z {
	NSArray<NSString *> *inactive = @[ @"0.5", @"1", @"2" ];
	NSArray<NSString *> *activeDef = @[ @"0.5×", @"1×", @"2×" ];
	const int order[3] = { 2, 0, 3 };
	for (NSUInteger i = 0; i < 3; i++) {
		UIButton *b = self.buttons[i];
		BOOL active = (order[i] == sensor);
		NSString *label = active ? activeDef[i] : inactive[i];
		if (active && fabs(z - hakios_zoom_base((int)sensor)) >= 0.06) {
			label = format_zoom_label(z);
		}
		[b setTitle:label forState:UIControlStateNormal];
		if (active) {
			b.backgroundColor = [UIColor colorWithWhite:0.25 alpha:0.88];
			b.layer.cornerRadius = b.bounds.size.height * 0.5;
			[b setTitleColor:[UIColor colorWithRed:1.0 green:0.84 blue:0.04 alpha:1.0] forState:UIControlStateNormal];
		} else {
			b.backgroundColor = [UIColor clearColor];
			[b setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
		}
	}
}

- (void)selectSensor:(NSInteger)sensor notify:(BOOL)send {
	self.selectedSensor = sensor;
	self.currentZoom = hakios_zoom_base((int)sensor);
	self.lastSentSensor = (int)sensor;
	[self updateLabelsForSensor:sensor zoom:self.currentZoom];
	if (self.superview != nil) hakios_hide_stock_zoom(self.superview);
	if (send) {
		char name[64];
		snprintf(name, sizeof(name), "com.hakios.camera.lens.%ld", (long)sensor);
		notify_post(name);
	}
}

- (void)showDial {
	UIView *host = self.superview;
	if (host == nil || self.dial == nil || self.isFrontCamera) return;
	self.collapseGen++;
	self.dialActive = YES;
	self.dial.zoom = self.currentZoom;
	self.dial.hidden = NO;
	hakios_hide_stock_zoom(host);
	[host bringSubviewToFront:self.dial];
	[UIView animateWithDuration:0.15 animations:^{
		self.dial.alpha = 1.0;
		self.alpha = 0.0;
	}];
}

- (void)scheduleCollapse:(double)delaySec {
	NSUInteger gen = ++self.collapseGen;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delaySec * NSEC_PER_SEC)),
	    dispatch_get_main_queue(), ^{
		if (self.collapseGen != gen || self.isFrontCamera) return;
		self.dialActive = NO;
		[UIView animateWithDuration:0.20 animations:^{
			self.dial.alpha = 0.0;
			self.alpha = 1.0;
		} completion:^(BOOL done) {
			(void)done;
			if (!self.dialActive && self.dial.alpha < 0.05) self.dial.hidden = YES;
		}];
	});
}

- (void)sendPackedZoom:(double)totalZoom sensor:(int)sensor {
	double base = hakios_zoom_base(sensor);
	double crop = totalZoom / base;
	if (crop < 1.0) crop = 1.0;
	if (crop > 16.0) crop = 16.0;
	uint32_t crop_x100 = (uint32_t)llround(crop * 100.0);
	uint64_t packed = ((uint64_t)(uint32_t)sensor << 32) | (uint64_t)crop_x100;
	if (self.zoomNotifyToken >= 0) {
		notify_set_state(self.zoomNotifyToken, packed);
	}
	notify_post("com.hakios.camera.zoom");
	if (sensor != self.lastSentSensor) {
		self.lastSwitchMs = now_ms();
	}
	self.lastSentSensor = sensor;
	self.lastSendMs = now_ms();
}

- (void)applyZoom:(double)totalZoom allowSensorSwitch:(BOOL)switchSensor {
	if (totalZoom < 0.5) totalZoom = 0.5;
	if (totalZoom > 10.0) totalZoom = 10.0;
	self.currentZoom = totalZoom;
	if (self.dial != nil) {
		self.dial.zoom = totalZoom;
	}
	int step = zoom_haptic_step(totalZoom);
	if (step != self.lastHapticStep) {
		self.lastHapticStep = step;
		[self.haptic selectionChanged];
	}
	uint64_t t = now_ms();
	int targetSensor = self.lastSentSensor;
	if (switchSensor) {
		int candidate = hakios_zoom_sensor_hysteresis(totalZoom, self.lastSentSensor);
		if (candidate != self.lastSentSensor && (t - self.lastSwitchMs >= 180)) {
			targetSensor = candidate;
		}
	}
	self.selectedSensor = targetSensor;
	[self updateLabelsForSensor:targetSensor zoom:totalZoom];
	if (t - self.lastSendMs >= 50 || targetSensor != self.lastSentSensor) {
		[self sendPackedZoom:totalZoom sensor:targetSensor];
	}
}

- (void)handlePan:(UIPanGestureRecognizer *)gr {
	UIView *host = self.superview;
	if (host == nil) return;
	CGPoint pt = [gr locationInView:host];
	if (gr.state == UIGestureRecognizerStateBegan) {
		self.dragStartX = pt.x;
		self.dragStartZoom = self.currentZoom;
		self.lastHapticStep = zoom_haptic_step(self.currentZoom);
		[self.haptic prepare];
		[self showDial];
	} else if (gr.state == UIGestureRecognizerStateChanged) {
		CGFloat dx = pt.x - self.dragStartX;
		double z = self.dragStartZoom * exp(-(double)dx / 120.0);
		[self applyZoom:z allowSensorSwitch:YES];
	} else if (gr.state == UIGestureRecognizerStateEnded ||
	    gr.state == UIGestureRecognizerStateCancelled ||
	    gr.state == UIGestureRecognizerStateFailed) {
		int finalSensor = hakios_zoom_sensor_hysteresis(self.currentZoom, self.lastSentSensor);
		self.selectedSensor = finalSensor;
		[self updateLabelsForSensor:finalSensor zoom:self.currentZoom];
		[self sendPackedZoom:self.currentZoom sensor:finalSensor];
		[self scheduleCollapse:1.2];
	}
}

- (void)handleLongPress:(UILongPressGestureRecognizer *)gr {
	UIView *host = self.superview;
	if (host == nil) return;
	CGPoint pt = [gr locationInView:host];
	if (gr.state == UIGestureRecognizerStateBegan) {
		self.dragStartX = pt.x;
		self.dragStartZoom = self.currentZoom;
		self.lastHapticStep = zoom_haptic_step(self.currentZoom);
		[self.haptic prepare];
		[self showDial];
	} else if (gr.state == UIGestureRecognizerStateChanged) {
		CGFloat dx = pt.x - self.dragStartX;
		double z = self.dragStartZoom * exp(-(double)dx / 120.0);
		[self applyZoom:z allowSensorSwitch:YES];
	} else if (gr.state == UIGestureRecognizerStateEnded ||
	    gr.state == UIGestureRecognizerStateCancelled ||
	    gr.state == UIGestureRecognizerStateFailed) {
		int finalSensor = hakios_zoom_sensor_hysteresis(self.currentZoom, self.lastSentSensor);
		self.selectedSensor = finalSensor;
		[self updateLabelsForSensor:finalSensor zoom:self.currentZoom];
		[self sendPackedZoom:self.currentZoom sensor:finalSensor];
		[self scheduleCollapse:1.2];
	}
}

@end

@interface HakiosPinchHandler : NSObject <UIGestureRecognizerDelegate>
@property (nonatomic, assign) double startZoom;
@end

static HakiosLensPill *gPill = nil;
static HakiosArcZoomDial *gDial = nil;
static HakiosPinchHandler *gPinchHandler = nil;
static UIView *gRetinaOverlay = nil;

@implementation HakiosPinchHandler

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)a shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer *)b {
	(void)a; (void)b;
	return YES;
}

- (void)handlePinch:(UIPinchGestureRecognizer *)gr {
	if (gPill == nil || gPill.isFrontCamera) return;
	if (gr.state == UIGestureRecognizerStateBegan) {
		self.startZoom = gPill.currentZoom;
		gPill.lastHapticStep = zoom_haptic_step(gPill.currentZoom);
		[gPill.haptic prepare];
		[gPill showDial];
	} else if (gr.state == UIGestureRecognizerStateChanged) {
		double z = self.startZoom * (double)gr.scale;
		[gPill applyZoom:z allowSensorSwitch:YES];
	} else if (gr.state == UIGestureRecognizerStateEnded ||
	    gr.state == UIGestureRecognizerStateCancelled ||
	    gr.state == UIGestureRecognizerStateFailed) {
		int finalSensor = hakios_zoom_sensor_hysteresis(gPill.currentZoom, gPill.lastSentSensor);
		gPill.selectedSensor = finalSensor;
		[gPill updateLabelsForSensor:finalSensor zoom:gPill.currentZoom];
		[gPill sendPackedZoom:gPill.currentZoom sensor:finalSensor];
		[gPill scheduleCollapse:1.2];
	}
}

@end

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
hakios_trigger_retina_flash(UIWindow *win)
{
	if (win == nil) return;
	if (gRetinaOverlay == nil) {
		gRetinaOverlay = [[UIView alloc] initWithFrame:win.bounds];
		gRetinaOverlay.backgroundColor = [UIColor colorWithRed:1.0 green:0.97 blue:0.93 alpha:1.0];
		gRetinaOverlay.userInteractionEnabled = NO;
		gRetinaOverlay.alpha = 0.0;
		gRetinaOverlay.hidden = YES;
		gRetinaOverlay.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
		[win addSubview:gRetinaOverlay];
	}
	[win bringSubviewToFront:gRetinaOverlay];
	gRetinaOverlay.hidden = NO;
	[UIView animateWithDuration:0.06 animations:^{
		gRetinaOverlay.alpha = 1.0;
	} completion:^(BOOL done) {
		(void)done;
		[UIView animateWithDuration:0.18 delay:0.22 options:0 animations:^{
			gRetinaOverlay.alpha = 0.0;
		} completion:^(BOOL finished) {
			(void)finished;
			gRetinaOverlay.hidden = YES;
		}];
	}];
}

static void
hakios_force_hide_view_class(const char *cname)
{
	Class cls = objc_getClass(cname);
	if (cls == Nil) return;
	SEL sHidden = @selector(setHidden:);
	Method mHidden = class_getInstanceMethod(cls, sHidden);
	if (mHidden != NULL) {
		IMP orig = method_getImplementation(mHidden);
		IMP wrap = imp_implementationWithBlock(^(id selfObj, BOOL h) {
			(void)h;
			((void (*)(id, SEL, BOOL))orig)(selfObj, sHidden, YES);
		});
		if (!class_addMethod(cls, sHidden, wrap, method_getTypeEncoding(mHidden))) {
			method_setImplementation(mHidden, wrap);
		}
	}
	SEL sAlpha = @selector(setAlpha:);
	Method mAlpha = class_getInstanceMethod(cls, sAlpha);
	if (mAlpha != NULL) {
		IMP orig = method_getImplementation(mAlpha);
		IMP wrap = imp_implementationWithBlock(^(id selfObj, CGFloat a) {
			(void)a;
			((void (*)(id, SEL, CGFloat))orig)(selfObj, sAlpha, 0.0);
		});
		if (!class_addMethod(cls, sAlpha, wrap, method_getTypeEncoding(mAlpha))) {
			method_setImplementation(mAlpha, wrap);
		}
	}
}

static void
hakios_hide_stock_zoom(UIView *v)
{
	if (v == nil || v == gPill || v == gDial || v == gRetinaOverlay) return;
	NSString *cls = NSStringFromClass([v class]);
	if ([cls hasPrefix:@"CAMZoom"]) {
		v.hidden = YES;
		v.alpha = 0.0;
		return;
	}
	for (UIView *sub in v.subviews) {
		hakios_hide_stock_zoom(sub);
	}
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
	static bool zoom_swizzled;
	if (!zoom_swizzled) {
		zoom_swizzled = true;
		const char *zclasses[] = {
			"CAMZoomControl", "CAMZoomButton", "CAMZoomFactorLabel",
			"CAMZoomButtonPlatter", "CAMZoomSlider", "CAMZoomDial", NULL
		};
		for (int i = 0; zclasses[i] != NULL; i++) {
			hakios_force_hide_view_class(zclasses[i]);
		}
	}
	hakios_hide_stock_zoom(win);
	if (gPill != nil) return;
	CGFloat pillW = win.bounds.size.width * 0.44;
	CGFloat pillH = 38.0;
	CGFloat cx = win.bounds.size.width * 0.5;
	CGFloat cy = win.bounds.size.height * 0.663;
	gPill = [[HakiosLensPill alloc] initWithFrame:CGRectMake(cx - pillW * 0.5, cy - pillH * 0.5, pillW, pillH)];
	gPill.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
	    UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;

	CGFloat dialW = win.bounds.size.width;
	CGFloat dialH = 128.0;
	gDial = [[HakiosArcZoomDial alloc] initWithFrame:CGRectMake(0.0, cy - dialH * 0.5 - 12.0, dialW, dialH)];
	gDial.clipsToBounds = YES;
	gDial.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin |
	    UIViewAutoresizingFlexibleBottomMargin;
	gPill.dial = gDial;

	[win addSubview:gPill];
	[win addSubview:gDial];
	[win bringSubviewToFront:gPill];

	/* Pinch-to-zoom anywhere on the Camera window opens the same curved arc dial. */
	gPinchHandler = [[HakiosPinchHandler alloc] init];
	UIPinchGestureRecognizer *pinch = [[UIPinchGestureRecognizer alloc]
	    initWithTarget:gPinchHandler action:@selector(handlePinch:)];
	pinch.delegate = gPinchHandler;
	pinch.cancelsTouchesInView = NO;
	[win addGestureRecognizer:pinch];

	int tok = 0;
	const int sensors[3] = { 0, 2, 3 };
	for (int i = 0; i < 3; i++) {
		char name[64];
		int s = sensors[i];
		snprintf(name, sizeof(name), "com.hakios.camera.lens.%d", s);
		notify_register_dispatch(name, &tok, dispatch_get_main_queue(), ^(int t) {
			(void)t;
			if (gPill != nil && (gPill.selectedSensor != s || fabs(gPill.currentZoom - hakios_zoom_base(s)) >= 0.05)) {
				[gPill selectSensor:s notify:NO];
			}
		});
	}
	int tok_front = 0, tok_back = 0, tok_rf = 0;
	notify_register_dispatch("com.hakios.camera.facing.front", &tok_front, dispatch_get_main_queue(), ^(int t) {
		(void)t;
		if (gPill == nil) return;
		gPill.isFrontCamera = YES;
		gPill.dialActive = NO;
		gPill.collapseGen++;
		[UIView animateWithDuration:0.15 animations:^{
			gPill.alpha = 0.0;
			gDial.alpha = 0.0;
		} completion:^(BOOL done) {
			(void)done;
			if (gPill.alpha < 0.05) gPill.hidden = YES;
			if (gDial.alpha < 0.05) gDial.hidden = YES;
		}];
	});
	notify_register_dispatch("com.hakios.camera.facing.back", &tok_back, dispatch_get_main_queue(), ^(int t) {
		(void)t;
		if (gPill == nil) return;
		gPill.isFrontCamera = NO;
		gPill.hidden = NO;
		[UIView animateWithDuration:0.15 animations:^{ gPill.alpha = 1.0; }];
	});
	notify_register_dispatch("com.hakios.camera.retina_flash", &tok_rf, dispatch_get_main_queue(), ^(int t) {
		(void)t;
		hakios_trigger_retina_flash(hakios_find_key_window());
	});
}

__attribute__((constructor))
static void
hakios_camera_ui_init(void)
{
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1200 * NSEC_PER_MSEC)),
	    dispatch_get_main_queue(), ^{ hakios_install_pill(0); });
}
