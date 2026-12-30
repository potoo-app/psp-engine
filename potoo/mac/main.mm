// The Mac app Potoo starts for a game: PPSSPP <config.json>
// The file is what potoo_engine_start takes, plus
//   fullScreen: whether it opens that way. sound: off when false.
//   lan: the socket Potoo answers for the room's network on, see lan_socket.h.
// It prints "first frame" when the game shows its first picture and "ended" when everything is saved and stopped.
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#import <Carbon/Carbon.h>
#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>

#include <cstdio>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_map>

#include "potoo/lan_socket.h"
#include "potoo/potoo_engine.h"

namespace {

enum Button : uint32_t {
	Select = 0x0001, Start = 0x0008,
	Up = 0x0010, Right = 0x0020, Down = 0x0040, Left = 0x0080,
	L = 0x0100, R = 0x0200,
	Triangle = 0x1000, Circle = 0x2000, Cross = 0x4000, Square = 0x8000,
};

// By place on the keyboard, so other layouts get the same shape.
const std::unordered_map<uint16_t, uint32_t> kKeys = {
	{kVK_ANSI_Z, Cross}, {kVK_ANSI_X, Circle}, {kVK_ANSI_A, Square}, {kVK_ANSI_S, Triangle},
	{kVK_ANSI_Q, L}, {kVK_ANSI_W, R}, {kVK_Space, Start}, {kVK_Return, Select},
	{kVK_UpArrow, Up}, {kVK_DownArrow, Down}, {kVK_LeftArrow, Left}, {kVK_RightArrow, Right},
};

struct Direction {
	float x, y;
};

const std::unordered_map<uint16_t, Direction> kStick = {
	{kVK_ANSI_I, {0, 1}}, {kVK_ANSI_K, {0, -1}}, {kVK_ANSI_J, {-1, 0}}, {kVK_ANSI_L, {1, 0}},
};

void Say(const char *text) {
	puts(text);
	fflush(stdout);
}

bool JoinRoom(const char *path) {
	sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	if (strlcpy(address.sun_path, path, sizeof(address.sun_path)) >= sizeof(address.sun_path)) {
		return false;
	}
	const int room = socket(AF_UNIX, SOCK_STREAM, 0);
	if (room < 0) {
		return false;
	}
	if (connect(room, (const sockaddr *)&address, sizeof(address)) != 0) {
		close(room);
		return false;
	}
	const PotooLan lan = PotooLanOverSocket(room);
	potoo_engine_lan(&lan);
	return true;
}

// Quitting waits in a nested run loop, where the main dispatch queue may be stuck behind the block that asked to quit.
void OnMain(void (^block)()) {
	CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, block);
	CFRunLoopWakeUp(CFRunLoopGetMain());
}

}  // namespace

@interface GameInput : NSObject
- (void)start;
- (BOOL)key:(uint16_t)code down:(BOOL)down;
- (void)releaseKeys;
@end

@implementation GameInput {
	uint32_t _keys;
	NSMutableSet<NSNumber *> *_stick;
}

- (void)start {
	_stick = [NSMutableSet set];
	NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
	[center addObserver:self selector:@selector(connected:) name:GCControllerDidConnectNotification object:nil];
	[center addObserver:self selector:@selector(send) name:GCControllerDidDisconnectNotification object:nil];
	for (GCController *controller in GCController.controllers) {
		[self listenTo:controller];
	}
}

- (void)connected:(NSNotification *)note {
	[self listenTo:note.object];
}

- (void)listenTo:(GCController *)controller {
	__weak GameInput *input = self;
	controller.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *, GCControllerElement *) {
		[input send];
	};
}

- (BOOL)key:(uint16_t)code down:(BOOL)down {
	if (auto key = kKeys.find(code); key != kKeys.end()) {
		_keys = down ? _keys | key->second : _keys & ~key->second;
	} else if (kStick.count(code)) {
		if (down) {
			[_stick addObject:@(code)];
		} else {
			[_stick removeObject:@(code)];
		}
	} else {
		return NO;
	}
	[self send];
	return YES;
}

