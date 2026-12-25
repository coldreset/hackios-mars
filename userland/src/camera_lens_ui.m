/*
 * camera_lens_ui.m: floating lens selector pill (0.5x / 1x / 2x) with stock
 * iOS Camera-style long-press-and-slide continuous zoom dial (0.5x -> 10x),
 * injected into stock Camera.app (libhakios.camera-ui.dylib).
 *
 * - Short tap on 0.5x / 1x / 2x switches the physical rear sensor (OV13B10 /
 *   S5KGN2 / OV08A10) cleanly via Darwin notification com.hakios.camera.lens.*.
 * - Long-press (>= 0.22 s) and drag horizontally expands a logarithmic ruler
 *   dial (0.5x - 10x) with live yellow readout and haptic ticks, sending packed
 *   (sensor << 32) | crop_x100 over com.hakios.camera.zoom (notify_set_state).
 * - Automatically hides while Front Camera is active.
 */
#import <UIKit/UIKit.h>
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

static inline int
hakios_zoom_sensor(double total_zoom)
{
	if (total_zoom < 0.995) return 2;   /* OV13B10 0.5x - 0.99x */
	if (total_zoom < 1.995) return 0;   /* S5KGN2  1.0x - 1.99x */
	return 3;                           /* OV08A10 2.0x - 10.0x */
}

@interface HakiosZoomDial : UIView
@property (nonatomic, assign) double zoom;
@property (nonatomic, strong) UILabel *readout;
@end

@implementation HakiosZoomDial

- (instancetype)initWithFrame:(CGRect)frame {
	self = [super initWithFrame:frame];
	if (self) {
		self.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.68];
		self.layer.cornerRadius = 16.0;
		self.layer.borderWidth = 0.75;
		self.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.22].CGColor;
		self.clipsToBounds = YES;
		self.userInteractionEnabled = NO;
		self.alpha = 0.0;
		self.hidden = YES;

		_zoom = 1.0;
		_readout = [[UILabel alloc] initWithFrame:CGRectMake(0, 6, frame.size.width, 22)];
		_readout.textAlignment = NSTextAlignmentCenter;
		_readout.font = [UIFont monospacedDigitSystemFontOfSize:15.0 weight:UIFontWeightBold];
		_readout.textColor = [UIColor colorWithRed:1.0 green:0.84 blue:0.04 alpha:1.0];
		_readout.text = @"1.0×";
		[self addSubview:_readout];
	}
	return self;
}