- (void)releaseKeys {
	_keys = 0;
	[_stick removeAllObjects];
	[self send];
}

- (void)send {
	uint32_t held = _keys;
	float x = 0, y = 0;
	for (NSNumber *code in _stick) {
		const Direction direction = kStick.at(code.unsignedShortValue);
		x += direction.x;
		y += direction.y;
	}
	for (GCController *controller in GCController.controllers) {
		GCExtendedGamepad *pad = controller.extendedGamepad;
		if (!pad) {
			continue;
		}
		const auto add = [&held](GCControllerButtonInput *button, uint32_t bit) {
			if (button.isPressed) {
				held |= bit;
			}
		};
		add(pad.buttonA, Cross);
		add(pad.buttonB, Circle);
		add(pad.buttonX, Square);
		add(pad.buttonY, Triangle);
		add(pad.leftShoulder, L);
		add(pad.rightShoulder, R);
		add(pad.buttonMenu, Start);
		add(pad.buttonOptions, Select);
		add(pad.dpad.up, Up);
		add(pad.dpad.down, Down);
		add(pad.dpad.left, Left);
		add(pad.dpad.right, Right);
		x += pad.leftThumbstick.xAxis.value;
		y += pad.leftThumbstick.yAxis.value;
	}
	potoo_engine_input(held, x, y);
}

@end

@interface GameView : NSView
@property(nonatomic, readonly) CAMetalLayer *metal;
@property(nonatomic) GameInput *input;
@end

@implementation GameView

- (instancetype)initWithFrame:(NSRect)frame {
	if (self = [super initWithFrame:frame]) {
		_metal = [CAMetalLayer layer];
		_metal.backgroundColor = NSColor.blackColor.CGColor;
		self.layer = _metal;
		self.wantsLayer = YES;
		self.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
	}
	return self;
}

- (BOOL)acceptsFirstResponder {
	return YES;
}

- (void)setFrameSize:(NSSize)size {
	[super setFrameSize:size];
	[self tellSize];
}

- (void)viewDidChangeBackingProperties {
	[super viewDidChangeBackingProperties];
	[self tellSize];
}

- (void)tellSize {
	const CGFloat scale = self.window ? self.window.backingScaleFactor : 1;
	const NSSize size = self.bounds.size;
	[CATransaction begin];
	CATransaction.disableActions = YES;
	_metal.contentsScale = scale;
	_metal.bounds = CGRectMake(0, 0, size.width, size.height);
	[CATransaction commit];
	potoo_engine_resize((int32_t)(size.width * scale), (int32_t)(size.height * scale));
}

- (void)keyDown:(NSEvent *)event {
	if (event.modifierFlags & NSEventModifierFlagCommand || !(event.isARepeat || [_input key:event.keyCode down:YES])) {
		[super keyDown:event];
	}
}

- (void)keyUp:(NSEvent *)event {
	if (![_input key:event.keyCode down:NO]) {
		[super keyUp:event];
	}
}

@end

@interface GameApp : NSObject <NSApplicationDelegate, NSWindowDelegate>
- (instancetype)initWithConfig:(NSString *)config;
@property(nonatomic) int status;
@end

@implementation GameApp {
	NSString *_config;
	NSDictionary *_options;
	NSWindow *_window;
	GameView *_view;
	GameInput *_input;
	AudioUnit _audio;
	id<NSObject> _awake;
	dispatch_source_t _asked;
	BOOL _ending;
}

static OSStatus Sound(void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 frames, AudioBufferList *data) {
	potoo_engine_audio((int16_t *)data->mBuffers[0].mData, (int32_t)frames, 48000);
	return noErr;
}

static void Event(void *context, int32_t event, int64_t value, const char *text) {
	GameApp *app = (__bridge GameApp *)context;
	if (event == POTOO_EVENT_FRAME && value == 1) {
		Say("first frame");
	} else if (event == POTOO_EVENT_FAILED) {
		printf("failed: %s\n", text ? text : "");
		fflush(stdout);
		OnMain(^{
			app.status = 1;
			[NSApp terminate:nil];
		});
	} else if (event == POTOO_EVENT_QUIT) {
		OnMain(^{ [NSApp terminate:nil]; });
	}
}