- (void)setZoom:(double)z {
	if (z < 0.5) z = 0.5;
	if (z > 10.0) z = 10.0;
	_zoom = z;
	if (fabs(z - round(z)) < 0.03 && z >= 1.0) {
		self.readout.text = [NSString stringWithFormat:@"%.0f×", round(z)];
	} else {
		self.readout.text = [NSString stringWithFormat:@"%.1f×", z];
	}
	[self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect {
	CGContextRef ctx = UIGraphicsGetCurrentContext();
	if (!ctx) return;
	CGFloat w = rect.size.width;
	CGFloat h = rect.size.height;
	CGFloat cx = w * 0.5;
	CGFloat baseY = h - 18.0;
	const double pxPerLog = 125.0;
	double logCur = log(_zoom);

	/* Fine tick marks along log scale from 0.5x to 10.0x */
	const int totalSteps = 60;
	double logMin = log(0.5), logMax = log(10.0);
	NSDictionary *majorAttrs = @{
		NSFontAttributeName: [UIFont monospacedDigitSystemFontOfSize:10.0 weight:UIFontWeightSemibold],
		NSForegroundColorAttributeName: [UIColor colorWithWhite:1.0 alpha:0.85],
	};

	for (int i = 0; i <= totalSteps; i++) {
		double lv = logMin + (logMax - logMin) * ((double)i / totalSteps);
		double dx = (lv - logCur) * pxPerLog;
		CGFloat x = cx + (CGFloat)dx;
		if (x < 12.0 || x > w - 12.0) continue;
		BOOL isMajor = (i % 10 == 0);
		CGFloat th = isMajor ? 16.0 : 9.0;
		CGFloat alpha = isMajor ? 0.90 : 0.42;
		CGContextSetRGBStrokeColor(ctx, 1.0, 1.0, 1.0, alpha);
		CGContextSetLineWidth(ctx, isMajor ? 1.5 : 1.0);
		CGContextMoveToPoint(ctx, x, baseY);
		CGContextAddLineToPoint(ctx, x, baseY - th);
		CGContextStrokePath(ctx);
	}

	/* Major numeric labels (0.5, 1, 2, 5, 10) */
	const double majors[5] = { 0.5, 1.0, 2.0, 5.0, 10.0 };
	NSArray<NSString *> *labels = @[ @"0.5", @"1", @"2", @"5", @"10" ];
	for (int i = 0; i < 5; i++) {
		double dx = (log(majors[i]) - logCur) * pxPerLog;
		CGFloat x = cx + (CGFloat)dx;
		if (x < 18.0 || x > w - 18.0) continue;
		NSString *t = labels[i];
		CGSize sz = [t sizeWithAttributes:majorAttrs];
		[t drawAtPoint:CGPointMake(x - sz.width * 0.5, baseY + 2.0) withAttributes:majorAttrs];
	}

	/* Fixed yellow center needle */
	CGContextSetRGBStrokeColor(ctx, 1.0, 0.84, 0.04, 1.0);
	CGContextSetLineWidth(ctx, 2.2);
	CGContextMoveToPoint(ctx, cx, baseY + 1.0);
	CGContextAddLineToPoint(ctx, cx, baseY - 20.0);
	CGContextStrokePath(ctx);
}

@end

@interface HakiosLensPill : UIView
@property (nonatomic, strong) NSArray<UIButton *> *buttons;
@property (nonatomic, assign) NSInteger selectedSensor;
@property (nonatomic, assign) double currentZoom;
@property (nonatomic, assign) double dragStartZoom;
@property (nonatomic, assign) CGFloat dragStartX;
@property (nonatomic, assign) int lastHapticStep;
@property (nonatomic, assign) int lastSentSensor;
@property (nonatomic, assign) uint64_t lastSendMs;
@property (nonatomic, assign) int zoomNotifyToken;
@property (nonatomic, strong) HakiosZoomDial *dial;
@property (nonatomic, strong) UISelectionFeedbackGenerator *haptic;
- (void)selectSensor:(NSInteger)sensor notify:(BOOL)send;
- (void)applyZoom:(double)totalZoom allowSensorSwitch:(BOOL)switchSensor;
@end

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

		_zoomNotifyToken = -1;
		notify_register_check("com.hakios.camera.zoom", &_zoomNotifyToken);
		_currentZoom = 1.0;
		_lastSentSensor = 0;
		_haptic = [[UISelectionFeedbackGenerator alloc] init];

		NSArray<NSString *> *titles = @[ @"0.5×", @"1×", @"2×" ];
		NSArray<NSNumber *> *sensors = @[ @2, @0, @3 ];
		NSMutableArray<UIButton *> *btns = [NSMutableArray array];
		CGFloat w = frame.size.width / 3.0;
		for (NSUInteger i = 0; i < 3; i++) {
			UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
			b.frame = CGRectMake(w * i, 0, w, frame.size.height);
			b.tag = sensors[i].integerValue;
			[b setTitle:titles[i] forState:UIControlStateNormal];
			b.titleLabel.font = [UIFont monospacedDigitSystemFontOfSize:13.0 weight:UIFontWeightSemibold];
			[b addTarget:self action:@selector(lensTapped:) forControlEvents:UIControlEventTouchUpInside];
			[self addSubview:b];
			[btns addObject:b];
		}
		self.buttons = btns;
		[self selectSensor:0 notify:NO];

		UILongPressGestureRecognizer *lp = [[UILongPressGestureRecognizer alloc]
		    initWithTarget:self action:@selector(handleLongPress:)];
		lp.minimumPressDuration = 0.22;
		lp.allowableMovement = 1000.0;
		lp.cancelsTouchesInView = YES;
		[self addGestureRecognizer:lp];
	}
	return self;
}

- (void)lensTapped:(UIButton *)sender {
	[self selectSensor:sender.tag notify:YES];
}