- (instancetype)initWithConfig:(NSString *)config {
	if (self = [super init]) {
		_config = config;
		id options = [NSJSONSerialization JSONObjectWithData:[config dataUsingEncoding:NSUTF8StringEncoding] options:0 error:nil];
		_options = [options isKindOfClass:NSDictionary.class] ? options : @{};
	}
	return self;
}

// Takes the name and picture the game has for itself.
- (void)introduce {
	NSString *game = _options[@"game"];
	if (![game isKindOfClass:NSString.class]) {
		return;
	}
	NSURL *art = [[NSURL fileURLWithPath:NSTemporaryDirectory()] URLByAppendingPathComponent:NSUUID.UUID.UUIDString isDirectory:YES];
	[NSFileManager.defaultManager createDirectoryAtURL:art withIntermediateDirectories:YES attributes:nil error:nil];
	NSMutableData *text = [NSMutableData dataWithLength:64 * 1024];
	const int32_t length = potoo_engine_read(game.fileSystemRepresentation, art.fileSystemRepresentation, (char *)text.mutableBytes, (int32_t)text.length);
	if (length > 0 && length < (int32_t)text.length) {
		text.length = length;
		NSDictionary *read = [NSJSONSerialization JSONObjectWithData:text options:0 error:nil];
		NSString *title = [read isKindOfClass:NSDictionary.class] ? read[@"TITLE"] : nil;
		if ([title isKindOfClass:NSString.class] && title.length > 0) {
			_window.title = title;
		}
	}
	if (NSData *icon = [NSData dataWithContentsOfURL:[art URLByAppendingPathComponent:@"icon.png"]]) {
		if (NSImage *picture = [[NSImage alloc] initWithData:icon]) {
			NSApp.applicationIconImage = picture;
		}
	}
	[NSFileManager.defaultManager removeItemAtURL:art error:nil];
}

- (NSMenu *)menu:(NSMenu *)bar title:(NSString *)title {
	NSMenuItem *item = [bar addItemWithTitle:title action:nil keyEquivalent:@""];
	item.submenu = [[NSMenu alloc] initWithTitle:title];
	return item.submenu;
}

- (void)makeMenu {
	NSMenu *bar = [[NSMenu alloc] init];
	NSMenu *app = [self menu:bar title:@"PPSSPP"];
	[app addItemWithTitle:NSLocalizedString(@"Hide", nil) action:@selector(hide:) keyEquivalent:@"h"];
	[app addItemWithTitle:NSLocalizedString(@"Hide Others", nil) action:@selector(hideOtherApplications:) keyEquivalent:@"h"]
		.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
	[app addItemWithTitle:NSLocalizedString(@"Show All", nil) action:@selector(unhideAllApplications:) keyEquivalent:@""];
	[app addItem:NSMenuItem.separatorItem];
	[app addItemWithTitle:NSLocalizedString(@"Quit", nil) action:@selector(terminate:) keyEquivalent:@"q"];
	NSMenu *view = [self menu:bar title:NSLocalizedString(@"View", nil)];
	[view addItemWithTitle:NSLocalizedString(@"Full Screen", nil) action:@selector(toggleFullScreen:) keyEquivalent:@"f"]
		.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
	NSMenu *window = [self menu:bar title:NSLocalizedString(@"Window", nil)];
	[window addItemWithTitle:NSLocalizedString(@"Minimize", nil) action:@selector(performMiniaturize:) keyEquivalent:@"m"];
	NSApp.mainMenu = bar;
	NSApp.windowsMenu = window;
}