- (void)updateLabelsForSensor:(NSInteger)sensor zoom:(double)z {
	NSArray<NSString *> *defaults = @[ @"0.5×", @"1×", @"2×" ];
	const int order[3] = { 2, 0, 3 };
	for (NSUInteger i = 0; i < 3; i++) {
		UIButton *b = self.buttons[i];
		BOOL active = (order[i] == sensor);
		NSString *label = defaults[i];
		if (active && fabs(z - hakios_zoom_base((int)sensor)) >= 0.06) {
			if (fabs(z - round(z)) < 0.03 && z >= 1.0) {
				label = [NSString stringWithFormat:@"%.0f×", round(z)];
			} else {
				label = [NSString stringWithFormat:@"%.1f×", z];
			}
		}
		[b setTitle:label forState:UIControlStateNormal];
		if (active) {
			b.backgroundColor = [UIColor colorWithWhite:0.25 alpha:0.85];
			b.layer.cornerRadius = self.frame.size.height * 0.42;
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
	if (send) {
		char name[64];
		snprintf(name, sizeof(name), "com.hakios.camera.lens.%ld", (long)sensor);
		notify_post(name);
	}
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
	int targetSensor = switchSensor ? hakios_zoom_sensor(totalZoom) : self.lastSentSensor;
	self.selectedSensor = targetSensor;
	[self updateLabelsForSensor:targetSensor zoom:totalZoom];
	uint64_t t = now_ms();
	if (t - self.lastSendMs >= 50 || (switchSensor && targetSensor != self.lastSentSensor)) {
		[self sendPackedZoom:totalZoom sensor:targetSensor];
	}
}

- (void)handleLongPress:(UILongPressGestureRecognizer *)gr {
	UIView *host = self.superview;
	if (host == nil || self.dial == nil) return;
	CGPoint pt = [gr locationInView:host];
	if (gr.state == UIGestureRecognizerStateBegan) {
		self.dragStartX = pt.x;
		self.dragStartZoom = self.currentZoom;
		self.lastHapticStep = zoom_haptic_step(self.currentZoom);
		[self.haptic prepare];
		self.dial.zoom = self.currentZoom;
		self.dial.hidden = NO;
		[host bringSubviewToFront:self.dial];
		[UIView animateWithDuration:0.16 animations:^{
			self.dial.alpha = 1.0;
			self.alpha = 0.0;
		}];
	} else if (gr.state == UIGestureRecognizerStateChanged) {
		/* Dragging left zooms in, dragging right zooms out (matches stock iOS Camera). */
		CGFloat dx = pt.x - self.dragStartX;
		double z = self.dragStartZoom * exp(-(double)dx / 115.0);
		[self applyZoom:z allowSensorSwitch:NO];
	} else if (gr.state == UIGestureRecognizerStateEnded ||
	    gr.state == UIGestureRecognizerStateCancelled ||
	    gr.state == UIGestureRecognizerStateFailed) {
		int finalSensor = hakios_zoom_sensor(self.currentZoom);
		self.selectedSensor = finalSensor;
		[self updateLabelsForSensor:finalSensor zoom:self.currentZoom];
		[self sendPackedZoom:self.currentZoom sensor:finalSensor];
		[UIView animateWithDuration:0.20 delay:0.55 options:0 animations:^{
			self.dial.alpha = 0.0;
			self.alpha = 1.0;
		} completion:^(BOOL done) {
			(void)done;
			if (self.dial.alpha < 0.05) self.dial.hidden = YES;
		}];
	}
}

@end

static HakiosLensPill *gPill = nil;
static HakiosZoomDial *gDial = nil;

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
	CGFloat cx = win.bounds.size.width * 0.5;
	CGFloat cy = win.bounds.size.height * 0.663;
	gPill = [[HakiosLensPill alloc] initWithFrame:CGRectMake(cx - pillW * 0.5, cy - pillH * 0.5, pillW, pillH)];
	gPill.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
	    UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;

	CGFloat dialW = win.bounds.size.width * 0.90;
	CGFloat dialH = 74.0;
	gDial = [[HakiosZoomDial alloc] initWithFrame:CGRectMake(cx - dialW * 0.5, cy - dialH * 0.5 - 6.0, dialW, dialH)];
	gDial.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
	    UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
	gPill.dial = gDial;

	[win addSubview:gPill];
	[win addSubview:gDial];
	[win bringSubviewToFront:gPill];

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
	int tok_front = 0, tok_back = 0;
	notify_register_dispatch("com.hakios.camera.facing.front", &tok_front, dispatch_get_main_queue(), ^(int t) {
		(void)t;
		if (gPill == nil) return;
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
		gPill.hidden = NO;
		[UIView animateWithDuration:0.15 animations:^{ gPill.alpha = 1.0; }];
	});
}

__attribute__((constructor))
static void
hakios_camera_ui_init(void)
{
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1200 * NSEC_PER_MSEC)),
	    dispatch_get_main_queue(), ^{ hakios_install_pill(0); });
}