- (void)makeWindow {
	const NSSize visible = NSScreen.mainScreen.visibleFrame.size;
	const int times = MAX(1, MIN(3, (int)MIN(visible.width / 480, (visible.height - 40) / 272)));
	const NSRect frame = NSMakeRect(0, 0, 480 * times, 272 * times);
	_window = [[NSWindow alloc] initWithContentRect:frame
		styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
		backing:NSBackingStoreBuffered defer:NO];
	_window.releasedWhenClosed = NO;
	_window.title = @"PSP";
	_window.contentAspectRatio = NSMakeSize(480, 272);
	_window.contentMinSize = NSMakeSize(480, 272);
	_window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
	_window.backgroundColor = NSColor.blackColor;
	_window.delegate = self;
	_view = [[GameView alloc] initWithFrame:frame];
	_view.input = _input;
	_window.contentView = _view;
	[_window makeFirstResponder:_view];
	[_window center];
	[_view tellSize];
}

- (void)startSound {
	const AudioComponentDescription wanted = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
	AudioComponent output = AudioComponentFindNext(nullptr, &wanted);
	if (!output || AudioComponentInstanceNew(output, &_audio) != noErr) {
		return;
	}
	AudioStreamBasicDescription format = {};
	format.mSampleRate = 48000;
	format.mFormatID = kAudioFormatLinearPCM;
	format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
	format.mFramesPerPacket = 1;
	format.mChannelsPerFrame = 2;
	format.mBitsPerChannel = 16;
	format.mBytesPerFrame = format.mBytesPerPacket = 4;
	const AURenderCallbackStruct callback = {Sound, nullptr};
	AudioUnitSetProperty(_audio, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof(format));
	AudioUnitSetProperty(_audio, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof(callback));
	if (AudioUnitInitialize(_audio) == noErr) {
		AudioOutputUnitStart(_audio);
	}
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
	_input = [[GameInput alloc] init];
	[self makeMenu];
	[self makeWindow];
	[_input start];
	[self introduce];
	signal(SIGTERM, SIG_IGN);
	_asked = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
	dispatch_source_set_event_handler(_asked, ^{ OnMain(^{ [NSApp terminate:nil]; }); });
	dispatch_resume(_asked);
	_awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled reason:@"playing"];

	potoo_engine_set_layer((__bridge void *)_view.metal);
	id room = _options[@"lan"];
	if (room == NSNull.null) {
		room = nil;
	}
	if (room && !([room isKindOfClass:NSString.class] && JoinRoom([room fileSystemRepresentation]))) {
		Say("failed: the room can't be reached");
		Say("ended");
		exit(1);
	}
	if (!potoo_engine_start(_config.UTF8String, Event, (__bridge void *)self)) {
		Say("failed: the configuration can't be used");
		Say("ended");
		exit(2);
	}
	if (room) {
		PotooLanListen({potoo_engine_lan_datagram, potoo_engine_lan_accept, potoo_engine_lan_receive, potoo_engine_lan_closed, potoo_engine_lan_stop});
	}
	if (![_options[@"sound"] isEqual:@NO]) {
		[self startSound];
	}
	[_window makeKeyAndOrderFront:nil];
	[NSApp activate];
	if ([_options[@"fullScreen"] isEqual:@YES]) {
		[_window toggleFullScreen:nil];
	}
}

- (void)windowDidResignKey:(NSNotification *)note {
	[_input releaseKeys];
}

// The engine draws into the window until it has ended.
- (BOOL)windowShouldClose:(NSWindow *)window {
	[NSApp terminate:nil];
	return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
	if (_ending) {
		return NSTerminateLater;
	}
	_ending = YES;
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		PotooLanLeave();
		potoo_engine_end();
		OnMain(^{
			if (self->_audio) {
				AudioOutputUnitStop(self->_audio);
			}
			Say("ended");
			exit(self.status);
		});
	});
	return NSTerminateLater;
}

- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app {
	return NO;
}

@end

int main(int argc, const char **argv) {
	@autoreleasepool {
		NSString *config = argc == 2 ? [NSString stringWithContentsOfFile:@(argv[1]) encoding:NSUTF8StringEncoding error:nil] : nil;
		if (!config) {
			fprintf(stderr, "PPSSPP <config.json>\n");
			return 2;
		}
		static GameApp *delegate;
		delegate = [[GameApp alloc] initWithConfig:config];
		[NSApplication sharedApplication];
		NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
		NSApp.delegate = delegate;
		[NSApp run];
	}
	return 0;
}
