/*
 * t150menu.m - the menu bar item and the graphical installer.
 *
 * This is deliberately thin. Every decision that can go wrong, which file is
 * CrossOver's builtin and which is the placeholder beside it, what to verify
 * after copying, what to keep a copy of, lives in install.sh, and install.sh
 * is checked against a synthetic CrossOver tree on every build machine. This
 * file lists bottles, runs that script, and shows what it said. Reimplementing
 * the install here would move the dangerous part somewhere nothing tests.
 *
 * The same rule applies to the daemon. This does not speak the daemon's
 * protocol to ask how it is doing: crossover-wheeld serves one client at a time
 * and a second connection can displace the first, so a status display that
 * connected would throw a game off the wheel mid race. It owns the daemon as a
 * child process instead and reads its -v output, which says more than the
 * protocol would have.
 *
 * The app bundle carries install.sh, the binaries, the man pages and the
 * proxy DLL in Resources, so it is self contained: install.sh resolves
 * everything relative to itself and needs no argument to find them.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#import <Cocoa/Cocoa.h>
#import <CommonCrypto/CommonDigest.h>

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "mac/bootswitch.h"
#include "t150/g29.h"
#include "t150/g923.h"
#include "t150/t150.h"

/*
 * The automatic update check, see autoUpdate: the default it keeps, how long
 * an answer is good for, and how often the timer asks whether that has passed.
 */
#define AUTO_UPDATE_KEY		@"checkUpdatesAutomatically"
#define UPDATE_DAY_SECS		(24.0 * 60.0 * 60.0)
#define UPDATE_POLL_SECS	(60.0 * 60.0)

/* How long after a game lets go before a restart it owed is made. */
#define OWED_RESTART_SECS	5.0
/* And the login job's arguments it is owed against, kept across a quit. */
#define OWED_ARGS_KEY		@"owedLoginArgs"
#define OWED_KEY		@"loginRestartOwed"

#define AGENT_LABEL	@"it.allard.crossover-wheeld"

/*
 * The daemon's login item before it was renamed from t150d, read only to move
 * it to AGENT_LABEL and to boot out a job still loaded under it. See
 * migrateRenamedAgent.
 */
#define OLD_AGENT_LABEL	@"it.allard.t150d"

/* What the daemon's login item says of its work to launchd: see writeAgent. */
#define AGENT_PROCESS_TYPE	@"Interactive"

/*
 * The application's own login item, beside the daemon's.
 *
 * Two jobs rather than one, because they run two different programs. The
 * daemon's is the one that has to be there for a game; this one is the menu
 * bar item, and without it a login starts a daemon nobody can see, stop,
 * read the log of, or change the rotation on. This is an accessory
 * application whose only surface is that icon.
 */
#define MENU_LABEL	@"it.allard.t150menu"

/*
 * How large the login agent's log may get before this empties it. Four
 * megabytes is many hours of driving at the one line a second the effect
 * parameters cost, and small enough that nothing anybody sends by mail is
 * unwieldy. See readAgentLog.
 */
#define AGENT_LOG_MAX	(4 * 1024 * 1024)

/*
 * How long a replacement daemon has to run before the one restart allowance is
 * given back. Long enough that a daemon failing at startup cannot spend it
 * over and over, short enough that two unrelated deaths in one session are
 * each recovered from.
 */
#define HEALTHY_SECS	60.0

/*
 * How much of the log is kept, both in the buffer Copy the log reads and in
 * the setup window's own view. The oldest goes when the first is passed, back
 * to the second.
 */
#define LOG_MAX		400000
#define LOG_KEEP	200000

/* The version an update is putting in place. See tellFailedUpdate. */
#define UPDATING_KEY	@"updatingTo"

/*
 * Which of the wheel's identities is on the bus.
 *
 * More answers than the two booleans this used to keep, because those two
 * could not say the PS4 one. A wheel whose selector is in the PS4 position
 * is plugged in and rigid and is at neither id this drives, so both booleans
 * read false and the menu reported that no wheel was found, which is the one
 * sentence that stops somebody looking at the switch on the base.
 *
 * Ordered by how usable the wheel is, so the first that matches wins.
 */
typedef enum {
	WHEEL_NONE = 0,	/* nothing of ours on the bus */
	WHEEL_PS4,	/* plugged in, selector in the wrong position */
	WHEEL_OTHER,	/* at the boot id, and no T150 */
	WHEEL_BOOT,	/* switched, not back at its own id yet */
	WHEEL_READY	/* at a firmware id the daemon drives */
} wheel_state;

/*
 * The wheels the daemon drives, in the order it prefers them: where each is
 * driven, where it comes up before it has been switched, and the widest
 * rotation it takes. A boot id of 0 is one this application does not report:
 * see wheelState.
 */
struct known_wheel {
	unsigned int	vid;
	unsigned int	pid;
	unsigned int	boot_pid;
	int		widest;
};

static const struct known_wheel known_wheels[] = {
	{ T150_VID, T150_PID_FIRMWARE, T150_PID_BOOT, (int)T150_RANGE_MAX },
	{ G923_VID, G923_PID, G923_PID_PS, (int)G923_RANGE_MAX },
	{ G29_VID, G29_PID, 0, (int)G29_RANGE_MAX },
};
#define NKNOWN	(sizeof(known_wheels) / sizeof(known_wheels[0]))

/* The settings the proxy reads for itself, by their place in proxySettings. */
enum { PROXY_PEDALS, PROXY_BRAKE };

@interface T150Menu : NSObject <NSApplicationDelegate, NSWindowDelegate,
    NSMenuDelegate>
@property (strong) NSStatusItem *item;
@property (strong) NSTask *daemon;
@property (strong) NSArray *daemonArgs;
@property (strong) NSWindow *setup;
@property (strong) NSPopUpButton *bottles;
@property (strong) NSButton *install;
@property (strong) NSButton *hidraw;
@property (strong) NSTextField *hidrawNote;
@property (strong) NSTextView *out;
@property (strong) NSMutableString *logBuf;
@property (strong) NSMenuItem *statusLine;
@property (strong) NSMenuItem *runItem;
@property (strong) NSMenuItem *loginItem;
@property (strong) NSMenuItem *autoUpdateItem;
/* The version to offer, or nil when there is none: see noteAnswer. */
@property (copy) NSString *offeredVersion;
/* And the row that offers it, and says what a download is up to. */
@property (strong) NSMenuItem *updateItem;
@property (strong) NSMenuItem *checkItem;
/* Asks hourly whether an automatic check is due. */
@property (strong) NSTimer *updateTimer;
/* When a check was last answered, or 0 while an automatic one is not. */
@property (assign) double lastAnswer;
/*
 * A setting changed while a game held the wheel, which the daemon takes only
 * when it is restarted, and that waits for the game to let go.
 */
@property (assign) BOOL restartOwed;
/*
 * And what the login daemon's log last said about it: a daemon from 0.4.5
 * reloads and says so there but writes no third endpoint line, so the log
 * is asked too. Cleared by the next daemon's start in the log.
 */
@property (assign) BOOL logSaysReloads;
/*
 * And whether the last to start found the endpoint taken, which a login daemon
 * does for as long as one started by hand is there.
 */
@property (assign) BOOL logSaysTaken;
/*
 * An update is being downloaded or put in place, from "Update now" until it
 * quits this application or fails. No other update dialog is shown meanwhile,
 * and no install into a bottle starts: see showUpdate for the other way round.
 */
@property (assign) BOOL downloading;
/*
 * And what the login job was running with when the first such setting was
 * picked. The plist is rewritten at the pick, so by the time the game lets
 * go it no longer says what the running job was started with, and comparing
 * against it found nothing to restart.
 */
@property (copy) NSArray *owedLoginArgs;
/* When the owed restart is made: rearmed by each game that lets go. */
@property (strong) NSTimer *owedTimer;
/*
 * The login daemon was another release than this application when it started,
 * so it is owed a restart as well: see loginDaemonOutdated.
 */
@property (assign) BOOL daemonOld;
/*
 * How many waits for a task are under way. NSTask's wait runs the run loop,
 * so a timer can fire inside one, and a restart started there would act on a
 * daemon that is already being stopped or started.
 */
@property (assign) unsigned int waiting;
@property (strong) NSMenuItem *rotationItem;
@property (strong) NSTimer *watch;
@property (assign) BOOL clientConnected;
@property (assign) wheel_state wheel;
/* The wheel the daemon last said it opened, or NULL: see noteDaemonLine. */
@property (assign) const struct known_wheel *heldWheel;
/*
 * Or that it found one and could not open it, which it goes on trying. Asked
 * through cannotOpen, since a daemon that died has not said that it stopped.
 */
@property (assign) BOOL wheelRefused;
/* What is at the T-series boot id is another model: see leaveBootMode. */
@property (assign) BOOL otherModel;
/*
 * Whether the daemon that just ended was meant to end. Everything that stops
 * it on purpose clears this first, so the termination handler can tell a stop
 * from a death: a death is the case where the wheel is left holding whatever
 * force it was last given, and nothing but a new daemon takes that off it.
 */
@property (assign) BOOL daemonWanted;
/*
 * One restart, so a daemon that cannot stay up does not become a loop. Given
 * back once a replacement has run for HEALTHY_SECS without dying, because a
 * daemon that died this morning is not a reason to leave a wheel pulling this
 * afternoon.
 */
@property (assign) BOOL daemonRestarted;
@property (strong) NSTimer *healthy;
/* How far into the login agent's log file we have read. See readAgentLog. */
@property (assign) unsigned long long agentLogAt;
@property (copy) NSString *agentLogReading;	/* the file agentLogAt is in */
/* Whether a daemon that is not our child was there at the last look. */
@property (assign) BOOL wasElsewhere;
/* Bottles the install has to run in again. See checkBottles. */
@property (strong) NSArray<NSString *> *staleBottles;
@property (strong) NSMenuItem *proxyItem;
/*
 * The bottles the next press of the install button must cover, when the menu
 * named them. Empty is the plain install, which is the one the list is
 * showing. See updateProxy and syncSetupMode.
 */
@property (strong) NSArray<NSString *> *pendingBottles;
/* The setup window's two top lines, which say which job this window is. */
@property (strong) NSTextField *headline;
@property (strong) NSTextField *subhead;
/*
 * Whether the installer is running, which outlives the window it was started
 * from: closing that window and opening it again builds a new button, and a
 * button built while a run is in flight must not come up ready to start a
 * second one. See syncSetupMode.
 */
@property (assign) BOOL installing;
@end

@implementation T150Menu

/* Everything the bundle carries lives beside install.sh. */
- (NSString *)resource:(NSString *)name
{
	return [[[NSBundle mainBundle] resourcePath]
	    stringByAppendingPathComponent:name];
}

/*
 * Where CrossOver keeps its bottles. Its settings can move them, since version
 * 24, and BottleDir is the preference CodeWeavers gives for that. install.sh
 * looks in the same place, and is told all the same.
 */
- (NSString *)bottleRoot
{
	NSString *moved = [[[NSUserDefaults alloc]
	    initWithSuiteName:@"com.codeweavers.CrossOver"]
	    stringForKey:@"BottleDir"];

	if (moved.length > 0)
		return moved.stringByExpandingTildeInPath;

	return [NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Application Support/CrossOver/Bottles"];
}

/*
 * The daemon this runs, which is always the one inside this bundle.
 *
 * Not a copy installed somewhere on the PATH, deliberately. This application
 * ships the daemon it was built against, so running that one means the two
 * always match and there is no version of this that depends on a separate
 * install having happened. It is also why the menu never installs command
 * line tools: nothing here needs them.
 */
- (NSString *)daemonPath
{
	return [self resource:@"crossover-wheeld"];
}

/*
 * Where crossover-wheeld publishes its port, and takes its single instance
 * lock. Still t150ffb, so a proxy installed before the daemon was renamed
 * finds it.
 */
- (NSString *)endpointPath
{
	return [NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Application Support/t150ffb/endpoint"];
}

/*
 * Whether a daemon that is not our child is already running.
 *
 * "Start at login" and this menu are two different ways to get one, and until
 * the daemon took a lock they could not see each other: the menu said the
 * daemon was stopped while one was driving a game, offered to start it, and
 * starting it took the wheel away from that game. The daemon holds a lock on
 * the endpoint for its whole life, so asking who holds it is the only answer
 * that cannot race, and F_GETLK asks without taking it.
 */
- (BOOL)daemonElsewhere
{
	NSString *lock = [[self endpointPath] stringByAppendingString:@".lock"];
	struct flock fl;
	int fd;
	BOOL held = NO;

	if (self.daemon != nil && self.daemon.isRunning)
		return NO;

	if ((fd = open(lock.fileSystemRepresentation, O_RDONLY)) == -1)
		return NO;

	memset(&fl, 0, sizeof(fl));
	fl.l_type = F_WRLCK;
	fl.l_whence = SEEK_SET;
	if (fcntl(fd, F_GETLK, &fl) == 0 && fl.l_type != F_UNLCK)
		held = YES;
	(void)close(fd);

	return held;
}

/*
 * Whether the daemon that is there is one this application had no part in,
 * which is any but its own child and the login item's.
 */
- (BOOL)daemonForeign
{
	return [self daemonElsewhere] &&
	    (![self loginEnabled] || self.logSaysTaken);
}

/* Whether the daemon there is last said it could not open the wheel. */
- (BOOL)cannotOpen
{
	return self.wheelRefused && ![self daemonForeign];
}

/*
 * A bottle is a directory with a cxbottle.conf in it, which is the same test
 * install.sh makes. Anything else in that folder is not a bottle.
 */
- (NSArray<NSString *> *)findBottles
{
	NSFileManager *fm = [NSFileManager defaultManager];
	NSMutableArray *found = [NSMutableArray array];
	NSString *root = [self bottleRoot];

	for (NSString *name in [[fm contentsOfDirectoryAtPath:root error:NULL]
	    sortedArrayUsingSelector:@selector(localizedCaseInsensitiveCompare:)]) {
		NSString *conf = [[root stringByAppendingPathComponent:name]
		    stringByAppendingPathComponent:@"cxbottle.conf"];

		if ([fm fileExistsAtPath:conf])
			[found addObject:name];
	}

	return found;
}

/*
 * Which bottles hold a proxy that is not the one in this bundle, or this
 * bundle's proxy without every line install.sh writes in their cxbottle.conf.
 *
 * The two halves of this stack ship together and only one of them is ever
 * updated. "Check for updates" replaces the application, and update.sh moves a
 * bundle and nothing else, so somebody who takes an in-app update runs the new
 * daemon against whatever proxy was copied into their bottle the day they first
 * pressed Install. The proxy changed in 0.2.1 and again in 0.2.2, and nothing
 * anywhere said so.
 *
 * No record is needed to find them, because the bottle is the record.
 * install.sh copies the file from Resources verbatim, so a bottle whose
 * dinput8.dll carries the marker but does not match the bundle's byte for byte
 * is one this application installed into and has since outgrown. A dinput8
 * that is not ours is somebody else's business and is left alone, tested the
 * way install.sh tests it.
 *
 * The proxy alone is not the whole install. SDL_JOYSTICK_MFI joined the
 * bottle's environment with no change to the proxy, so a bottle installed
 * before it holds this bundle's proxy byte for byte and would never have been
 * offered the line. See bottleEnvCurrent.
 */
- (NSArray<NSString *> *)bottlesToUpdate
{
	NSData *mine = [NSData dataWithContentsOfFile:
	    [self resource:@"t150-dinput8.dll"]];
	NSData *marker = [@"T150_ENDPOINT"
	    dataUsingEncoding:NSASCIIStringEncoding];
	NSMutableArray *old = [NSMutableArray array];
	NSString *root = [self bottleRoot];

	if (mine == nil || mine.length == 0)
		return old;

	for (NSString *name in [self findBottles]) {
		NSString *dll = [[root stringByAppendingPathComponent:name]
		    stringByAppendingPathComponent:
		    @"drive_c/windows/system32/dinput8.dll"];
		NSData *there = [NSData dataWithContentsOfFile:dll];

		if (there == nil)
			continue;
		/*
		 * Both halves of install.sh's is_our_proxy, and it says why
		 * both matter: this repository's own README names
		 * T150_ENDPOINT, so the marker alone says yes to a text file.
		 * A dinput8 that is not a PE at all is not ours to offer to
		 * replace, whatever it has inside it.
		 */
		if (there.length < 2 || memcmp(there.bytes, "MZ", 2) != 0)
			continue;
		if ([there rangeOfData:marker options:0
		    range:NSMakeRange(0, there.length)].location == NSNotFound)
			continue;
		if (![there isEqualToData:mine] || ![self bottleEnvCurrent:
		    [root stringByAppendingPathComponent:name]])
			[old addObject:name];
	}

	return old;
}

/*
 * Whether a bottle's cxbottle.conf already holds every variable install.sh
 * writes there. The names are install.sh's BOTTLE_ENV and have to be kept in
 * step with it.
 *
 * Each line is compared with its blanks and quotes taken out. That accepts
 * every line install.sh's env_already_zero accepts, and a few odd ones it does
 * not, which is the safe way round: a bottle passed here by mistake is not
 * offered an update, while one failed by mistake would be offered it for ever,
 * because install.sh would find nothing to add. A file that cannot be read as
 * text is left alone for the same reason.
 */
- (BOOL)bottleEnvCurrent:(NSString *)bottle
{
	NSData *d = [NSData dataWithContentsOfFile:
	    [bottle stringByAppendingPathComponent:@"cxbottle.conf"]];
	NSCharacterSet *blank = [NSCharacterSet
	    characterSetWithCharactersInString:@" \t\r\f\v\""];
	NSMutableArray<NSString *> *lines = [NSMutableArray array];
	NSString *conf;

	if (d == nil)
		return YES;
	conf = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding];
	if (conf == nil)
		return YES;

	for (NSString *l in [conf componentsSeparatedByString:@"\n"])
		[lines addObject:[[l componentsSeparatedByCharactersInSet:blank]
		    componentsJoinedByString:@""]];

	return [lines containsObject:@"SDL_JOYSTICK_HIDAPI=0"] &&
	    [lines containsObject:@"SDL_JOYSTICK_MFI=0"];
}

/*
 * Asked when the menu opens rather than on the timer, because it reads every
 * file it compares whole and the answer only has to be right at the moment
 * somebody is looking at it.
 */
- (void)checkBottles
{
	self.staleBottles = [self bottlesToUpdate];
}

/*
 * Show the first of the bottles the menu named. Only what the list has to be
 * showing while it is disabled: the run covers all of them, and syncSetupMode
 * is what names them where the reader can see them.
 */
- (void)selectPendingBottle
{
	NSString *first = self.pendingBottles.firstObject;

	if (first == nil)
		return;
	if ([self.bottles indexOfItemWithTitle:first] >= 0)
		[self.bottles selectItemWithTitle:first];
}

/*
 * Offer the install the person already knows, on the bottles that need it,
 * rather than a second path into the same script. All of them, because the
 * row names all of them: updating the first and leaving the row there naming
 * the next is the same complaint the row was written to answer. Everything
 * the install itself decides stays in install.sh.
 */
- (void)updateProxy:(id)sender
{
	(void)sender;

	self.pendingBottles = [self.staleBottles copy];
	[self showSetup];
}

#pragma mark - the menu

- (void)applicationDidFinishLaunching:(NSNotification *)n
{
	/*
	 * Before any daemon can start, ours or a login one launchd brings
	 * back, so the settings it reads with -c are the ones in this menu.
	 */
	(void)[self writeSettings];

	(void)n;

	/* Accessory: a menu bar item with no Dock icon and no main window. */
	[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

	self.item = [[NSStatusBar systemStatusBar]
	    statusItemWithLength:NSVariableStatusItemLength];

	NSMenu *m = [[NSMenu alloc] init];

	/*
	 * Enable items ourselves. Cocoa's automatic enabling asks the target
	 * whether it responds to the action, which is always yes here, so it
	 * would override the items whose enabled state carries meaning: the
	 * daemon row, greyed when the daemon running is not ours to stop, and
	 * the two that check for updates, greyed while one is downloading.
	 */
	m.autoenablesItems = NO;

	self.statusLine = [[NSMenuItem alloc] initWithTitle:@"" action:NULL
	    keyEquivalent:@""];
	self.statusLine.enabled = NO;
	[m addItem:self.statusLine];
	[m addItem:[NSMenuItem separatorItem]];

	self.runItem = [[NSMenuItem alloc] initWithTitle:@"Start the daemon"
	    action:@selector(toggleDaemon:) keyEquivalent:@""];
	self.runItem.target = self;
	[m addItem:self.runItem];

	self.loginItem = [[NSMenuItem alloc] initWithTitle:@"Start at login"
	    action:@selector(toggleLogin:) keyEquivalent:@""];
	self.loginItem.target = self;
	[m addItem:self.loginItem];

	[m addItem:[NSMenuItem separatorItem]];

	/*
	 * The two things the wheel itself keeps, which no game can ask for as
	 * wanted. DirectInput has no property for the rotation and only turns
	 * the spring on or off, so on Windows they live in the vendor's
	 * control panel and here they live in this menu.
	 */
	self.rotationItem = [[NSMenuItem alloc] initWithTitle:@"Rotation"
	    action:NULL keyEquivalent:@""];
	self.rotationItem.submenu = [self buildRotationMenu];
	[m addItem:self.rotationItem];

	NSMenuItem *ac = [[NSMenuItem alloc] initWithTitle:@"Centring spring"
	    action:NULL keyEquivalent:@""];
	ac.submenu = [self buildAutocentreMenu];
	[m addItem:ac];

	/*
	 * And two the daemon keeps rather than the wheel, which Logitech's
	 * software has: the overall strength, and how the rev lights fill.
	 */
	NSMenuItem *st = [[NSMenuItem alloc] initWithTitle:@"Strength"
	    action:NULL keyEquivalent:@""];
	st.submenu = [self buildStrengthMenu];
	[m addItem:st];

	NSMenuItem *fx = [[NSMenuItem alloc] initWithTitle:@"Effect strengths"
	    action:NULL keyEquivalent:@""];
	fx.submenu = [self buildFxMenu];
	[m addItem:fx];

	NSMenuItem *pd = [[NSMenuItem alloc] initWithTitle:@"Pedals"
	    action:NULL keyEquivalent:@""];
	pd.submenu = [self buildProxyMenu:PROXY_PEDALS];
	[m addItem:pd];

	NSMenuItem *bk = [[NSMenuItem alloc] initWithTitle:@"Brake"
	    action:NULL keyEquivalent:@""];
	bk.submenu = [self buildProxyMenu:PROXY_BRAKE];
	[m addItem:bk];

	NSMenuItem *rl = [[NSMenuItem alloc] initWithTitle:@"Rev lights"
	    action:NULL keyEquivalent:@""];
	rl.submenu = [self buildRevLightsMenu];
	[m addItem:rl];

	[m addItem:[NSMenuItem separatorItem]];

	/* The same as "Check for updates", so it offers what is newest now. */
	self.updateItem = [[NSMenuItem alloc] initWithTitle:@""
	    action:@selector(checkForUpdates:) keyEquivalent:@""];
	self.updateItem.target = self;
	self.updateItem.hidden = YES;
	[m addItem:self.updateItem];

	self.proxyItem = [[NSMenuItem alloc] initWithTitle:@""
	    action:@selector(updateProxy:) keyEquivalent:@""];
	self.proxyItem.target = self;
	self.proxyItem.hidden = YES;
	[m addItem:self.proxyItem];

	NSMenuItem *s = [[NSMenuItem alloc] initWithTitle:
	    @"Install into a bottle…"
	    action:@selector(openSetup:) keyEquivalent:@""];
	s.target = self;
	[m addItem:s];

	NSMenuItem *lg = [[NSMenuItem alloc] initWithTitle:@"Copy the log"
	    action:@selector(copyLog:) keyEquivalent:@""];
	lg.target = self;
	[m addItem:lg];

	self.checkItem = [[NSMenuItem alloc]
	    initWithTitle:@"Check for updates…"
	    action:@selector(checkForUpdates:) keyEquivalent:@""];
	self.checkItem.target = self;
	[m addItem:self.checkItem];

	self.autoUpdateItem = [[NSMenuItem alloc]
	    initWithTitle:@"Check for updates automatically"
	    action:@selector(toggleAutoUpdate:) keyEquivalent:@""];
	self.autoUpdateItem.target = self;
	[m addItem:self.autoUpdateItem];

	NSMenuItem *q = [[NSMenuItem alloc] initWithTitle:@"Quit"
	    action:@selector(quit:) keyEquivalent:@"q"];
	q.target = self;
	[m addItem:q];

	m.delegate = self;
	self.item.menu = m;
	[self leaveBootMode];
	self.wheel = [self wheelState];
	[self refresh];

	/*
	 * Two seconds is slower than the daemon's own scan and fast enough
	 * that a wheel is out of boot mode long before somebody has launched
	 * a game. The block holds self weakly, because the timer holds the
	 * block and the run loop holds the timer.
	 */
	__weak __typeof__(self) weak = self;

	self.watch = [NSTimer scheduledTimerWithTimeInterval:2.0 repeats:YES
	    block:^(NSTimer *t) {
		(void)t;
		[weak watchWheel];
	}];
	/*
	 * And while a dialog is up, which is a mode of its own that a timer
	 * scheduled as above never fires in. One can be left open with nobody
	 * at the machine, and a wheel plugged in under it hours later would
	 * otherwise wait at its boot id until somebody answered. Nothing the
	 * watch does puts up a dialog of its own.
	 */
	[[NSRunLoop mainRunLoop] addTimer:self.watch
	    forMode:NSRunLoopCommonModes];

	/*
	 * Waking is one of the three things that put the wheel back into boot
	 * mode, and the only one the system will tell us about, so act on it
	 * rather than waiting up to a timer period. Somebody who wakes the
	 * machine and starts a game straight away is exactly who this is for.
	 *
	 * On NSWorkspace's own notification centre. Workspace notifications
	 * are not posted to the default one, and an observer registered there
	 * would simply never fire.
	 */
	[[[NSWorkspace sharedWorkspace] notificationCenter]
	    addObserverForName:NSWorkspaceDidWakeNotification object:nil
	    queue:[NSOperationQueue mainQueue]
	    usingBlock:^(NSNotification *note) {
		(void)note;
		[weak watchWheel];
	}];

	/*
	 * Nothing installed yet means the person just double clicked this to
	 * install, so show them the window rather than a menu bar icon they
	 * have to find.
	 *
	 * Deliberately not conditional on having found a bottle. It was, and
	 * that was the worst possible way round: a machine where the bottles
	 * could not be listed showed no window at all, so an installer that
	 * had just reported success was followed by nothing happening and no
	 * way to find out why. Not finding a bottle is exactly when somebody
	 * needs to be told something.
	 */
	if (![[NSUserDefaults standardUserDefaults] boolForKey:@"installedOnce"])
		[self openSetup:nil];

	/*
	 * An update stopped the daemon this application had running, see
	 * applyUpdate. Once only, and not over one that holds the endpoint
	 * already.
	 */
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];

	if ([ud boolForKey:@"daemonBeforeUpdate"]) {
		[ud removeObjectForKey:@"daemonBeforeUpdate"];
		if (![self daemonElsewhere])
			[self startDaemon];
	}
	[self afterDialogs:^{
		[weak tellFailedUpdate];
	}];

	/*
	 * Every launch, and quietly: it says nothing at all unless there is
	 * something newer than this. Then once a day for as long as it runs,
	 * since a menu bar item can run for weeks. See autoUpdateDue.
	 */
	if ([self autoUpdate])
		[self autoLookForUpdate];
	self.updateTimer = [NSTimer scheduledTimerWithTimeInterval:
	    UPDATE_POLL_SECS repeats:YES block:^(NSTimer *t) {
		(void)t;
		[weak autoUpdateDue];
	}];

	/*
	 * An argument list that changed between releases reaches nobody who
	 * already has the feature on until the plist itself is rewritten.
	 */
	[self migrateLoginAgent];
	[self resumeOwedRestart];

	/* And the daemon an update left running: see owedRestartDue. */
	self.daemonOld = [self loginDaemonOutdated];
	if (self.daemonOld)
		[self armOwedRestart:OWED_RESTART_SECS];
}

/*
 * Three states, one silhouette. The glyphs are template images, which is what
 * lets macOS tint them for a light or a dark menu bar without two sets: the
 * name ending in Template is the convention that asks for that, and setting
 * it explicitly costs nothing if the name ever changes.
 *
 * Falls back to text if the bundle has no icons, so a build without them is
 * still usable rather than invisible.
 *
 * An arrow beside it says that the menu has a new version to offer.
 */
- (void)showGlyph:(BOOL)running
{
	NSString *name;

	if (!running || self.wheel != WHEEL_READY || [self cannotOpen])
		name = @"t150-idleTemplate";
	else if (self.clientConnected)
		name = @"t150-activeTemplate";
	else
		name = @"t150-connectedTemplate";

	NSImage *img = [NSImage imageNamed:name];
	NSString *mark = [self updateOffered] ? @"↑" : @"";

	if (img == nil) {
		self.item.button.image = nil;
		self.item.button.imagePosition = NSNoImage;
		self.item.button.title = [NSString stringWithFormat:
		    @"%@ T150%@", running ? @"◉" : @"○", mark];
		return;
	}

	img.template = YES;
	self.item.button.title = mark;
	self.item.button.image = img;
	self.item.button.imagePosition = mark.length > 0 ? NSImageLeft :
	    NSImageOnly;
}

- (void)refresh
{
	BOOL mine = self.daemon != nil && self.daemon.isRunning;
	BOOL elsewhere = !mine && [self daemonElsewhere];
	BOOL running = mine || elsewhere;
	/*
	 * Four states, not two. A wheel still at the boot id is plugged in and
	 * unusable: that id names no model, so a game enumerating it there binds
	 * to a different device from the one it will see once the switch has
	 * happened, and every button mapped against the other one has to be done
	 * again. Saying "connected" then was saying it at the one moment it
	 * matters most that somebody waits a few seconds.
	 *
	 * And a wheel in the PS4 position says so, naming the switch and where
	 * to put it, because that is the whole fix and it is on the base of the
	 * wheel rather than anywhere this software can reach.
	 *
	 * Nor is one connected that the daemon was refused, by a program that
	 * keeps it to itself for example: a game started then has no force
	 * feedback.
	 */
	NSString *text;

	switch (self.wheel) {
	case WHEEL_READY:
		text = running && [self cannotOpen] ?
		    @"wheel found, but the daemon cannot open it" :
		    @"wheel connected";
		break;
	case WHEEL_BOOT:
		text = @"wheel starting up, not ready for a game";
		break;
	case WHEEL_OTHER:
		text = @"a Thrustmaster wheel this cannot drive";
		break;
	case WHEEL_PS4:
		text = @"wheel in the PS4 position: "
		    @"set its switch to PS3 and replug";
		break;
	case WHEEL_NONE:
	default:
		text = @"no wheel found";
		break;
	}

	[self showGlyph:running];

	/*
	 * The daemon of the login item is this application's as much as its
	 * own child is, and its log says whether a program is on it. One
	 * started by hand says neither.
	 */
	if ([self daemonForeign])
		self.statusLine.title = [NSString stringWithFormat:
		    @"%@ · daemon running, started elsewhere", text];
	else if (running && self.clientConnected && ![self cannotOpen])
		self.statusLine.title = [NSString stringWithFormat:
		    @"%@ · daemon running · a program has the wheel",
		    text];
	else if (running)
		self.statusLine.title = [NSString stringWithFormat:
		    @"%@ · daemon running", text];
	else
		self.statusLine.title = [NSString stringWithFormat:
		    @"%@ · daemon stopped", text];

	/*
	 * A daemon somebody else started is not ours to stop, and offering to
	 * start a second one is offering to take the wheel from whatever the
	 * first is driving. Say so rather than pretending either is possible.
	 */
	self.runItem.enabled = !elsewhere;
	self.runItem.title = elsewhere ? @"The daemon is already running"
	    : (running ? @"Stop the daemon" : @"Start the daemon");

	self.updateItem.hidden = !self.downloading && ![self updateOffered];
	self.updateItem.enabled = !self.downloading;
	self.checkItem.enabled = !self.downloading;
	/*
	 * An update cannot go in while a dialog is up, whether it has been
	 * downloaded yet or not (see afterDialogs), and that dialog can be
	 * behind another application's windows. So the row asks for it to be
	 * closed.
	 */
	if (self.downloading && NSApp.modalWindow != nil)
		self.updateItem.title =
		    @"Close this app's message window to update";
	else if (self.downloading)
		self.updateItem.title = @"Downloading an update…";
	else if ([self updateOffered])
		self.updateItem.title = [NSString stringWithFormat:
		    @"Version %@ is available…", self.offeredVersion];

	/*
	 * Only when there is one, because a row that is always there is a row
	 * nobody reads. The bottles are named: somebody with several needs to
	 * know which of them a game will still find the old install in.
	 */
	self.proxyItem.hidden = self.staleBottles.count == 0;
	if (self.staleBottles.count > 0)
		self.proxyItem.title = [NSString stringWithFormat:
		    @"Update the install in %@…",
		    [self.staleBottles componentsJoinedByString:@", "]];

	self.loginItem.state = [self loginEnabled] ? NSControlStateValueOn
	    : NSControlStateValueOff;
	self.autoUpdateItem.state = [self autoUpdate] ? NSControlStateValueOn
	    : NSControlStateValueOff;
}

/*
 * Sampled again here as well as on the watch timer, so a menu that is opened
 * between two ticks states what is true now. refresh itself runs on every
 * line the daemon prints, and asking IOKit once per log line would be a
 * registry walk per line for a status nobody is looking at.
 */
- (void)menuWillOpen:(NSMenu *)menu
{
	(void)menu;
	self.wheel = [self wheelState];
	self.rotationItem.submenu = [self buildRotationMenu];
	[self checkBottles];
	[self refresh];
}

/*
 * Take the wheel out of boot mode, if that is where it is.
 *
 * Every T-series wheel shares the boot identity 044f:b65d, whose product
 * string is "Thrustmaster FFB Wheel" and names no model, and only the mode
 * switch reveals the T150's own b677 (RESEARCH.md, the enumeration table). A
 * plug-in, a sleep and a wake all put it back there.
 *
 * That matters to a game and not only to this daemon. DirectInput builds a
 * device's identity out of the vendor and product ids, so a wheel enumerated
 * at b65d is a different device from the same wheel at b677: it comes up as
 * "Thrustmaster FFB Wheel" instead of the T150, and every button a person
 * mapped against the other one is against a device the game no longer sees.
 * A game started in the window before the switch therefore costs its owner
 * the whole controller configuration.
 *
 * The daemon does this too, on its own scan, but only while it is running.
 * This is the part that is always running, so it is the one that can close
 * the window. It is cheap: with the wheel in firmware mode there is nothing
 * at the boot id and this is one registry lookup. It refuses to switch a
 * T-series wheel that is not a T150, because the value means something else
 * entirely to a T300RS or a TMX. Such a wheel stays at the boot id for good, so
 * it is not one that is starting up.
 */
- (void)leaveBootMode
{
	uint8_t model = 0;

	/*
	 * What is there says which model it is, or that it is not there. A
	 * look it did not answer changes nothing.
	 */
	switch (t150_boot_switch(T150_VID, T150_PID_BOOT, T150_SWITCH_VALUE,
	    &model)) {
	case T150_BOOT_OTHER_MODEL:
		self.otherModel = YES;
		break;
	case T150_BOOT_SENT:
	case T150_BOOT_ABSENT:
		self.otherModel = NO;
		break;
	default:
		break;
	}
}

/*
 * Watch the bus rather than waiting to be asked.
 *
 * The wheel used to be looked for only at launch and when the menu was about
 * to open, so the icon stated something that had been true whenever it was
 * last sampled: a wheel unplugged mid session still read as connected until
 * somebody clicked. Worse, a wheel sitting in boot mode stayed there until
 * the daemon was started, which is the state a game must not enumerate it in.
 */
- (void)watchWheel
{
	wheel_state was = self.wheel;
	BOOL there = [self daemonElsewhere];
	BOOL changed = there != self.wasElsewhere;

	[self leaveBootMode];
	self.wheel = [self wheelState];

	/*
	 * A daemon of our own arrives through its pipe. One started at login
	 * has to be read from the file its agent writes, and here is the only
	 * clock this application has. Once more when it has gone, for what it
	 * said last, unless one of our own has its place by now and has said
	 * otherwise. That it came or went is seen here and nowhere else, so
	 * the icon went on showing a daemon that had stopped.
	 */
	self.wasElsewhere = there;
	if (there || (changed && self.daemon == nil))
		[self readAgentLog];

	if (self.wheel != was || changed)
		[self refresh];
}

/* Whether there is a device at vid and pid on the bus. */
- (BOOL)wheelAt:(unsigned int)vid product:(unsigned int)pid
{
	io_service_t s;

	if ((s = t150_usb_find(vid, pid)) == IO_OBJECT_NULL)
		return NO;
	IOObjectRelease(s);

	return YES;
}

/*
 * Where the wheel is, asked the same way the daemon asks: by vendor and
 * product id, through the IOKit helper t150boot and the daemon already share.
 * It needs no device open and no root.
 *
 * This used to run ioreg and look for a registry entry named T150, which was
 * a guess and was wrong. The menu said no wheel found while a game was being
 * driven by that very wheel, which is worse than saying nothing: it invites
 * somebody to go hunting for a fault that is not there.
 *
 * Six ids count, two for the T150 and the G923, the G29's native one, and
 * the T150's PS4 position, and the reason each does is different. Boot means
 * plugged in but not yet switched, which leaveBootMode puts right for a T150
 * on the next tick of the watch timer and the daemon does for the others on
 * its own scan. PS4 means the selector on a T150's base is in the position
 * nothing here drives, which no software can put right: it is a switch
 * somebody has to slide. Reporting that as an empty bus cost a fault report,
 * because a wheel in that position is rigid as well as unfindable and the two
 * together read as a broken wheel.
 *
 * In the order the daemon takes them, known_wheels, and it stops at the first
 * hit: a T150 ready or starting up, then a G923 the same, then a G29 ready,
 * then another model at the T150's boot id, and the PS4 position last, since
 * nothing drives a wheel at either. So a T150 in
 * the PS4 position beside a G923 that works says the G923 is connected, and a
 * T150 starting up beside one says starting up, because the daemon waits for
 * the T150 and takes it. Ahead of all of them is the wheel the daemon has
 * said it holds, while that one is on the bus: it keeps it until it goes,
 * whatever is plugged in beside it (noteDaemonLine). This application does
 * not switch a G923 in PlayStation mode itself, as it does a T150 in boot
 * mode: that switch is the daemon's, through IOHID, and is not repeated here.
 *
 * A G29 starting up is not reported. It comes up at the old Driving Force id,
 * which other Logitech wheels share, and only its release number says it is a
 * G29 (RESEARCH.md G15): the daemon reads that through IOHID, and this
 * application does not, so it says nothing of a wheel there rather than
 * guess. A G29 reads as no wheel until the daemon has switched it and it has
 * come back at its native id, and then as connected.
 */
- (wheel_state)wheelState
{
	BOOL ready;

	if ([self firstWheel:&ready] != NULL)
		return ready ? WHEEL_READY : WHEEL_BOOT;
	if (self.otherModel &&
	    [self wheelAt:T150_VID product:T150_PID_BOOT])
		return WHEEL_OTHER;
	if ([self wheelAt:T150_VID product:T150_PID_PS4])
		return WHEEL_PS4;

	return WHEEL_NONE;
}

/*
 * The wheel the daemon holds, while it runs and the wheel is on the bus, and
 * otherwise the first of known_wheels on the bus, at its own id or starting
 * up; which of the two in *ready when that is wanted, and NULL when there is
 * none. This is the wheel the status line describes and the one the two
 * settings below are sent to and offered for.
 */
- (const struct known_wheel *)firstWheel:(BOOL *)ready
{
	const struct known_wheel *h = self.heldWheel;
	size_t i;

	if (h != NULL && ((self.daemon != nil && self.daemon.isRunning) ||
	    [self daemonElsewhere]) && [self wheelAt:h->vid product:h->pid]) {
		if (ready != NULL)
			*ready = YES;
		return h;
	}

	for (i = 0; i < NKNOWN; i++) {
		const struct known_wheel *w = &known_wheels[i];

		if ([self wheelAt:w->vid product:w->pid]) {
			if (ready != NULL)
				*ready = YES;
			return w;
		}
		/* Nor does another model at that id stand in for a T150. */
		if (w->boot_pid != 0 &&
		    !(self.otherModel && w->boot_pid == T150_PID_BOOT) &&
		    [self wheelAt:w->vid product:w->boot_pid]) {
			if (ready != NULL)
				*ready = NO;
			return w;
		}
	}

	return NULL;
}

/* The entry of known_wheels driven at vid and pid, or NULL. */
- (const struct known_wheel *)knownWheelAt:(unsigned int)vid
    product:(unsigned int)pid
{
	size_t i;

	for (i = 0; i < NKNOWN; i++)
		if (known_wheels[i].vid == vid && known_wheels[i].pid == pid)
			return &known_wheels[i];

	return NULL;
}

#pragma mark - what the wheel keeps for itself

/*
 * Both of these are the wheel's own settings rather than anything a game
 * sends, so they are applied with crossover-wheelctl, which writes them
 * without taking the wheel from whatever is using it, and remembered so the
 * daemon can put them back after a replug. The wheel forgets both when it is
 * unplugged.
 */
static const int rotations[] = { 270, 360, 540, 720, 900, 1080 };

/* Named rather than numbered: 0 to 10000 means nothing to a person. */
static const int springs[] = { 0, 2500, 5000, 7500, 10000 };
static NSString * const springNames[] = { @"Off", @"Light", @"Medium",
    @"Firm", @"Full" };

/*
 * The wheel's default is its widest, which A49 measured: setting 1080
 * explicitly changed nothing, because that is where it powers up. So there is
 * no separate "leave it alone" to offer. A row that did nothing was worse
 * than none, since picking it moved the tick while the wheel stayed where it
 * was, and a wheel keeps a range until it is unplugged.
 */
- (int)storedRotation
{
	NSInteger v = [[NSUserDefaults standardUserDefaults]
	    integerForKey:@"rotation"];

	return v > 0 ? (int)v : T150_RANGE_MAX;
}

- (int)storedSpring
{
	return (int)[[NSUserDefaults standardUserDefaults]
	    integerForKey:@"autocentre"];
}

/*
 * The rows the wheel found takes, and every row when there is none. A G923
 * or a G29 turns no further than 900, so 1080 is not offered for one, and
 * the T150's 1080 a person picked before, or never changed, is shown as the
 * widest it does take: the daemon gives it that for -r 1080, and offering
 * 1080 to a wheel that cannot be there made every one of them refuse the
 * menu's own default. Built again each time the menu opens, since the
 * wheel may have changed.
 */
- (NSMenu *)buildRotationMenu
{
	NSMenu *sub = [[NSMenu alloc] init];
	const struct known_wheel *w = [self firstWheel:NULL];
	int widest = w != NULL ? w->widest : (int)T150_RANGE_MAX;
	int on = [self storedRotation];
	unsigned i;

	if (on > widest)
		on = widest;
	for (i = 0; i < sizeof(rotations) / sizeof(rotations[0]) &&
	    rotations[i] <= widest; i++) {
		NSString *title;

		if (rotations[i] == (int)T150_RANGE_MAX)
			title = [NSString stringWithFormat:
			    @"%d degrees, the wheel's own", rotations[i]];
		else if (rotations[i] == widest)
			title = [NSString stringWithFormat:
			    @"%d degrees, the widest it turns", rotations[i]];
		else
			title = [NSString stringWithFormat:@"%d degrees",
			    rotations[i]];

		NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:title
		    action:@selector(pickRotation:) keyEquivalent:@""];
		it.target = self;
		it.tag = rotations[i];
		it.state = rotations[i] == on ?
		    NSControlStateValueOn : NSControlStateValueOff;
		[sub addItem:it];
	}

	return sub;
}

- (NSMenu *)buildAutocentreMenu
{
	NSMenu *sub = [[NSMenu alloc] init];
	unsigned i;

	for (i = 0; i < sizeof(springs) / sizeof(springs[0]); i++) {
		NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:springNames[i]
		    action:@selector(pickSpring:) keyEquivalent:@""];
		it.target = self;
		it.tag = springs[i];
		it.state = [self storedSpring] == springs[i] ?
		    NSControlStateValueOn : NSControlStateValueOff;
		[sub addItem:it];
	}

	NSMenuItem *note = [[NSMenuItem alloc] initWithTitle:
	    @"For games that send no force feedback" action:NULL
	    keyEquivalent:@""];
	note.enabled = NO;
	[sub addItem:[NSMenuItem separatorItem]];
	[sub addItem:note];

	return sub;
}

/*
 * The overall strength, which scales whatever the game asks for, in the
 * daemon's 0 to 10000. Not below 30%: the point is to take the edge off a
 * strong wheel, and a game's own setting goes lower if wanted. Nothing stored
 * is full, as is 0, which is never stored.
 */
static const int strengths[] = { 10000, 9000, 8000, 7000, 6000, 5000, 4000,
    3000 };

- (int)storedStrength
{
	NSInteger v = [[NSUserDefaults standardUserDefaults]
	    integerForKey:@"strength"];

	return v > 0 && v <= 10000 ? (int)v : 10000;
}

/*
 * The strength of each family of effect, the daemon's -F, as Thrustmaster's
 * control panel groups them. Each row's tag is its family times FX_TAG plus
 * its value, so one action serves all four and a tick stays in its own
 * submenu.
 */
#define FX_TAG		100000
static NSString * const fxNames[] = { @"Constant force", @"Vibrations",
    @"Spring", @"Damper" };
static const int fxLevels[] = { 10000, 7500, 5000, 2500, 0 };

/* Nothing stored is full; 0 is a real choice, off. */
- (int)storedFx:(int)family
{
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
	NSString *k = [NSString stringWithFormat:@"fx%d", family];
	NSInteger v;

	if ([ud objectForKey:k] == nil)
		return 10000;
	v = [ud integerForKey:k];

	return v >= 0 && v <= 10000 ? (int)v : 10000;
}

- (NSMenu *)buildFxMenu
{
	NSMenu *sub = [[NSMenu alloc] init];
	unsigned f, i;

	for (f = 0; f < 4; f++) {
		NSMenuItem *fam = [[NSMenuItem alloc] initWithTitle:fxNames[f]
		    action:NULL keyEquivalent:@""];
		NSMenu *rows = [[NSMenu alloc] init];

		for (i = 0; i < sizeof(fxLevels) / sizeof(fxLevels[0]); i++) {
			NSString *t = fxLevels[i] == 0 ? @"Off" :
			    [NSString stringWithFormat:@"%d%%",
			    fxLevels[i] / 100];
			NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:t
			    action:@selector(pickFx:) keyEquivalent:@""];

			it.target = self;
			it.tag = (NSInteger)f * FX_TAG + fxLevels[i];
			it.state = [self storedFx:(int)f] == fxLevels[i] ?
			    NSControlStateValueOn : NSControlStateValueOff;
			[rows addItem:it];
		}
		fam.submenu = rows;
		[sub addItem:fam];
	}

	NSMenuItem *note = [[NSMenuItem alloc] initWithTitle:
	    @"Of what the game asks for; friction goes with the damper"
	    action:NULL keyEquivalent:@""];
	note.enabled = NO;
	[sub addItem:[NSMenuItem separatorItem]];
	[sub addItem:note];

	return sub;
}

- (void)pickFx:(NSMenuItem *)sender
{
	int family = (int)(sender.tag / FX_TAG);

	[[NSUserDefaults standardUserDefaults] setInteger:sender.tag % FX_TAG
	    forKey:[NSString stringWithFormat:@"fx%d", family]];
	[self daemonSettingsChanged];
	[self tick:sender.menu tag:sender.tag];
	[self refresh];
}

/*
 * What the proxy reads for itself, for every bottle at once. Each is a word in
 * a file beside the endpoint, where a bottle's proxy finds it, rather than in
 * each bottle's settings: this application writes nothing into a bottle but
 * the proxy. No file is the first row. A bottle that sets T150_PEDALS or
 * T150_BRAKE itself keeps its own. Read when a game creates the wheel, so a
 * change takes effect at the next game.
 *
 * Each row's tag is its setting times PROXY_TAG plus its place, as the effect
 * strengths' are.
 */
#define PROXY_TAG	100
#define PROXY_ROWS	5
static const struct {
	__unsafe_unretained NSString	*file;
	__unsafe_unretained NSString	*note;
	struct {
		__unsafe_unretained NSString	*word;
		__unsafe_unretained NSString	*title;
	} rows[PROXY_ROWS];
} proxySettings[] = {
	[PROXY_PEDALS] = { @"pedals",
	    @"For a game that gets them wrong; from the next game", {
		{ nil, @"As the wheel reports them" },
		{ @"windows", @"Windows layout" },
		{ @"swap", @"Swapped" },
		{ @"invert", @"Inverted" },
		{ @"full", @"Swapped and inverted" }
	} },
	[PROXY_BRAKE] = { @"brake",
	    @"Less to press for full braking; from the next game", {
		{ nil, @"As the wheel reports it" },
		{ @"90", @"Full at 90% of its travel" },
		{ @"80", @"Full at 80% of its travel" },
		{ @"70", @"Full at 70% of its travel" },
		{ @"60", @"Full at 60% of its travel" }
	} }
};

- (NSString *)proxySettingPath:(NSInteger)s
{
	return [[NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Application Support/t150ffb"]
	    stringByAppendingPathComponent:proxySettings[s].file];
}

- (NSInteger)storedProxySetting:(NSInteger)s
{
	NSData *d = [NSData dataWithContentsOfFile:[self proxySettingPath:s]];
	NSString *w;
	NSInteger i;

	if (d == nil)
		return 0;
	/*
	 * Its first line, as the proxy reads it: up to the first line end and
	 * nothing else trimmed, so a word the proxy would not take is not
	 * shown as taken.
	 */
	w = [[[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]
	    componentsSeparatedByCharactersInSet:
	    [NSCharacterSet newlineCharacterSet]] firstObject];
	for (i = 1; i < PROXY_ROWS && proxySettings[s].rows[i].word != nil; i++)
		if ([w isEqualToString:proxySettings[s].rows[i].word])
			return i;

	/* A word in no row, such as a percent between two of them. */
	return -1;
}

- (NSMenu *)buildProxyMenu:(NSInteger)s
{
	NSMenu *sub = [[NSMenu alloc] init];
	NSInteger on = [self storedProxySetting:s], i;

	for (i = 0; i < PROXY_ROWS && proxySettings[s].rows[i].title != nil;
	    i++) {
		NSMenuItem *it = [[NSMenuItem alloc]
		    initWithTitle:proxySettings[s].rows[i].title
		    action:@selector(pickProxySetting:) keyEquivalent:@""];

		it.target = self;
		it.tag = s * PROXY_TAG + i;
		it.state = i == on ? NSControlStateValueOn :
		    NSControlStateValueOff;
		[sub addItem:it];
	}

	NSMenuItem *note = [[NSMenuItem alloc]
	    initWithTitle:proxySettings[s].note action:NULL
	    keyEquivalent:@""];
	note.enabled = NO;
	[sub addItem:[NSMenuItem separatorItem]];
	[sub addItem:note];

	return sub;
}

- (void)pickProxySetting:(NSMenuItem *)sender
{
	NSInteger s = sender.tag / PROXY_TAG;
	NSString *path = [self proxySettingPath:s];
	NSString *word = proxySettings[s].rows[sender.tag % PROXY_TAG].word;
	BOOL ok;

	if (word == nil) {
		(void)[[NSFileManager defaultManager] removeItemAtPath:path
		    error:NULL];
		ok = ![[NSFileManager defaultManager] fileExistsAtPath:path];
	} else {
		(void)[[NSFileManager defaultManager] createDirectoryAtPath:
		    [path stringByDeletingLastPathComponent]
		    withIntermediateDirectories:YES attributes:nil error:NULL];
		ok = [[[word stringByAppendingString:@"\n"]
		    dataUsingEncoding:NSUTF8StringEncoding] writeToFile:path
		    atomically:YES];
	}
	if (!ok) {
		[self note:[NSString stringWithFormat:
		    @"Could not save the %@ setting.", proxySettings[s].file]];
		return;
	}
	[self say:[NSString stringWithFormat:
	    @"%@ setting saved; a game started from now on has it\n",
	    proxySettings[s].file]];
	[self tick:sender.menu tag:sender.tag];
	[self refresh];
}

/* 0 a bar, 1 shift lights, as the daemon's -l. */
- (int)storedRevLights
{
	return [[NSUserDefaults standardUserDefaults]
	    integerForKey:@"revLights"] == 1 ? 1 : 0;
}

- (NSMenu *)buildStrengthMenu
{
	NSMenu *sub = [[NSMenu alloc] init];
	unsigned i;

	for (i = 0; i < sizeof(strengths) / sizeof(strengths[0]); i++) {
		NSString *title = [NSString stringWithFormat:@"%d%%%@",
		    strengths[i] / 100, i == 0 ? @", as the game sets it" : @""];
		NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:title
		    action:@selector(pickStrength:) keyEquivalent:@""];

		it.target = self;
		it.tag = strengths[i];
		it.state = [self storedStrength] == strengths[i] ?
		    NSControlStateValueOn : NSControlStateValueOff;
		[sub addItem:it];
	}

	NSMenuItem *note = [[NSMenuItem alloc] initWithTitle:
	    @"Of the strength the game asks for" action:NULL
	    keyEquivalent:@""];
	note.enabled = NO;
	[sub addItem:[NSMenuItem separatorItem]];
	[sub addItem:note];

	return sub;
}

- (NSMenu *)buildRevLightsMenu
{
	NSMenu *sub = [[NSMenu alloc] init];
	static NSString * const names[] = { @"Bar, from half the redline",
	    @"Shift lights, near the redline" };
	unsigned i;

	for (i = 0; i < 2; i++) {
		NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:names[i]
		    action:@selector(pickRevLights:) keyEquivalent:@""];

		it.target = self;
		it.tag = (NSInteger)i;
		it.state = [self storedRevLights] == (int)i ?
		    NSControlStateValueOn : NSControlStateValueOff;
		[sub addItem:it];
	}

	NSMenuItem *flash = [[NSMenuItem alloc]
	    initWithTitle:@"Flash at the redline"
	    action:@selector(toggleRevFlash:) keyEquivalent:@""];

	flash.target = self;
	flash.state = [[NSUserDefaults standardUserDefaults]
	    boolForKey:@"revFlash"] ? NSControlStateValueOn :
	    NSControlStateValueOff;
	[sub addItem:[NSMenuItem separatorItem]];
	[sub addItem:flash];

	NSMenuItem *note = [[NSMenuItem alloc] initWithTitle:
	    @"On a G923 or a G29" action:NULL keyEquivalent:@""];
	note.enabled = NO;
	[sub addItem:[NSMenuItem separatorItem]];
	[sub addItem:note];

	return sub;
}

/*
 * Neither is the wheel's to keep, so there is no crossover-wheelctl to run:
 * the daemon applies both, and takes them when it is restarted.
 */
- (void)pickStrength:(NSMenuItem *)sender
{
	[[NSUserDefaults standardUserDefaults] setInteger:sender.tag
	    forKey:@"strength"];
	[self daemonSettingsChanged];
	[self tick:sender.menu tag:sender.tag];
	[self refresh];
}

- (void)toggleRevFlash:(NSMenuItem *)sender
{
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
	BOOL on = ![ud boolForKey:@"revFlash"];

	[ud setBool:on forKey:@"revFlash"];
	sender.state = on ? NSControlStateValueOn : NSControlStateValueOff;
	[self daemonSettingsChanged];
	[self refresh];
}

/*
 * The two style rows only. tick: would reach the flash row too, which is a
 * toggle of its own with the tag of the first of them.
 */
- (void)pickRevLights:(NSMenuItem *)sender
{
	[[NSUserDefaults standardUserDefaults] setInteger:sender.tag
	    forKey:@"revLights"];
	[self daemonSettingsChanged];
	for (NSMenuItem *it in sender.menu.itemArray)
		if (it.action == @selector(pickRevLights:))
			it.state = it.tag == sender.tag ?
			    NSControlStateValueOn : NSControlStateValueOff;
	[self refresh];
}

/*
 * crossover-wheelctl, from this bundle, so what runs matches what shipped,
 * told which wheel by its ids: the one firstWheel finds, which is the one the
 * rows were offered for. Left to its own search it would also take the first
 * it finds, but of the wheels at their own ids only, so a T150 starting up
 * beside a G923 had the T150's rows offered and the G923 set. A wheel still
 * starting up is named all the same, and crossover-wheelctl says it is not
 * there yet.
 */
- (BOOL)wheelSetting:(NSString *)command value:(int)v
{
	const struct known_wheel *w = [self firstWheel:NULL];
	NSMutableArray *args = [NSMutableArray array];
	NSTask *t = [[NSTask alloc] init];

	if (w != NULL)
		[args addObjectsFromArray:@[
		    @"-v", [NSString stringWithFormat:@"0x%04x", w->vid],
		    @"-p", [NSString stringWithFormat:@"0x%04x", w->pid] ]];
	[args addObjectsFromArray:@[ command,
	    [NSString stringWithFormat:@"%d", v] ]];

	t.executableURL = [NSURL fileURLWithPath:
	    [self resource:@"crossover-wheelctl"]];
	t.arguments = args;
	t.standardOutput = [NSFileHandle fileHandleWithNullDevice];
	t.standardError = [NSFileHandle fileHandleWithNullDevice];
	if (![t launchAndReturnError:NULL])
		return NO;
	[self waitFor:t];

	return t.terminationStatus == 0;
}

- (void)pickRotation:(NSMenuItem *)sender
{
	int deg = (int)sender.tag;

	/*
	 * Not stored when the row was ticked for a larger number the wheel
	 * cannot be at, which buildRotationMenu shows as the widest it takes:
	 * the daemon gives it this for that already, and storing it would
	 * change the daemon's settings and reload it for nothing.
	 */
	if (!(sender.state == NSControlStateValueOn &&
	    deg < [self storedRotation]))
		[[NSUserDefaults standardUserDefaults] setInteger:deg
		    forKey:@"rotation"];

	/* Every row sends its number, including the wheel's own maximum. */
	if (![self wheelSetting:@"range" value:deg])
		[self note:@"The wheel did not take that rotation. Is it "
		    "plugged in and out of boot mode?"];

	[self daemonSettingsChanged];
	[self tick:sender.menu tag:deg];
	[self refresh];
}

- (void)pickSpring:(NSMenuItem *)sender
{
	int v = (int)sender.tag;

	[[NSUserDefaults standardUserDefaults] setInteger:v
	    forKey:@"autocentre"];

	if (![self wheelSetting:@"autocenter" value:v])
		[self note:@"The wheel did not take that. Is it plugged in "
		    "and out of boot mode?"];

	[self daemonSettingsChanged];
	[self tick:sender.menu tag:v];
	[self refresh];
}

/*
 * Move the tick to the chosen row. Rebuilding the submenu from the item that
 * owns it was the first attempt and reached the wrong item: a submenu knows
 * its parent menu, not its own position in it. Setting the states directly
 * needs neither. Separators and the explanatory line carry no action, which
 * is what tells them apart from a row with a tag of zero that is a real
 * choice.
 */
- (void)tick:(NSMenu *)menu tag:(NSInteger)tag
{
	for (NSMenuItem *it in menu.itemArray)
		it.state = (it.action != NULL && it.tag == tag) ?
		    NSControlStateValueOn : NSControlStateValueOff;
}

/*
 * Every dialog goes through here. This application is rarely the active one,
 * and a dialog it opens while another is can stay behind that one's windows,
 * where nobody answers it. No check for updates is answered while it is up.
 * Asking to come forward is all there is: macOS may still say no.
 */
- (NSInteger)ask:(NSAlert *)a
{
	[NSApp activateIgnoringOtherApps:YES];

	return [a runModal];
}

- (void)note:(NSString *)text
{
	NSAlert *a = [[NSAlert alloc] init];

	a.messageText = text;
	[a addButtonWithTitle:@"OK"];
	(void)[self ask:a];
}

#pragma mark - the daemon

- (void)toggleDaemon:(id)sender
{
	(void)sender;
	[self forgetOwedRestart];

	if (self.daemon != nil && self.daemon.isRunning) {
		self.daemonWanted = NO;
		[self.daemon terminate];
		/*
		 * Waited for, as every other stop in this file is. The daemon
		 * holds its endpoint lock until it has finished making the
		 * wheel safe, and a second one refuses to start while it does:
		 * without this, Stop followed by Start is a race that the user
		 * loses by pressing the second one too quickly, and what they
		 * see is a daemon that will not start for no stated reason.
		 */
		[self waitFor:self.daemon];
		return;
	}
	/* Asked for by hand, so it gets its restart allowance back. */
	self.daemonRestarted = NO;
	[self startDaemon];
}

/*
 * What our own daemon is run with.
 *
 * Both settings go to the daemon as well as to the wheel. The wheel forgets
 * them when it is unplugged, and the daemon is the only thing that notices a
 * replug and can put them back. Kept as one list so that the question "would
 * restarting it change anything" has an answer, which is what stops a pick
 * that changes nothing from taking the wheel away for the length of a restart.
 */
/*
 * Where the settings go for the daemon to read, see -c: beside its endpoint,
 * where a proxy finds the two it reads for itself.
 */
- (NSString *)settingsPath
{
	return [NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Application Support/t150ffb/settings"];
}

/*
 * Every setting the daemon applies, as it reads them: one option to a line.
 * Written whole each time, so a reload never sees half of a change.
 */
- (BOOL)writeSettings
{
	NSMutableString *t = [NSMutableString string];
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];

	[t appendFormat:@"-r %d\n-a %d\n-s %d\n-F %d,%d,%d,%d\n-l %@\n",
	    [self storedRotation], [self storedSpring], [self storedStrength],
	    [self storedFx:0], [self storedFx:1], [self storedFx:2],
	    [self storedFx:3], [self storedRevLights] == 1 ? @"shift" : @"bar"];
	if ([ud boolForKey:@"revFlash"])
		[t appendString:@"-f\n"];

	(void)[[NSFileManager defaultManager] createDirectoryAtPath:
	    [NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Application Support/t150ffb"]
	    withIntermediateDirectories:YES attributes:nil error:NULL];

	return [[t dataUsingEncoding:NSUTF8StringEncoding]
	    writeToFile:[self settingsPath] atomically:YES];
}

/*
 * What our own daemon is run with: the settings themselves are in the file,
 * so this list stays the same whatever is picked, and a change is a reload
 * rather than a restart.
 */
- (NSArray *)daemonArguments
{
	return @[ @"-v", @"-w", @"-c", [self settingsPath] ];
}

/*
 * Started as a child so its -v output belongs to this process. That is where
 * the status line comes from, and it is why this never has to connect to the
 * daemon and risk displacing a game.
 */
- (void)startDaemon
{
	NSTask *t = [[NSTask alloc] init];
	NSPipe *p = [NSPipe pipe];
	NSError *err = nil;
	NSArray *args = [self daemonArguments];

	/* What it is about to read with -c. */
	if (![self writeSettings])
		[self say:@"could not write the settings file\n"];

	t.executableURL = [NSURL fileURLWithPath:[self daemonPath]];
	t.arguments = args;
	t.standardOutput = p;
	t.standardError = p;

	__weak __typeof__(self) weak = self;

	/* A restart replaces the last one's probation with its own. */
	[self.healthy invalidate];
	self.healthy = nil;
	/* And a daemon starting holds no wheel until it says it does. */
	self.heldWheel = NULL;
	self.wheelRefused = NO;

	p.fileHandleForReading.readabilityHandler = ^(NSFileHandle *fh) {
		NSData *d = fh.availableData;

		/*
		 * Empty means end of file, and a handler left in place after
		 * that is called again immediately and forever. Clearing it is
		 * what ends the read.
		 */
		if (d.length == 0) {
			fh.readabilityHandler = nil;
			return;
		}

		NSString *s = [[NSString alloc] initWithData:d
		    encoding:NSUTF8StringEncoding];
		dispatch_async(dispatch_get_main_queue(), ^{
			[weak appendLog:s];
		});
	};

	t.terminationHandler = ^(NSTask *task) {
		dispatch_async(dispatch_get_main_queue(), ^{
			/*
			 * Only for the daemon this is still running. Changing a
			 * setting stops one and starts another, and this
			 * handler runs on a queue of its own, so the old task's
			 * turn can come after the new one has been stored.
			 * Forgetting it then left the application with a
			 * running daemon it no longer knew was its own: the
			 * menu showed it as somebody else's and offered no way
			 * to stop it, and quitting orphaned it holding the
			 * wheel.
			 */
			if (weak.daemon != task)
				return;
			weak.daemon = nil;
			weak.daemonArgs = nil;
			weak.clientConnected = NO;
			weak.heldWheel = NULL;
			weak.wheelRefused = NO;

			/*
			 * A daemon that was not asked to stop has died, and
			 * the wheel is left holding whatever force it was
			 * last given: the daemon puts it in a safe state on
			 * its way out, and a death is precisely the exit that
			 * does not. Nothing else notices. The menu said
			 * "daemon stopped" and waited for somebody to open it
			 * and press Start, which is not a thing a person is
			 * doing while a wheel pulls at them mid race.
			 *
			 * Starting another one is the whole recovery, because
			 * acquiring the wheel scrubs every slot: hid_darwin.c
			 * does that on every acquire for exactly this case, a
			 * wheel inherited from a daemon that died. Once only,
			 * so a daemon that cannot stay up says so instead of
			 * becoming a loop.
			 *
			 * Not when somebody else holds the endpoint. A daemon
			 * that exited because another one already had the lock
			 * left no wheel unattended, and a replacement cannot
			 * start either, so restarting spends the one allowance
			 * on a certainty and then reports having given up.
			 */
			if (weak.daemonWanted && ![weak daemonElsewhere]) {
				int st = task.terminationStatus;

				if (weak.daemonRestarted) {
					[weak say:[NSString stringWithFormat:
					    @"the daemon stopped by itself "
					    "again (status %d); leaving it "
					    "stopped\n", st]];
				} else {
					weak.daemonRestarted = YES;
					[weak say:[NSString stringWithFormat:
					    @"the daemon stopped by itself "
					    "(status %d); starting it again "
					    "so the wheel is released\n", st]];
					[weak startDaemon];
					return;
				}
			}

			[weak refresh];
		});
	};

	if (![t launchAndReturnError:&err]) {
		[self say:[NSString stringWithFormat:
		    @"cannot start the daemon: %@\n", err.localizedDescription]];
		/*
		 * The menu is showing whatever was true before this was
		 * called, which for a start that failed is a daemon and
		 * possibly a game. Only the success path below refreshed, so
		 * the glyph kept saying so; the termination handler makes
		 * that reachable by calling this and returning rather than
		 * refreshing itself.
		 */
		[self refresh];
		return;
	}

	self.daemon = t;
	self.daemonWanted = YES;
	self.daemonArgs = args;
	self.clientConnected = NO;
	/*
	 * The allowance comes back once a replacement has proved it can stay
	 * up, rather than being spent for the life of the application.
	 *
	 * It is cleared here on a timer instead of at launch, because a daemon
	 * that dies immediately would otherwise clear it by being restarted and
	 * the loop this guards against is exactly that. One death at ten in the
	 * morning used to disarm the whole recovery, so a death mid race five
	 * hours later printed a line into a window nobody had open and left the
	 * wheel holding its last force.
	 */
	self.healthy = [NSTimer scheduledTimerWithTimeInterval:HEALTHY_SECS
	    repeats:NO block:^(NSTimer *timer) {
		(void)timer;
		weak.daemonRestarted = NO;
	}];
	[self refresh];
}

/*
 * The daemon says when a game arrives and when it goes. Reading its own words
 * rather than asking it keeps the one-client rule intact.
 */
- (void)appendLog:(NSString *)s
{
	/*
	 * Line by line, so the last thing that happened is what is believed.
	 *
	 * Asking the whole string for each marker in turn answers a different
	 * question: whether it appears anywhere, in which case a chunk holding
	 * a game leaving and a later game arriving ends on "no game", because
	 * the departure is tested second and wins whatever the order. The
	 * pipe made that nearly impossible, since it delivers a line at a
	 * time. Reading the login agent's file does not: the first look hands
	 * over as much as sixteen kilobytes, and every hello and goodbye
	 * launchd has collected arrives in one string.
	 */
	for (NSString *line in [s componentsSeparatedByString:@"\n"])
		[self noteDaemonLine:line];

	[self say:s];
	[self refresh];
}

/*
 * What one line of the daemon's says about a game and about the wheel.
 *
 * The wheel matters beside a second one. The daemon takes the first of
 * known_wheels it finds and then keeps that wheel until it leaves the bus,
 * so a T150 plugged in beside a G923 it already drives waits, and the order
 * alone named the T150: the status line described it and both settings went
 * to it. Its "wheel 046d:c266 open" says which one it took. That the wheel
 * left the bus, that there is none yet, that it could not open one, or its
 * own shutting down says it holds none. These are lines under -v, which this
 * application always passes; a daemon whose lines it cannot read leaves the
 * order to decide, as before.
 */
- (void)noteDaemonLine:(NSString *)line
{
	const char *c, *at;
	unsigned int vid, pid;
	int n = 0;

	/*
	 * The hello itself, "said hello, the wheel is its own now", and not
	 * the line about a newcomer that "had not said hello", which also
	 * contains the words and left a game counted as connected that never
	 * was, holding back a restart a setting owed.
	 */
	if ([line containsString:@"listening on 127.0.0.1"]) {
		self.logSaysReloads = NO;
		self.logSaysTaken = NO;
	} else if ([line containsString:@"another crossover-wheeld already"])
		self.logSaysTaken = YES;
	else if (([line containsString:@"settings from "] &&
	    [line containsString:@"read again on SIGUSR1"]) ||
	    [line containsString:@"settings read again from"])
		self.logSaysReloads = YES;

	/*
	 * And a daemon that starts has nobody on it. The one before may have
	 * died without a word of its client, and the menu then said for good
	 * that a program had the wheel, and held back a restart a setting owed.
	 *
	 * What a game uploads is as good as its hello, which may have gone when
	 * readAgentLog emptied the file: an application started after that saw
	 * nobody on the wheel, and a restart took it from the game.
	 */
	if ([line containsString:@"said hello, the wheel"] ||
	    [line containsString:@" constant: magnitude "] ||
	    [line containsString:@": centre "] ||
	    [line containsString:@" effect kind "])
		self.clientConnected = YES;
	else if ([line containsString:@"client went away"] ||
	    [line containsString:@"listening on 127.0.0.1"]) {
		BOOL owed = self.clientConnected &&
		    (self.restartOwed || self.daemonOld);

		self.clientConnected = NO;
		/*
		 * The game has let go, so the restart a setting or an update
		 * owed can be made: see owedRestartDue.
		 */
		if (owed)
			[self armOwedRestart:OWED_RESTART_SECS];
	} else if ([line containsString:@"safe state: shutting down"])
		self.clientConnected = NO;

	/*
	 * Not the line that it listens: a daemon has looked for the wheel by
	 * then, and what it said of it stands. "No wheel yet" comes after one
	 * it could not open as well, so that says nothing of a refusal.
	 */
	if ([line containsString:@"cannot open the wheel"])
		self.wheelRefused = YES;
	else if ([line containsString:@"the wheel left the bus"] ||
	    [line containsString:@"safe state: shutting down"])
		self.wheelRefused = NO;
	if ([line containsString:@"the wheel left the bus"] ||
	    [line containsString:@"no wheel yet"] ||
	    [line containsString:@"cannot open the wheel"] ||
	    [line containsString:@"safe state: shutting down"]) {
		self.heldWheel = NULL;
		return;
	}
	/*
	 * Bare as well as after the daemon's name: it writes the two with
	 * separate calls to unbuffered stderr, so the pipe can hand them over
	 * as two pieces and the name arrives as a line of its own.
	 */
	if ((c = line.UTF8String) == NULL)
		return;
	if (strncmp(c, "wheel ", 6) == 0)
		at = c;
	else if ((at = strstr(c, ": wheel ")) != NULL)
		at += 2;
	else
		return;
	if (sscanf(at, "wheel %4x:%4x open%n", &vid, &pid, &n) == 2 &&
	    n > 0) {
		self.heldWheel = [self knownWheelAt:vid product:pid];
		self.wheelRefused = NO;
	}
}

#pragma mark - start at login

- (NSString *)agentPathFor:(NSString *)label
{
	return [NSHomeDirectory() stringByAppendingPathComponent:
	    [NSString stringWithFormat:@"Library/LaunchAgents/%@.plist",
	    label]];
}

- (NSString *)agentPath
{
	return [self agentPathFor:AGENT_LABEL];
}

- (NSString *)menuAgentPath
{
	return [self agentPathFor:MENU_LABEL];
}

/* What launchctl calls one of these jobs, once it has been loaded. */
- (NSString *)agentTarget:(NSString *)label
{
	return [[self agentDomain] stringByAppendingPathComponent:label];
}

/*
 * Why this copy of the application cannot be named in a login item, or nil
 * when it can.
 *
 * The plist records an absolute path into this bundle and launchd reads it
 * again at every login, so where the bundle is decides whether the item can
 * ever work. Run straight from the disk image it names a volume that is not
 * mounted then. Run from a copy that still carries the quarantine attribute,
 * macOS runs it from a random read only mount under AppTranslocation which is
 * torn down when it quits, so the path is gone before the login even happens.
 * Both write an item that can never start anything, and nothing about a tick
 * that only means "the file is there" would ever say so.
 */
- (NSString *)unstableBundleReason
{
	NSString *p = [[NSBundle mainBundle] bundlePath];

	if ([p hasPrefix:@"/Volumes/"])
		return @"This copy is running from a disk image or another "
		    "removable volume, which is not mounted when you log in.";
	if ([p rangeOfString:@"/AppTranslocation/"].location != NSNotFound)
		return @"macOS is running this copy from a temporary place of "
		    "its own, which it does while the app is still where it "
		    "was downloaded.";

	return nil;
}

/*
 * The login item has to carry the same settings the menu does, with the daemon
 * named first because launchd wants the program in the arguments.
 *
 * Including -v, which this used to strip on the reasoning that it only existed
 * so the application could read the daemon's own words, and a login daemon is
 * not our child to read. That was backwards. The agent's own plist sends the
 * daemon's output to a file, so the words are still written down; stripping -v
 * only meant there was nothing in the file to write. Start at login is the
 * mode the README tells people to use, and it was the one mode with no log to
 * send and no way for the menu to know whether a game had the wheel.
 */
- (NSArray *)loginArguments
{
	NSMutableArray *a = [@[ [self daemonPath] ] mutableCopy];

	[a addObjectsFromArray:[self daemonArguments]];

	return a;
}

/* Where the login agent's plist sends the daemon's output. */
- (NSString *)agentLogPath
{
	return [NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Logs/crossover-wheeld.log"];
}

/*
 * The log to read: the one above, or while it does not exist yet, the one a
 * login daemon from before the rename still writes to, which it does until
 * owedRestartDue replaces it.
 */
- (NSString *)agentLogReadPath
{
	NSString *old = [NSHomeDirectory() stringByAppendingPathComponent:
	    @"Library/Logs/t150d.log"];
	NSFileManager *fm = [NSFileManager defaultManager];

	if (![fm fileExistsAtPath:[self agentLogPath]] &&
	    [fm fileExistsAtPath:old])
		return old;

	return [self agentLogPath];
}

/*
 * Read what a daemon that is not our child has said since we last looked.
 *
 * The child case reads a pipe, which is where clientConnected and the log the
 * menu can copy both come from. A login daemon has neither, so the same two
 * things came out empty: the menu bar glyph stopped at "the daemon is up"
 * whatever a game did, and Copy the log copied nothing. It is the same words
 * in both cases, only fetched differently, so the lines go through appendLog
 * exactly as the child's do.
 *
 * By offset rather than by re-reading, so a long session is not re-parsed
 * every two seconds, and an offset past the end means the file was replaced or
 * truncated and the whole of it is new again.
 */
/*
 * Walk the whole log once, so the connected state starts out true rather than
 * merely recent. As appendLog does for everything read afterwards, but for one
 * refresh at the end instead of one for every piece.
 */
- (void)seedFromAgentLog:(int)fd upTo:(off_t)end
{
	char buf[16 * 1024];
	off_t at = 0;
	ssize_t n;

	if (lseek(fd, 0, SEEK_SET) == -1)
		return;

	while (at < end && (n = read(fd, buf, sizeof(buf))) > 0) {
		ssize_t whole = n;
		NSString *s;

		/* Whole lines only, for the reason readAgentLog gives. */
		while (whole > 0 && buf[whole - 1] != '\n')
			whole--;
		if (whole <= 0)
			whole = n;	/* no line end at all; take it as it is */

		at += whole;
		s = [[NSString alloc] initWithBytes:buf length:(NSUInteger)whole
		    encoding:NSUTF8StringEncoding];
		for (NSString *line in [s componentsSeparatedByString:@"\n"])
			[self noteDaemonLine:line];
		/*
		 * And its end kept, for Copy the log. No more than that: say
		 * drops the oldest, which is what this application has shown
		 * since it started.
		 */
		if (end - at < LOG_KEEP / 2)
			[self say:s];
		if (lseek(fd, at, SEEK_SET) == -1)
			break;
	}

	self.agentLogAt = (unsigned long long)at;
	/* There may be nothing after this for readAgentLog to refresh on. */
	[self refresh];
}

- (void)readAgentLog
{
	NSString *path = [self agentLogReadPath];
	char buf[16 * 1024];
	NSString *s;
	off_t end;
	ssize_t n;
	int fd;

	/*
	 * Read with open and lseek rather than NSFileHandle, which is what the
	 * lock check above already does and for a plainer reason here: the
	 * seeking and reading methods of NSFileHandle carry deprecation
	 * annotations, and this application is built with warnings as errors.
	 */
	if ((fd = open(path.fileSystemRepresentation, O_RDONLY)) == -1)
		return;

	if ((end = lseek(fd, 0, SEEK_END)) == -1) {
		(void)close(fd);
		return;
	}

	/*
	 * Shorter than we last saw means it was replaced or truncated, and
	 * another file altogether, the new log taking over from the old one,
	 * is new from its first byte.
	 */
	if (end < (off_t)self.agentLogAt ||
	    ![path isEqualToString:self.agentLogReading])
		self.agentLogAt = 0;
	self.agentLogReading = path;

	/*
	 * A first look reads the whole file, however long launchd has been
	 * appending to it.
	 *
	 * It used to start at the last sixteen kilobytes, on the reasoning
	 * that what this wants is the current state and a long history only
	 * arrives at it slowly. That is true of the log and false of the one
	 * fact taken from it: whether a game holds the wheel is decided by the
	 * last "said hello" or "client went away" line, and under -v the
	 * daemon writes an effect parameter line every second while a game
	 * drives, so ten minutes of driving pushes the hello that started it
	 * far outside that window. The flag then read NO with a game on the
	 * wheel, and daemonSettingsChanged uses it to decide whether a restart
	 * is safe: the answer was silently the dangerous one.
	 *
	 * The file is bounded at AGENT_LOG_MAX, and this is once per launch.
	 */
	if (self.agentLogAt == 0 && end > (off_t)sizeof(buf))
		[self seedFromAgentLog:fd upTo:end];

	if (lseek(fd, (off_t)self.agentLogAt, SEEK_SET) == -1) {
		(void)close(fd);
		return;
	}
	n = read(fd, buf, sizeof(buf));
	(void)close(fd);
	if (n <= 0)
		return;

	/*
	 * Stop at the last complete line and leave the rest for the next look.
	 *
	 * appendLog decides whether a game holds the wheel by what each line
	 * says, and a read of a fixed size lands wherever it lands: a chunk
	 * ending in the middle of "said hello" matched nothing, and its other
	 * half came back two seconds later with nothing to match either. So a
	 * game connecting or going away could be missed outright and the menu
	 * would show the wrong one until the next such line. It is also what
	 * makes the UTF-8 decode below safe, since the daemon writes ASCII and
	 * a split can only fall between lines.
	 */
	{
		ssize_t whole = n;

		while (whole > 0 && buf[whole - 1] != '\n')
			whole--;
		/*
		 * Unless the whole read holds no line end at all. The daemon
		 * never writes a line that long, but a file something else has
		 * touched could, and stopping here for ever would be worse
		 * than one split.
		 */
		if (whole > 0)
			n = whole;
	}

	/*
	 * Bounded per look rather than per file: anything past this is read on
	 * the next one, two seconds later, which is soon enough for a status
	 * line and keeps a file of any size out of memory.
	 */
	self.agentLogAt += (unsigned long long)n;

	/*
	 * Nothing else will ever shorten this file. launchd truncates it when
	 * it creates it and never again, the daemon appends for as long as it
	 * runs, and with -v it has a line for every client, every safe state
	 * and, while a game drives, one a second for the effect parameters. On
	 * a machine left alone that is a file in somebody's home directory
	 * growing without end, which is a thing this application put there and
	 * therefore a thing it has to bound.
	 *
	 * Emptied rather than rotated, because what a log is for here is the
	 * session somebody is about to describe, and a kept copy of a race from
	 * a fortnight ago has never once been wanted. The daemon holds the file
	 * open for append, so its next line lands at the start again.
	 */
	if (end > AGENT_LOG_MAX && truncate(path.fileSystemRepresentation, 0)
	    == 0)
		self.agentLogAt = 0;

	s = [[NSString alloc] initWithBytes:buf length:(NSUInteger)n
	    encoding:NSUTF8StringEncoding];
	if (s.length > 0)
		[self appendLog:s];
}

/*
 * Bring a login item written by an older version up to date.
 *
 * writeLoginAgent runs in two places only: turning the feature on, and
 * changing the rotation or the spring while it is on. So an argument list that
 * changes between releases reaches nobody who already had the feature
 * switched on, and the plist on their disk goes on starting the daemon the old
 * way for ever. That is not hypothetical: this release restored -v to that
 * list, which is what puts anything at all in the log the menu reads, and
 * without this every existing user would have kept an empty one while the
 * README told them it worked.
 *
 * The file is rewritten and the running job is left alone. Reloading it would
 * mean booting the agent out and back in, which stops and starts the daemon,
 * and doing that behind a running game takes the wheel off it. A daemon from
 * another release is restarted once no game has the wheel, see owedRestartDue,
 * and reads the new file then. For any other the next login is soon enough.
 */
- (void)migrateLoginAgent
{
	NSDictionary *have;
	BOOL stale;

	[self migrateRenamedAgent];
	if (![self loginEnabled])
		return;

	have = [NSDictionary dictionaryWithContentsOfFile:[self agentPath]];
	stale = ![[have objectForKey:@"ProgramArguments"]
	    isEqualToArray:[self loginArguments]];

	/* And one from before the daemon was given its process type. */
	if (![[have objectForKey:@"ProcessType"]
	    isEqual:AGENT_PROCESS_TYPE])
		stale = YES;

	/*
	 * And an item written before this application had one of its own. The
	 * daemon's arguments do not change in every release, so asking about
	 * those alone would leave everybody who already had the feature on
	 * with a login that starts a daemon and no menu bar item to see it
	 * with, which is the fault this pair of jobs exists to fix.
	 */
	if (![[NSFileManager defaultManager]
	    fileExistsAtPath:[self menuAgentPath]])
		stale = YES;

	if (!stale)
		return;

	if ([self writeLoginAgent])
		[self say:@"the login item was written by an older version, "
		    "and has been brought up to date. It takes effect when "
		    "the login daemon is next started\n"];
}

/*
 * Move a login item from before the daemon was renamed to its new name.
 *
 * The old item names the old binary, which this bundle still carries as a
 * link to the new one, so it goes on working until it is moved. Moving it is
 * writing the new pair of plists and removing the old one. The job launchd
 * loaded from the old plist is left running, as migrateLoginAgent leaves any
 * running job, because booting it out stops the daemon and doing that behind
 * a running game takes the wheel off it. That daemon is from another release,
 * so owedRestartDue replaces it once no game has the wheel. Until then, every
 * path here that loads the new job boots the old one out first, or launchd
 * would start a second daemon that refuses to run beside the first.
 *
 * Not from a copy that cannot be named in a login item, which would trade an
 * item that works for one that never can: the next launch from Applications
 * moves it.
 */
- (void)migrateRenamedAgent
{
	NSFileManager *fm = [NSFileManager defaultManager];
	NSString *old = [self agentPathFor:OLD_AGENT_LABEL];

	if (![fm fileExistsAtPath:old] || [self unstableBundleReason] != nil)
		return;
	/*
	 * The old item goes once the daemon's new one is written, even if the
	 * menu's own then failed: kept, both would start a daemon at the next
	 * login. The menu's item has the same label it always had.
	 */
	if (![self writeLoginAgent] && ![self loginEnabled]) {
		[self say:@"the login item still has the daemon's old name, and "
		    "could not be written under the new one\n"];
		return;
	}
	if (![fm removeItemAtPath:old error:NULL]) {
		[self say:@"the login item under the daemon's old name could not "
		    "be removed. Turning Start at login off and on again "
		    "finishes the move\n"];
		return;
	}
	[self say:@"the login item now starts the daemon under its new name, "
	    "crossover-wheeld\n"];
}

/*
 * Load the daemon's login job with what its plist says now, taking down the
 * one that is loaded, and one from a login item written before the rename, if
 * there still is one. bootout can answer while a job is still stopping, since
 * the daemon puts the wheel to rest first, and launchd refuses a job it is
 * still taking down, as a daemon does to run beside another. So wait until it
 * no longer knows either, but not for ever: past some twenty seconds the
 * answer is that it could not be loaded.
 *
 * All in one shell, which goes on by itself if this application quits.
 */
- (BOOL)loadLoginAgent
{
	NSString *cmd = @"launchctl bootout \"$2\"; launchctl bootout \"$4\"; "
	    "n=0; while { launchctl print \"$2\" || launchctl print \"$4\"; } "
	    "&& [ $n -lt 110 ]; do sleep 0.2; n=$((n + 1)); done; "
	    "launchctl bootstrap \"$1\" \"$3\"";

	return [self run:@"/bin/sh" args:@[ @"-c", cmd, @"sh",
	    [self agentDomain], [self agentTarget:AGENT_LABEL],
	    [self agentPath], [self agentTarget:OLD_AGENT_LABEL] ]] == 0;
}

- (BOOL)loginEnabled
{
	return [[NSFileManager defaultManager]
	    fileExistsAtPath:[self agentPath]];
}

/*
 * The launchd domain the login item lives in. Everything a user's own agents
 * do happens in the gui domain for their uid.
 */
- (NSString *)agentDomain
{
	return [NSString stringWithFormat:@"gui/%u", (unsigned)getuid()];
}

- (void)toggleLogin:(id)sender
{
	(void)sender;
	NSString *why;
	BOOL handed = NO;

	/*
	 * launchd does not watch the file. A job loaded at login stays loaded
	 * until it is booted out or the session ends, and this one carries
	 * KeepAlive, so deleting the plist used to change nothing at all about
	 * the daemon that was running: the menu said the feature was off, the
	 * daemon kept the wheel, the application could not stop it because it
	 * only manages its own child, and killing it by hand had launchd start
	 * it again.
	 */
	if ([self loginEnabled]) {
		/* The daemon it was owed to is going. */
		[self forgetOwedRestart];
		[self say:@"start at login turned off\n"];
		(void)[self run:@"/bin/launchctl" args:@[ @"bootout",
		    [self agentTarget:AGENT_LABEL] ]];
		/* And one from before the rename, silent when there is none. */
		(void)[self run:@"/bin/launchctl" args:@[ @"bootout",
		    [self agentTarget:OLD_AGENT_LABEL] ]];
		/*
		 * The menu bar item's job is left loaded and only its plist is
		 * removed. Booting it out is booting out this application, so
		 * unticking the row would quit the very menu it was unticked
		 * from. It carries no KeepAlive, so nothing puts it back, and
		 * with the plist gone the next login does not start it.
		 */
		[self removeLoginAgents];
		[self refresh];
		return;
	}

	/*
	 * Asked before anything is written, because an item naming a path
	 * that will not exist at the next login is worse than no item: it
	 * looks exactly like one that works.
	 */
	if ((why = [self unstableBundleReason]) != nil) {
		[self note:[NSString stringWithFormat:@"%@\n\nDrag "
		    "crossover-wheel into your Applications folder, open it "
		    "from there, and switch Start at login on again.", why]];
		[self refresh];
		return;
	}

	if (![self writeLoginAgent]) {
		[self removeLoginAgents];
		[self note:@"Could not write the login item into "
		    "~/Library/LaunchAgents, so start at login is still off."];
		[self refresh];
		return;
	}

	/*
	 * From here the daemon is handed over or started with the arguments
	 * just written, so nothing is owed. Not before: a refusal above leaves
	 * our own daemon running as it was, and the restart it was owed with.
	 */
	[self forgetOwedRestart];

	/*
	 * Hand the daemon over rather than starting a second one. The daemon
	 * refuses to run beside another on the same endpoint, and this job
	 * carries KeepAlive, so leaving our own child in place would have
	 * launchd restart a daemon that exits immediately, for ever. The same
	 * goes for a job still loaded under the old name, which loadLoginAgent
	 * takes down and whose plist may still be there if it could not be
	 * moved.
	 */
	[[NSFileManager defaultManager] removeItemAtPath:
	    [self agentPathFor:OLD_AGENT_LABEL] error:NULL];
	if (self.daemon != nil && self.daemon.isRunning) {
		self.daemonWanted = NO;
		[self.daemon terminate];
		[self waitFor:self.daemon];
		handed = YES;
	}

	/*
	 * launchd keeps its own record of services somebody has switched off,
	 * in System Settings under Login Items or with launchctl itself, and
	 * it outlives the plist. bootstrap honours that record and says
	 * nothing, so without this a person who had once turned the item off
	 * could tick this row for ever and never get a daemon. The menu's
	 * own item the same, which nothing here would notice until the next
	 * login came up without it.
	 */
	for (NSString *label in @[ AGENT_LABEL, MENU_LABEL ])
		(void)[self run:@"/bin/launchctl" args:@[ @"enable",
		    [self agentTarget:label] ]];

	if ([self loadLoginAgent]) {
		/*
		 * The daemon now, the menu bar item at the next login. Its job
		 * is not bootstrapped here because this application is already
		 * running, and a job with RunAtLoad would start a second copy
		 * of it beside this one.
		 */
		[self say:@"start at login turned on: the daemon is running "
		    "now, and both it and this menu come up by themselves "
		    "from the next login\n"];
		[self refresh];
		return;
	}

	/*
	 * launchd would not take it, so put back everything this took away
	 * rather than leaving a ticked row, no daemon and a wheel nobody is
	 * driving. It used to say the item would work from the next login,
	 * which was an assertion about the one thing that had just failed.
	 */
	[self removeLoginAgents];
	if (handed)
		[self startDaemon];
	[self note:@"launchd would not load the login item, so start at "
	    "login is still off.\n\nIf you have switched crossover-wheel off "
	    "under Login Items in System Settings, switch it back on there "
	    "and try again."];

	[self refresh];
}

/*
 * One launchd job. Both of this application's differ only in what they run
 * and in what launchd should do about it afterwards, so they are written
 * here rather than twice.
 */
- (BOOL)writeAgent:(NSString *)label args:(NSArray *)args daemon:(BOOL)daemon
{
	NSString *path = [self agentPathFor:label];
	NSMutableDictionary *plist = [@{
		@"Label" : label,
		@"ProgramArguments" : args,
		@"RunAtLoad" : @YES,
	} mutableCopy];

	if (daemon) {
		/*
		 * Restarted if it dies, which is what makes this worth
		 * having: an unplugged wheel does not end the daemon, it
		 * waits, so this only fires on a real failure. The menu bar
		 * item gets none of this on purpose, because a job launchd
		 * puts back the moment it exits is one nobody can quit.
		 */
		plist[@"KeepAlive"] = @YES;
		/*
		 * Both descriptors, not stderr alone. The daemon says which
		 * port it is listening on and which backend it got on stdout,
		 * and those are the two lines that prove it started at all.
		 * With stdout left where launchd puts it by default, a login
		 * daemon that came up perfectly and one that was never spawned
		 * left the same empty file, which is the file the README tells
		 * people to send.
		 */
		plist[@"StandardOutPath"] = [self agentLogPath];
		plist[@"StandardErrorPath"] = [self agentLogPath];
		/*
		 * Or launchd holds it back like work nobody waits for: at
		 * priority 20, where one started from the menu runs at 31, and
		 * a thread of it that asks for more stays there. A force then
		 * waits behind the game's own threads on a busy machine.
		 */
		plist[@"ProcessType"] = AGENT_PROCESS_TYPE;
	}

	[[NSFileManager defaultManager] createDirectoryAtPath:
	    [path stringByDeletingLastPathComponent]
	    withIntermediateDirectories:YES attributes:nil error:NULL];

	return [plist writeToFile:path atomically:YES];
}

/*
 * Both halves of the login item: the daemon, which carries the rotation and
 * the spring on its command line and is written again whenever either of
 * those changes, and the menu bar application, without which a login brings
 * up a wheel nobody can see or stop.
 *
 * Written together and removed together, so there is no state in which one of
 * them is on disk and the other is not.
 *
 * Nothing is written from a copy that is gone at the next login. Opening one
 * once, to update or to look, put its own path into the item of the installed
 * application, and that login then started nothing.
 */
- (BOOL)writeLoginAgent
{
	if ([self unstableBundleReason] != nil)
		return NO;
	if (![self writeAgent:AGENT_LABEL args:[self loginArguments]
	    daemon:YES])
		return NO;

	return [self writeAgent:MENU_LABEL
	    args:@[ [[NSBundle mainBundle] executablePath] ] daemon:NO];
}

/*
 * No plist, whether or not any was there, the daemon's under its old name
 * included: left behind, it would start a daemon at the next login with the
 * row showing off.
 */
- (void)removeLoginAgents
{
	NSFileManager *fm = [NSFileManager defaultManager];

	[fm removeItemAtPath:[self agentPath] error:NULL];
	[fm removeItemAtPath:[self menuAgentPath] error:NULL];
	[fm removeItemAtPath:[self agentPathFor:OLD_AGENT_LABEL] error:NULL];
}

/*
 * The rotation and the spring reach the wheel through crossover-wheelctl the
 * moment they are picked, and that is not the whole job: the daemon takes both
 * on its command line and restates them, the rotation on every hello and the
 * spring on every acquire and every safe state, so the value it was started
 * with would overwrite the new one as soon as a game connected or let go or
 * the wheel was replugged. The menu went on showing the tick against a number
 * the wheel was no longer at.
 *
 * So the settings file is rewritten and a daemon that reads it again is
 * signalled, which is the whole job for one started by this release, under a
 * game too. What follows is for a login daemon from before it, which takes
 * its settings only from its command line: the login item is rewritten and
 * the daemon restarted. Restarting is only done while nothing is being
 * driven: taking the
 * wheel from a running game to tidy up a setting is worse than the daemon
 * putting its own back, so with a game connected the restart is owed and made
 * once the game lets go, see noteDaemonLine. Until then a rotation or a spring
 * stands on the wheel through crossover-wheelctl, and the daemon may put its
 * own back: the rotation after a replug with a game connected
 * (session_apply_settings) and the spring each time the watchdog finds the
 * game stalled, and when the game lets go, for the few seconds before the
 * restart. The settings only the daemon applies wait for the restart.
 */
/*
 * Whether the daemon holding the endpoint takes settings on a signal: its
 * endpoint file's third line says so. Written at every daemon start, so it is
 * about the one running now and no trim of the log can lose it. A 0.4.5
 * daemon reloads and writes two lines, so its log line is the fallback.
 */
- (BOOL)endpointReloads
{
	NSArray *lines = [self endpointLines];

	return lines.count > 2 && [lines[2] isEqualToString:@"reload"];
}

/* The endpoint file by lines, or nil while there is none. */
- (NSArray *)endpointLines
{
	NSData *d = [NSData dataWithContentsOfFile:[self endpointPath]];

	if (d == nil)
		return nil;

	return [[[NSString alloc] initWithData:d
	    encoding:NSUTF8StringEncoding] componentsSeparatedByCharactersInSet:
	    [NSCharacterSet newlineCharacterSet]];
}

/*
 * Whether the login daemon that runs is from another release than this
 * application. An update replaces the file under it and leaves it running, and
 * a login daemon runs until the session ends, so nothing the update changed in
 * it was in use for weeks. Its endpoint file names its release; one from before
 * it did has no such line, and is older than this.
 *
 * Only when the login item starts this bundle's daemon: starting the item of
 * another copy again would only bring back the same daemon.
 */
- (BOOL)loginDaemonOutdated
{
	NSArray *args, *lines;
	NSString *mine;

	if (![self loginEnabled] || ![self daemonElsewhere] ||
	    [self daemonForeign])
		return NO;
	args = [[NSDictionary dictionaryWithContentsOfFile:[self agentPath]]
	    objectForKey:@"ProgramArguments"];
	if (![args.firstObject isEqual:[self daemonPath]])
		return NO;
	/* A port and a token, or it has not got as far as saying anything. */
	lines = [self endpointLines];
	if (lines.count < 3)
		return NO;
	mine = [NSString stringWithFormat:@"version %@", [[NSBundle mainBundle]
	    objectForInfoDictionaryKey:@"CFBundleShortVersionString"]];

	return ![lines containsObject:mine];
}

/*
 * Start the login daemon again, on what its item says now. One launchd does not
 * take back is replaced by our own, since nobody may be there to see it go,
 * unless the old one is still there and would only turn ours away.
 */
- (void)restartLoginDaemon:(NSString *)done
{
	if ([self loadLoginAgent]) {
		[self say:done];
		return;
	}
	if ([self daemonElsewhere]) {
		[self say:@"the login daemon would not stop, so it was not "
		    "started again. Turn Start at login off and on, or log out "
		    "and in, to have the new one\n"];
		return;
	}
	[self say:@"the login daemon could not be started again, so this "
	    "application runs one until it quits. Turn Start at login off and "
	    "on, or log out and in, to have it back\n"];
	[self startDaemon];
}

/* SIGUSR1 to the daemon: our own child directly, the login job by launchctl. */
- (BOOL)signalReload:(BOOL)mine
{
	if (mine)
		return kill(self.daemon.processIdentifier, SIGUSR1) == 0;

	return [self run:@"/bin/launchctl" args:@[ @"kill", @"SIGUSR1",
	    [self agentTarget:AGENT_LABEL] ]] == 0;
}

/*
 * The restart owed to a setting picked during a game, or to an update that left
 * the login daemon of the last release running, made OWED_RESTART_SECS after
 * the last time a game let go, and only if none has come back by then:
 * the proxy reconnects by itself after a dropped connection, and a game that
 * crashed may be starting again, and a restart under either takes the
 * wheel's input away while it runs, or leaves a game that asks for the wheel
 * in that moment without force feedback. One timer, rearmed by every game
 * that lets go, so the wait counts from the last of them.
 */
- (void)armOwedRestart:(double)secs
{
	__weak __typeof__(self) weak = self;

	[self.owedTimer invalidate];
	self.owedTimer = [NSTimer scheduledTimerWithTimeInterval:secs
	    repeats:NO block:^(NSTimer *t) {
		(void)t;
		[weak owedRestartDue];
	}];
}

- (void)owedRestartDue
{
	self.owedTimer = nil;
	if (!self.restartOwed && !self.daemonOld)
		return;
	/* Inside a wait for a daemon to stop or start: not now. */
	if (self.waiting > 0) {
		[self armOwedRestart:1.0];
		return;
	}
	/*
	 * A login daemon's lines are read on the watch timer, up to two
	 * seconds late, so read what it has said before deciding: a game
	 * that came back may be in it, and a game that left again rearms
	 * the timer.
	 */
	if ([self daemonElsewhere])
		[self readAgentLog];
	/* Asked again, since the daemon may have been replaced meanwhile. */
	self.daemonOld = self.daemonOld && [self loginDaemonOutdated];
	if (!self.restartOwed && !self.daemonOld)
		return;
	if (self.clientConnected && self.daemonOld)
		[self say:@"the login daemon is still the one from before the "
		    "update, and is restarted a few seconds after the game "
		    "lets go of the wheel\n"];
	if (self.clientConnected || self.owedTimer != nil)
		return;
	/*
	 * A login daemon launchd is starting again is neither ours nor yet
	 * there, and daemonSettingsChanged would find nothing to restart and
	 * leave the debt for the next game. Asked again shortly instead.
	 */
	if ([self loginEnabled] && !(self.daemon != nil &&
	    self.daemon.isRunning) && ![self daemonElsewhere]) {
		[self armOwedRestart:2.0];
		return;
	}
	/*
	 * Once for each time this application is run, whatever comes back. The
	 * item and the settings file have both been written by now, so this
	 * brings a setting that was owed as well.
	 */
	if (self.daemonOld) {
		self.daemonOld = NO;
		[self forgetOwedRestart];
		[self restartLoginDaemon:@"the login daemon was from before the "
		    "update, and has been restarted\n"];
		return;
	}
	[self daemonSettingsChanged];
}

/*
 * No setting is owed a restart once the daemon has been started or stopped by
 * hand, or has taken it. One that an update left running still is, for all a
 * setting can tell.
 */
- (void)forgetOwedRestart
{
	[self.owedTimer invalidate];
	self.owedTimer = nil;
	if (self.daemonOld)
		[self armOwedRestart:OWED_RESTART_SECS];
	self.restartOwed = NO;
	self.owedLoginArgs = nil;
	[[NSUserDefaults standardUserDefaults]
	    removeObjectForKey:OWED_ARGS_KEY];
	[[NSUserDefaults standardUserDefaults] removeObjectForKey:OWED_KEY];
}

/*
 * A login daemon's owed restart outlives this application: the plist was
 * rewritten at the pick, so after a quit nothing else would tell that the
 * running job is still on the old arguments, and it kept them until the next
 * login. Our own daemon stops with us, so only the login one is kept.
 */
- (void)resumeOwedRestart
{
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
	NSArray *a = [ud arrayForKey:OWED_ARGS_KEY];

	if (![ud boolForKey:OWED_KEY])
		return;
	if (![self loginEnabled]) {
		[self forgetOwedRestart];
		return;
	}
	self.restartOwed = YES;
	self.owedLoginArgs = a;
	[self armOwedRestart:OWED_RESTART_SECS];
}

- (void)waitFor:(NSTask *)t
{
	self.waiting++;
	[t waitUntilExit];
	self.waiting--;
}

- (void)daemonSettingsChanged
{
	BOOL mine = self.daemon != nil && self.daemon.isRunning;
	BOOL elsewhere = !mine && [self daemonElsewhere];
	BOOL reloads, written, kept = NO;
	NSArray *was = nil;

	written = [self writeSettings];
	if (!written)
		[self say:@"could not write the settings file\n"];
	/*
	 * A login daemon's lines are read every two seconds, so read what it
	 * has said first: whether it reloads and whether a game is on it
	 * decide everything below.
	 */
	if (elsewhere)
		[self readAgentLog];

	/*
	 * What the login job was started with, read before the plist is
	 * rewritten over it. It is the only record of a launchd daemon's own
	 * arguments, and the question below needs it.
	 */
	if ([self loginEnabled]) {
		was = [[NSDictionary dictionaryWithContentsOfFile:
		    [self agentPath]] objectForKey:@"ProgramArguments"];
		kept = ![self writeLoginAgent];
	}

	/* Nothing is running, so the plist above was the whole job. */
	if (!mine && !elsewhere)
		return;

	/*
	 * A daemon that reads the file again on a signal takes the change at
	 * once, under a game that is driving, with no restart and nothing
	 * owed. Our own is run with the file whenever it was started by this
	 * build; the login one says so in its endpoint file, or, from 0.4.5,
	 * in its log.
	 */
	reloads = mine ? [self.daemonArgs containsObject:@"-c"] :
	    ([self endpointReloads] || self.logSaysReloads);
	/* Not from a file that could not be written: it holds the old ones. */
	if (reloads && written && [self signalReload:mine]) {
		[self forgetOwedRestart];
		[self say:@"the daemon took the new settings\n"];
		return;
	}

	/*
	 * A restart costs the wheel its input for as long as it takes: the
	 * outgoing daemon closes it on the way out and the incoming one opens
	 * it again on its first acquire, and with it shut the firmware rests
	 * both pedals at maximum. So it is worth doing only when it would
	 * change what the daemon restates, which picking the row that is
	 * already ticked does not.
	 *
	 * Both kinds of daemon can be asked. Our own child kept its argument
	 * list in memory; a login job left its own on disk, which is where
	 * migrateLoginAgent reads it from for the same purpose. Asking only
	 * the child meant confirming a setting by clicking the row that
	 * already carried the tick took the wheel away for the length of a
	 * restart, which is the exact cost this test exists to avoid.
	 */
	if (mine && [[self daemonArguments] isEqualToArray:self.daemonArgs]) {
		[self forgetOwedRestart];
		return;
	}
	if (self.restartOwed && self.owedLoginArgs != nil)
		was = self.owedLoginArgs;
	/*
	 * A login daemon that does not reload is one from before this
	 * release, whose plist was rewritten at launch and so no longer says
	 * what it runs with: restarted whatever the plist says, once, and the
	 * one that comes back reloads.
	 */
	if (elsewhere && !reloads)
		was = nil;
	if (elsewhere && was != nil &&
	    [was isEqualToArray:[self loginArguments]]) {
		[self forgetOwedRestart];
		return;
	}

	/*
	 * Not while a game holds the wheel. The restart is owed instead and
	 * made when the game lets go, see noteDaemonLine: until then a
	 * rotation or a spring is on the wheel through crossover-wheelctl, and
	 * the strength and the rev lights wait. Without it they waited for the
	 * next time anything restarted the daemon, which could be days.
	 */
	if (self.clientConnected && ![self daemonForeign]) {
		if (!self.restartOwed)
			self.owedLoginArgs = was;
		self.restartOwed = YES;
		/*
		 * Kept across a quit for a login daemon, with what it runs on
		 * when that is known; one that does not reload is restarted
		 * whatever it runs on, so nothing more is needed for it.
		 */
		if (elsewhere) {
			[[NSUserDefaults standardUserDefaults] setBool:YES
			    forKey:OWED_KEY];
			if (self.owedLoginArgs != nil)
				[[NSUserDefaults standardUserDefaults]
				    setObject:self.owedLoginArgs
				    forKey:OWED_ARGS_KEY];
		}
		[self say:@"the new settings reach the daemon a few seconds "
		    "after the game lets go of the wheel\n"];
		return;
	}
	[self forgetOwedRestart];

	/*
	 * A daemon launchd is running is not ours to terminate, and this used
	 * to give up here without a word.
	 *
	 * That is the case Start at login produces, which is the mode the
	 * README recommends: self.daemon is nil for the whole life of the
	 * application, so only the plist was rewritten and the running daemon
	 * kept the value it was started with. crossover-wheelctl had already
	 * put the wheel where the person asked, so the setting appeared to
	 * take, right up until the daemon restated the old one on the next
	 * hello or the next replug, with the menu still showing the tick
	 * against a number the wheel was no longer at.
	 *
	 * Booted out and bootstrapped again, which is the pair toggleLogin
	 * uses and the only one that re-reads the plist. kickstart was the
	 * first attempt and does not: launchctl(1) gives it as "run the
	 * specified service immediately, regardless of its configured launch
	 * conditions", with -k killing the running instance first, and a
	 * loaded job's arguments live in launchd rather than on disk. So it
	 * restarted the daemon with the old value and that daemon then stated
	 * the old rotation to the wheel, undoing what crossover-wheelctl had
	 * just set: worse than doing nothing, which at least left the wheel
	 * where the person put it until the next replug.
	 */
	if (elsewhere) {
		if ([self daemonForeign]) {
			[self say:@"a daemon started outside this application "
			    "has the wheel, so it keeps the settings it was "
			    "started with until it is restarted\n"];
			return;
		}
		/* Loaded again, it would run on what the item says still. */
		if (kept) {
			[self say:@"the login item could not be changed from "
			    "this copy of the application, so the login "
			    "daemon keeps the settings it has\n"];
			return;
		}
		[self restartLoginDaemon:@"the login daemon was restarted with "
		    "the new setting\n"];
		return;
	}

	self.daemonWanted = NO;
	[self.daemon terminate];
	[self waitFor:self.daemon];
	[self startDaemon];
}

#pragma mark - the setup window

/*
 * Which of the two jobs this window is doing, said in the window and not only
 * in the row that opened it. An update arrives here from a row that reads as
 * an order already given, so a window that asks which bottle the game is in
 * and offers Install reads as though pressing the row did nothing.
 *
 * The list is disabled while it is an update, because the run covers every
 * bottle named on the first line and a live selector beside that would be
 * saying otherwise. Set up in the menu is still the way into any other
 * bottle.
 */
- (void)syncSetupMode
{
	BOOL update = self.pendingBottles.count > 0;

	if (self.setup == nil)
		return;

	self.headline.stringValue = update ?
	    [NSString stringWithFormat:@"Update the install in %@",
	    [self.pendingBottles componentsJoinedByString:@", "]] :
	    @"Which CrossOver bottle is the game in?";
	self.subhead.stringValue = update ?
	    @"Each of them gets this application's proxy and settings, and "
	    "keeps its own hidraw setting." :
	    @"The proxy and the settings the wheel needs go into that bottle. "
	    "Nothing outside it is touched.";
	self.install.title = update ? @"Update" : @"Install";
	self.bottles.enabled = !update;
	self.hidraw.hidden = update;
	self.hidrawNote.hidden = update;

	/*
	 * The one place the button is enabled or disabled, because a window can
	 * be built at any point in a run.
	 */
	self.install.enabled = !self.installing;
}

/*
 * The menu's own way in, which is a first install and not an update. What the
 * proxy row left in pendingBottles was that row's intent, and somebody
 * pressing this one is saying which bottle themselves.
 */
- (void)openSetup:(id)sender
{
	(void)sender;

	self.pendingBottles = nil;
	[self showSetup];
}

- (void)showSetup
{
	if (self.setup != nil) {
		/* A bottle may have been made since this was last opened. */
		[self.bottles removeAllItems];
		[self.bottles addItemsWithTitles:[self findBottles]];
		[self selectPendingBottle];
		[self syncSetupMode];
		[NSApp activateIgnoringOtherApps:YES];
		[self.setup makeKeyAndOrderFront:nil];
		return;
	}

	NSWindow *w = [[NSWindow alloc]
	    initWithContentRect:NSMakeRect(0, 0, 620, 460)
	    styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
	    NSWindowStyleMaskResizable)
	    backing:NSBackingStoreBuffered defer:NO];
	w.title = @"crossover-wheel";
	w.delegate = self;
	w.releasedWhenClosed = NO;
	w.titlebarAppearsTransparent = NO;
	w.minSize = NSMakeSize(520, 380);

	/*
	 * A material behind the content rather than a flat fill. macOS draws
	 * its own current look into this, so the window follows whatever the
	 * system does rather than whatever was fashionable when it was
	 * written, which is the complaint that prompted it.
	 */
	NSVisualEffectView *bg = [[NSVisualEffectView alloc]
	    initWithFrame:w.contentView.bounds];
	bg.material = NSVisualEffectMaterialWindowBackground;
	bg.blendingMode = NSVisualEffectBlendingModeBehindWindow;
	bg.state = NSVisualEffectStateFollowsWindowActiveState;
	bg.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
	w.contentView = bg;

	NSView *v = w.contentView;

	/*
	 * Every colour here is a semantic one rather than a literal. The log
	 * view was left at its default, which is black on white, and on a
	 * machine in dark mode that is black text the reader cannot see. A
	 * system colour is two values, and macOS picks the right one.
	 */
	self.headline = [NSTextField labelWithString:@""];
	self.headline.font = [NSFont systemFontOfSize:[NSFont systemFontSize]
	    weight:NSFontWeightSemibold];
	/*
	 * Wider than the question it used to hold, and truncating, because in
	 * update mode this line is as long as the bottle names somebody gave
	 * their bottles. It clears the button, which starts at 486 on the row
	 * below.
	 */
	self.headline.frame = NSMakeRect(24, 408, 572, 22);
	self.headline.lineBreakMode = NSLineBreakByTruncatingTail;
	[v addSubview:self.headline];

	self.bottles = [[NSPopUpButton alloc]
	    initWithFrame:NSMakeRect(24, 372, 340, 26) pullsDown:NO];
	[self.bottles addItemsWithTitles:[self findBottles]];
	[self selectPendingBottle];
	[v addSubview:self.bottles];

	self.install = [NSButton buttonWithTitle:@"Install"
	    target:self action:@selector(runInstall:)];
	self.install.frame = NSMakeRect(486, 370, 110, 32);
	self.install.bezelStyle = NSBezelStyleRounded;
	self.install.keyEquivalent = @"\r";
	[v addSubview:self.install];

	self.subhead = [NSTextField labelWithString:@""];
	self.subhead.frame = NSMakeRect(24, 344, 560, 18);
	self.subhead.font = [NSFont
	    systemFontOfSize:[NSFont smallSystemFontSize]];
	self.subhead.textColor = [NSColor secondaryLabelColor];
	self.subhead.lineBreakMode = NSLineBreakByTruncatingTail;
	[v addSubview:self.subhead];

	/*
	 * On by default, because with hidraw on the wheel has been measured
	 * missing from the bottle entirely (RESEARCH.md A25). Turned off it
	 * passes --keep-hidraw, and install.sh then leaves the setting alone
	 * rather than writing a 0 over whatever CrossOver's own settings
	 * window put there. It is the whole bottle either way, which is why
	 * the row is here to be turned off rather than done silently.
	 *
	 * Hidden for an update, which always passes --keep-hidraw. An update
	 * used to read it like an install, and it comes up ticked whenever
	 * the window is built, so pressing Update turned hidraw off in every
	 * bottle it covered, including one somebody had kept it on in.
	 */
	self.hidraw = [NSButton checkboxWithTitle:
	    @"Turn hidraw off in this bottle" target:nil action:NULL];
	self.hidraw.frame = NSMakeRect(24, 306, 420, 20);
	self.hidraw.state = NSControlStateValueOn;
	[v addSubview:self.hidraw];

	NSTextField *l3 = [NSTextField labelWithString:
	    @"With hidraw on, the wheel has been measured missing from the "
	    "bottle."];
	l3.frame = NSMakeRect(42, 286, 540, 16);
	l3.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
	l3.textColor = [NSColor secondaryLabelColor];
	[v addSubview:l3];
	self.hidrawNote = l3;

	NSScrollView *sc = [[NSScrollView alloc]
	    initWithFrame:NSMakeRect(24, 24, 572, 254)];
	sc.hasVerticalScroller = YES;
	sc.borderType = NSNoBorder;
	sc.drawsBackground = YES;
	sc.backgroundColor = [NSColor textBackgroundColor];
	sc.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
	sc.wantsLayer = YES;
	sc.layer.cornerRadius = 8;

	self.out = [[NSTextView alloc] initWithFrame:sc.contentView.bounds];
	self.out.editable = NO;
	self.out.drawsBackground = YES;
	self.out.backgroundColor = [NSColor textBackgroundColor];
	self.out.textColor = [NSColor labelColor];
	self.out.font = [NSFont monospacedSystemFontOfSize:11
	    weight:NSFontWeightRegular];
	self.out.textContainerInset = NSMakeSize(8, 8);
	self.out.autoresizingMask = NSViewWidthSizable;
	sc.documentView = self.out;
	[v addSubview:sc];

	self.setup = w;
	[self syncSetupMode];
	[w center];
	[NSApp activateIgnoringOtherApps:YES];
	[w makeKeyAndOrderFront:nil];

	if (self.logBuf.length > 0)
		[self.out.textStorage appendAttributedString:
		    [[NSAttributedString alloc] initWithString:self.logBuf
		    attributes:@{
			NSForegroundColorAttributeName : [NSColor labelColor],
			NSFontAttributeName : self.out.font }]];

	if ([self findBottles].count == 0) {
		/*
		 * Say where it looked. An empty list means either there are no
		 * bottles or this could not read the folder, and those need
		 * different answers from the person reading it.
		 */
		[self say:[NSString stringWithFormat:
		    @"No CrossOver bottles found in:\n  %@\n\n"
		    "If your bottles are there, macOS may be refusing this app "
		    "access to the folder: look in System Settings, Privacy "
		    "and Security, Files and Folders. If they are on another "
		    "drive, connect it. If there are none yet, make one in "
		    "CrossOver and install the game into it first.\n",
		    [self bottleRoot]]];
	} else if (self.pendingBottles.count > 0) {
		[self say:[NSString stringWithFormat:
		    @"Ready. Press Update to bring %@ up to date.\n\n",
		    [self.pendingBottles componentsJoinedByString:@", "]]];
	} else {
		[self say:@"Ready. Pick the bottle your game is in and press "
		    "Install.\n\n"];
	}
}

/*
 * Everything the installer does is install.sh's, run from Resources so it
 * finds the binaries, the man pages and the proxy beside itself exactly as it
 * does from an extracted release.
 *
 * One bottle, and done says how it ended. The bottle is a parameter because
 * an update covers every bottle whose proxy is old, and those go one after
 * another rather than together: the script runs CrossOver's wine to write the
 * bottle's registry, and two of those against the same CrossOver at once is a
 * wineserver race nobody should have to debug.
 */
- (void)installInto:(NSString *)bottle keepHidraw:(BOOL)keep
    then:(void (^)(int st))done
{
	NSTask *t = [[NSTask alloc] init];
	NSPipe *p = [NSPipe pipe];
	NSMutableArray<NSString *> *args;
	NSMutableDictionary *env =
	    [[[NSProcessInfo processInfo] environment] mutableCopy];
	NSError *err = nil;

	env[@"BOTTLE_ROOT"] = [self bottleRoot];
	/*
	 * The bottle and nothing else. The command line tools are not this
	 * application's business: it carries the daemon it runs, so a person
	 * who only ever uses the menu bar never needs anything on their PATH.
	 * install.sh is still there for anyone who wants them.
	 */
	t.executableURL = [NSURL fileURLWithPath:@"/bin/sh"];
	args = [@[ [self resource:@"install.sh"],
	    @"-b", bottle,
	    @"--no-binaries", @"--no-app" ] mutableCopy];
	if (keep)
		[args addObject:@"--keep-hidraw"];
	t.arguments = args;
	t.environment = env;
	t.currentDirectoryURL = [NSURL fileURLWithPath:
	    [[NSBundle mainBundle] resourcePath]];
	t.standardOutput = p;
	t.standardError = p;

	__weak __typeof__(self) weak = self;
	dispatch_semaphore_t all = dispatch_semaphore_create(0);

	p.fileHandleForReading.readabilityHandler = ^(NSFileHandle *fh) {
		NSData *d = fh.availableData;

		if (d.length == 0) {	/* end of file, see startDaemon */
			fh.readabilityHandler = nil;
			(void)dispatch_semaphore_signal(all);
			return;
		}

		NSString *s = [[NSString alloc] initWithData:d
		    encoding:NSUTF8StringEncoding];
		dispatch_async(dispatch_get_main_queue(), ^{
			[weak say:s];
		});
	};

	t.terminationHandler = ^(NSTask *task) {
		int st = task.terminationStatus;

		/*
		 * What it said comes on another thread than its end does, and
		 * "read what it said above" has to come below it. A second at
		 * most, for something it left running with its output open.
		 */
		(void)dispatch_semaphore_wait(all, dispatch_time(
		    DISPATCH_TIME_NOW, (int64_t)NSEC_PER_SEC));
		dispatch_async(dispatch_get_main_queue(), ^{
			done(st);
		});
	};

	if (![t launchAndReturnError:&err]) {
		[self say:[NSString stringWithFormat:@"cannot run the "
		    "installer: %@\n", err.localizedDescription]];
		done(-1);
	}
}

/*
 * Each bottle in turn, stopping at the first that fails. install.sh stops at
 * the first thing it cannot verify and says what it was, and going on to the
 * next bottle from there would only bury it.
 */
- (void)installQueue:(NSArray<NSString *> *)bottles at:(NSUInteger)i
    keepHidraw:(BOOL)keep
{
	__weak __typeof__(self) weak = self;

	/* Which bottle a block of output belongs to, when there are several. */
	if (bottles.count > 1)
		[self say:[NSString stringWithFormat:@"\n== %@ ==\n",
		    bottles[i]]];

	[self installInto:bottles[i] keepHidraw:keep then:^(int st) {
		if (st == 0 && i + 1 < bottles.count) {
			[weak installQueue:bottles at:i + 1 keepHidraw:keep];
			return;
		}
		[weak installFinished:st of:bottles
		    untried:[bottles subarrayWithRange:
		    NSMakeRange(i + 1, bottles.count - i - 1)]];
	}];
}

- (void)installFinished:(int)st of:(NSArray<NSString *> *)bottles
    untried:(NSArray<NSString *> *)untried
{
	self.installing = NO;
	if (st == 0) {
		[[NSUserDefaults standardUserDefaults]
		    setBool:YES forKey:@"installedOnce"];
		/*
		 * These have been done, so the next press of this button is
		 * whatever the list says again. The row may have named others
		 * while this ran, and those are still to do: dropped, that
		 * press was an install into the bottle the list showed, which
		 * turns off a hidraw an update leaves alone.
		 */
		NSMutableArray<NSString *> *left = [NSMutableArray array];

		for (NSString *b in self.pendingBottles)
			if (![bottles containsObject:b])
				[left addObject:b];
		self.pendingBottles = left;
	}

	/*
	 * The commonest failure is macOS refusing this app access to
	 * CrossOver.app, which the script explains in its own output, so
	 * repeating it here would be noise. What this adds is what to do next,
	 * naming the button as it currently reads.
	 *
	 * It used to promise that nothing had been left half done, and that is
	 * not the script's promise to make. install.sh orders its work so that
	 * the bottle's own configuration is written last and says so, but the
	 * two files it copies into system32 go before the registry override,
	 * and that step runs CrossOver's wine and can fail on its own: an
	 * expired trial, a bottle wanting an upgrade, a wineserver from another
	 * version holding the registry. Running it again is the answer to all
	 * of them, and telling somebody nothing had changed when the proxy is
	 * already in their bottle is the kind of wrong that sends them looking
	 * somewhere else.
	 */
	BOOL running = (self.daemon != nil && self.daemon.isRunning) ||
	    [self daemonElsewhere];

	[self say:st == 0 ? (running ? @"\nDone. Start your game.\n" :
	    @"\nDone. Start the daemon from the menu bar, then start your "
	    "game.\n") :
	    [NSString stringWithFormat:
	    @"\nThat did not work. Read what it said above. Nothing was left "
	    "in a state a second run will not put right, so fix what it names "
	    "and press %@ again.\n", self.install.title]];

	/*
	 * And what did not happen. Stopping at the first failure leaves the
	 * bottles after it as they were, and somebody who pressed one button
	 * for all of them has no other way to know which those are.
	 */
	if (untried.count > 0)
		[self say:[NSString stringWithFormat:@"Not tried: %@\n",
		    [untried componentsJoinedByString:@", "]]];
	[self refresh];
	[self syncSetupMode];
}

- (void)runInstall:(id)sender
{
	(void)sender;

	if (self.downloading) {
		[self say:@"\nThis application is being updated and is about "
		    "to close. Install once it has started again.\n"];
		return;
	}

	NSArray<NSString *> *targets = self.pendingBottles;
	/*
	 * An update leaves each bottle's hidraw setting as that bottle has
	 * it, so only an install asks the box, and an update hides it. Read
	 * once, before the run: the window can be switched to the other job
	 * while a queue goes, and the rest of that queue must not be done
	 * differently from the bottles already done.
	 */
	BOOL keep = targets.count > 0 ||
	    self.hidraw.state != NSControlStateValueOn;

	/*
	 * What the press is for: the bottles the proxy row named, or else the
	 * one the list is showing. Nothing selected and nothing named is a
	 * machine with no bottles this could read, which is the one case where
	 * there is nothing to run at all.
	 */
	if (targets.count == 0) {
		NSString *pick = self.bottles.titleOfSelectedItem;

		if (pick == nil) {
			[self say:@"There is no bottle to install into.\n"];
			return;
		}
		targets = @[ pick ];
	}

	self.installing = YES;
	[self syncSetupMode];
	[self say:@"\n"];
	[self installQueue:targets at:0 keepHidraw:keep];
}

- (void)say:(NSString *)s
{
	if (s.length == 0)
		return;

	/*
	 * Kept whether or not a window is open to show it. Everything the
	 * daemon prints used to go straight into the setup window's text view,
	 * which does not exist once that window is closed, so a person running
	 * from the menu bar had no log at all and no way to send one. Every
	 * real diagnosis in this project came out of a log somebody mailed.
	 *
	 * Bounded, because this runs for as long as the application does and
	 * the daemon is talkative under -v. The oldest half goes.
	 */
	if (self.logBuf == nil)
		self.logBuf = [NSMutableString string];
	[self.logBuf appendString:s];
	if (self.logBuf.length > LOG_MAX)
		[self.logBuf deleteCharactersInRange:
		    NSMakeRange(0, self.logBuf.length - LOG_KEEP)];

	if (self.out == nil)
		return;

	/*
	 * Appending through the storage keeps the view's typing attributes,
	 * which do not include a colour, so anything added this way falls
	 * back to black. Say the colour with the text.
	 */
	NSDictionary *attrs = @{
		NSForegroundColorAttributeName : [NSColor labelColor],
		NSFontAttributeName : self.out.font,
	};

	[self.out.textStorage appendAttributedString:
	    [[NSAttributedString alloc] initWithString:s attributes:attrs]];

	/*
	 * And bounded the same way as the buffer above, for the same reason it
	 * gives: this runs for as long as the application does and the daemon
	 * is talkative under -v. Only the view was left to grow, and the window
	 * is open by default on a first run, so an evening's driving put tens
	 * of thousands of attributed strings into one text storage.
	 */
	if (self.out.textStorage.length > LOG_MAX)
		[self.out.textStorage deleteCharactersInRange:
		    NSMakeRange(0, self.out.textStorage.length - LOG_KEEP)];

	[self.out scrollRangeToVisible:
	    NSMakeRange(self.out.string.length, 0)];
}

- (void)windowWillClose:(NSNotification *)n
{
	(void)n;
	self.setup = nil;
	self.out = nil;
}

/*
 * Onto the clipboard rather than into a window, because the useful thing to do
 * with this log is paste it into a mail to somebody who can read it.
 */
- (void)copyLog:(id)sender
{
	(void)sender;
	NSPasteboard *pb = [NSPasteboard generalPasteboard];
	NSString *log = self.logBuf;

	if (log.length == 0) {
		[self note:@"There is nothing in the log yet. It fills up "
		    "while the daemon is running."];
		return;
	}

	/*
	 * Counted by the line ends there are rather than by the pieces between
	 * them. A log that does not end in a newline, which is every log the
	 * daemon is part way through a line of, has one more piece than it has
	 * lines, and subtracting one for the empty tail that is not there
	 * reported one line short.
	 */
	NSUInteger lines = [[log componentsSeparatedByString:@"\n"] count];

	/* The piece after the last newline is a line only when there is one. */
	if ([log hasSuffix:@"\n"])
		lines--;

	[pb clearContents];
	[pb setString:log forType:NSPasteboardTypeString];
	[self note:[NSString stringWithFormat:@"%lu lines copied. Paste them "
	    "into a mail.", (unsigned long)lines]];
}

#pragma mark - updates

/*
 * Asks the releases API what the newest version is, and can install it.
 *
 * The download it fetches carries no quarantine flag, because that is set by
 * whatever downloads a file and this is not a browser. So an update installed
 * here needs neither the Open Anyway nor the drag-to-Applications the first
 * install did. That is the whole reason for doing it in place rather than
 * opening the releases page.
 */
- (void)checkForUpdates:(id)sender
{
	(void)sender;

	/*
	 * At the click, and not only when the answer is there to be shown:
	 * macOS decides whether to grant this, and goes by what the person
	 * has just done.
	 */
	[NSApp activateIgnoringOtherApps:YES];
	[self lookForUpdate:YES];
}

/*
 * The automatic check: at every launch, when it is switched on, and then
 * whenever a day has passed since the last one that was answered. On unless
 * somebody turns it off, because that is what every release before the option
 * did at launch. Off, nothing here asks the network anything by itself, and
 * "Check for updates" still answers when asked.
 *
 * It never puts up a dialog. It did, out of nowhere and with some other
 * application in front, where it could stay unseen, and a check by hand had
 * no answer either until it was closed. What it finds is a row in the menu
 * and a mark on the icon, and the dialog is for whoever presses the row.
 *
 * The day is measured on the wall clock, so a machine that sleeps is checked
 * when it wakes and the hour comes round rather than a day of running time
 * later. A clock set back counts as a day having passed, so one wrong date
 * cannot stop the checks for good.
 */
- (BOOL)autoUpdate
{
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];

	if ([ud objectForKey:AUTO_UPDATE_KEY] == nil)
		return YES;

	return [ud boolForKey:AUTO_UPDATE_KEY];
}

/*
 * The time of the last answer is forgotten first, so that a check that fails
 * is made again at the next hour. One that failed at launch used to wait until
 * a day after the last one that had worked, and a launch at login can come
 * before the network does.
 */
- (void)autoLookForUpdate
{
	self.lastAnswer = 0;
	[self lookForUpdate:NO];
}

- (void)autoUpdateDue
{
	double since = (double)time(NULL) - self.lastAnswer;

	if (![self autoUpdate])
		return;
	if (since >= 0 && since < UPDATE_DAY_SECS)
		return;
	[self autoLookForUpdate];
}

/* Whether the menu and the icon say that there is a new version. */
- (BOOL)updateOffered
{
	return self.offeredVersion != nil && [self autoUpdate];
}

- (void)toggleAutoUpdate:(id)sender
{
	BOOL on = ![self autoUpdate];

	(void)sender;
	[[NSUserDefaults standardUserDefaults] setBool:on
	    forKey:AUTO_UPDATE_KEY];
	[self refresh];
	/* Look now: what a check found before this launch is not kept. */
	if (on)
		[self autoLookForUpdate];
}

/*
 * A version with any leading v taken off, so that the two sides can be
 * compared at all.
 *
 * The releases API answers with the tag, which is "v0.1.43". The bundle
 * carries the same tag with the v already stripped, because the makefile
 * strips it on the way into CFBundleShortVersionString. Comparing the two
 * literally was therefore never equal, whatever version was installed, so the
 * application announced an update every time it started and "Check for
 * updates" never once said it was up to date.
 */
static NSString *
version_number(NSString *v)
{
	if (v == nil)
		return @"";
	if ([v hasPrefix:@"v"])
		return [v substringFromIndex:1];

	return v;
}

/*
 * What an answer leaves behind, whoever asked: the time, since a check by hand
 * is the day's check as well, and the version to offer. One that failed changes
 * neither.
 *
 * A build that carries no version, or the makefile's fallback for one, cannot
 * be compared against anything: it is a source build rather than an out of
 * date release, and offering it an update is noise about something that is not
 * wrong. Asked directly it still answers.
 */
- (void)noteAnswer:(NSString *)latest mine:(NSString *)mine
{
	NSString *v = version_number(mine);

	if (latest.length == 0)
		return;

	self.lastAnswer = (double)time(NULL);
	if (v.length == 0 || [v isEqualToString:@"0"] ||
	    [v isEqualToString:version_number(latest)])
		self.offeredVersion = nil;
	else
		self.offeredVersion = latest;
	[self refresh];
}

/*
 * What the network brings is dealt with from the main run loop in its default
 * mode, rather than from the main queue as everything else here is.
 *
 * A dialog put up from a main queue block leaves the main queue unserviced
 * until it is closed, and with it the daemon's restart and its log. And a
 * dialog that is already up runs the main queue but not the default mode, so
 * this waits until it is closed rather than landing on top of it. An update
 * has to: it ends by quitting, which macOS refuses while a dialog is up.
 *
 * NSTask's wait runs the default mode too, so while the menu waits for a task
 * this is put off as well: a dialog opened there stopped the daemon being
 * restarted until somebody answered it, and an update that quit there left the
 * restart half done.
 *
 * CFRunLoop rather than NSRunLoop, because this is called on the session's
 * thread and only the former is documented as safe there, and CFRunLoopWakeUp
 * because a block queued this way does not wake the run loop by itself.
 */
- (void)afterDialogs:(void (^)(void))block
{
	CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopDefaultMode, ^{
		if (self.waiting == 0) {
			block();
			return;
		}
		(void)[NSTimer scheduledTimerWithTimeInterval:1.0 repeats:NO
		    block:^(NSTimer *t) {
			(void)t;
			[self afterDialogs:block];
		}];
	});
	CFRunLoopWakeUp(CFRunLoopGetMain());
}

/*
 * What an answer holds under a key, or nil when it is missing or of another
 * kind. The answer comes from the network, and an object of another kind taken
 * for a string or a list ends the application.
 */
static id
member(id from, NSString *key, Class kind)
{
	id v = [from isKindOfClass:[NSDictionary class]] ?
	    [from objectForKey:key] : nil;

	return [v isKindOfClass:kind] ? v : nil;
}

/*
 * Quiet when it runs by itself and talkative when a person asks. Telling
 * somebody they are up to date is an answer to a question; saying it unprompted
 * every time the application starts is noise, and noise trains people to
 * dismiss the dialog that matters. What it finds by itself shows in the menu.
 */
- (void)lookForUpdate:(BOOL)announce
{
	NSString *mine = [[NSBundle mainBundle]
	    objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
	NSURL *api = [NSURL URLWithString:@"https://api.github.com/repos/"
	    "renaudallard/crossover-wheel/releases/latest"];
	NSURLRequest *req = [NSURLRequest requestWithURL:api
	    cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	    timeoutInterval:15];

	[[[NSURLSession sharedSession] dataTaskWithRequest:req
	    completionHandler:^(NSData *d, NSURLResponse *r, NSError *e) {
		(void)r;
		id j = d == nil ? nil : [NSJSONSerialization
		    JSONObjectWithData:d options:0 error:NULL];
		NSString *latest = member(j, @"tag_name", [NSString class]);
		NSString *dmg = nil, *sums = nil;

		for (id a in member(j, @"assets", [NSArray class])) {
			NSString *n = member(a, @"name", [NSString class]);
			NSString *u = member(a, @"browser_download_url",
			    [NSString class]);

			if (u == nil || [NSURL URLWithString:u] == nil)
				continue;
			if ([n hasSuffix:@".dmg"])
				dmg = u;
			else if ([n isEqualToString:@"SHA256SUMS"])
				sums = u;
		}
		if ([latest hasPrefix:@"v"])
			latest = [latest substringFromIndex:1];

		[self afterDialogs:^{
			[self noteAnswer:latest mine:mine];
			if (announce)
				[self takeUpdate:latest mine:mine dmg:dmg
				    sums:sums error:e];
		}];
	}] resume];
}

/*
 * The answer to a check by hand. Asked twice, the second answer can come when
 * the update has been agreed to and is being downloaded: the menu says that
 * already, and a dialog would only hold the update up until it was closed.
 */
- (void)takeUpdate:(NSString *)latest mine:(NSString *)mine
    dmg:(NSString *)dmg sums:(NSString *)sums error:(NSError *)e
{
	if (self.downloading)
		return;

	[self showUpdate:latest mine:mine dmg:dmg sums:sums error:e];
}

- (void)showUpdate:(NSString *)latest mine:(NSString *)mine
    dmg:(NSString *)dmg sums:(NSString *)sums error:(NSError *)e
{
	NSAlert *a = [[NSAlert alloc] init];

	if (latest.length == 0) {
		a.messageText = @"Could not check for updates";
		a.informativeText = e != nil ? e.localizedDescription
		    : @"The releases page did not answer with a version.";
		[a addButtonWithTitle:@"OK"];
		(void)[self ask:a];
		return;
	}

	/*
	 * String equality rather than an ordering. Versions here are always
	 * the newest tag against the one this was built from, so "different"
	 * is the only question, and comparing them numerically would need a
	 * parser for a format nothing enforces.
	 */
	if ([version_number(latest) isEqualToString:version_number(mine)]) {
		a.messageText = [NSString stringWithFormat:
		    @"Up to date (%@)", version_number(mine)];
		a.informativeText = @"This is the newest release.";
		[a addButtonWithTitle:@"OK"];
		(void)[self ask:a];
		return;
	}

	a.messageText = [NSString stringWithFormat:@"Version %@ is available",
	    latest];

	if (dmg == nil) {
		a.informativeText = [NSString stringWithFormat:
		    @"You have %@. That release has no disk image to install "
		    "from, so it has to be done by hand.", mine];
		[a addButtonWithTitle:@"Open the releases page"];
		[a addButtonWithTitle:@"Later"];
		if ([self ask:a] == NSAlertFirstButtonReturn)
			[[NSWorkspace sharedWorkspace] openURL:[NSURL
			    URLWithString:@"https://github.com/renaudallard/"
			    "crossover-wheel/releases/latest"]];
		return;
	}

	/*
	 * Never during an install into a bottle. Updating quits this
	 * application, and install.sh is running from inside it. Nor does it
	 * wait for the install to end, which would close the window on what
	 * that has just said, and never come if it hangs.
	 */
	if (self.installing) {
		a.informativeText = [NSString stringWithFormat:
		    @"You have %@. An install into a bottle is running, and "
		    "updating would close this application in the middle of "
		    "it. Check for updates again when it has finished. If it "
		    "never does, quit this application and start it again.",
		    mine];
		[a addButtonWithTitle:@"OK"];
		(void)[self ask:a];
		return;
	}

	/*
	 * Said before anything is downloaded. Updating renames a new copy into
	 * the place of this one, and where that cannot be done, on the disk
	 * image or in a folder of somebody else's, the application quit for
	 * nothing. One that macOS runs from a temporary place did not even
	 * come back.
	 */
	NSString *folder = [[[NSBundle mainBundle] bundlePath]
	    stringByDeletingLastPathComponent];

	if (![[NSFileManager defaultManager] isWritableFileAtPath:folder]) {
		a.informativeText = [NSString stringWithFormat:
		    @"You have %@. Updating replaces this copy of the "
		    "application, and nothing can be changed where it is, in "
		    "%@.\n\nDrag crossover-wheel to an Applications folder, "
		    "the one of this Mac or one in your home folder, open it "
		    "from there and check for updates again.", mine, folder];
		[a addButtonWithTitle:@"OK"];
		(void)[self ask:a];
		return;
	}

	a.informativeText = [NSString stringWithFormat:
	    @"You have %@. This will download it, check it against the "
	    "published checksum, replace this application and start it again. "
	    "A daemon this menu started stops while it happens and starts "
	    "again in whichever version comes back.\n\nThere is nothing more "
	    "to press, and the menu shows that it is downloading.", mine];
	[a addButtonWithTitle:@"Update now"];
	[a addButtonWithTitle:@"Later"];

	if ([self ask:a] == NSAlertFirstButtonReturn)
		[self downloadUpdate:dmg sums:sums];
}

static NSString *
sha256_of(NSData *d)
{
	unsigned char out[CC_SHA256_DIGEST_LENGTH];
	NSMutableString *hex = [NSMutableString string];
	unsigned i;

	CC_SHA256(d.bytes, (CC_LONG)d.length, out);
	for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++)
		[hex appendFormat:@"%02x", out[i]];

	return hex;
}

/* Every way an update can fail ends here, so the next check can offer it. */
- (void)updateFailed:(NSString *)text
{
	self.downloading = NO;
	[self note:text];
}

/*
 * Download, then check the bytes against the checksum published beside them
 * before anything is mounted or copied. The checksum comes from the same
 * place as the image, so it proves nothing about who made it: what it catches
 * is a truncated or corrupted download, which is the failure that would
 * otherwise leave a half-written application in /Applications.
 */
- (void)downloadUpdate:(NSString *)dmgURL sums:(NSString *)sumsURL
{
	self.downloading = YES;
	NSURL *u = [NSURL URLWithString:dmgURL];
	/*
	 * Which line of SHA256SUMS belongs to this download. The name the
	 * releases API gave the asset is the name the file was checksummed
	 * under, so matching on it is what makes the checksum this image's own.
	 * Any line holding ".dmg" would do while a release publishes one, and
	 * the day one publishes two the first line wins and the check fails for
	 * a download that is perfectly good.
	 */
	NSString *name = u.lastPathComponent;

	[[[NSURLSession sharedSession] dataTaskWithURL:u
	    completionHandler:^(NSData *img, NSURLResponse *r, NSError *e) {
		NSInteger status = [r isKindOfClass:[NSHTTPURLResponse class]] ?
		    ((NSHTTPURLResponse *)r).statusCode : 0;
		NSString *failed = nil;

		/* An error can bring a page of its own, which is no image. */
		if (e != nil)
			failed = e.localizedDescription;
		else if (status != 200)
			failed = [NSString stringWithFormat:
			    @"GitHub answered the download with error %ld, so "
			    "nothing was changed. Check for updates again "
			    "later.", (long)status];
		else if (img.length == 0)
			failed = @"The download was empty.";

		if (failed != nil) {
			[self afterDialogs:^{
				[self updateFailed:failed];
			}];
			return;
		}

		NSString *want = nil;

		if (sumsURL != nil) {
			NSData *sd = [NSData dataWithContentsOfURL:
			    [NSURL URLWithString:sumsURL]];
			NSString *txt = sd == nil ? nil : [[NSString alloc]
			    initWithData:sd encoding:NSUTF8StringEncoding];

			for (NSString *line in [txt
			    componentsSeparatedByString:@"\n"]) {
				/*
				 * Contains rather than ends with, because the
				 * line ending is not this application's to
				 * assume: a checksum file written on any other
				 * machine may carry a carriage return, and
				 * failing to match there would refuse an
				 * update that is perfectly good and say its
				 * checksum could not be read.
				 */
				if (name.length > 0 &&
				    ![line containsString:name])
					continue;
				if (![line containsString:@".dmg"])
					continue;
				NSArray *f = [line
				    componentsSeparatedByString:@" "];

				want = f.firstObject;
				break;
			}
		}

		/*
		 * No checksum is a refusal, not a pass.
		 *
		 * The gate used to be "if we have one and it does not match",
		 * so a release without a SHA256SUMS asset, a fetch of it that
		 * failed, or a file with no .dmg line in it, all installed the
		 * image with nothing checked. The assets are assembled by hand
		 * at release time, so a missing one is an ordinary mistake
		 * rather than an attack, and it must not be the difference
		 * between checking and not checking.
		 *
		 * The signature check further on does not cover this: it says
		 * the bundle arrived whole and calls itself this application,
		 * and an ad-hoc signature carries no authority to say who
		 * built it.
		 */
		if (want == nil) {
			NSString *why = sumsURL == nil ?
			    @"That release publishes no checksum" :
			    @"The checksum of that release could not be read";

			[self afterDialogs:^{
				[self updateFailed:[NSString stringWithFormat:
				    @"%@, so the download was not verified and "
				    "nothing was changed. Check for updates "
				    "again later, or download it yourself from "
				    "the releases page.", why]];
			}];
			return;
		}

		if (![[sha256_of(img) lowercaseString]
		    isEqualToString:[want lowercaseString]]) {
			[self afterDialogs:^{
				[self updateFailed:@"The download did not match its "
				    "published checksum. Nothing was changed."];
			}];
			return;
		}

		[self afterDialogs:^{
			[self applyUpdate:img];
		}];
	}] resume];
}

/* What update.sh says, which is all there is of an update that failed. */
- (NSString *)updateLogPath
{
	return [NSTemporaryDirectory() stringByAppendingPathComponent:
	    @"crossover-wheel-update.log"];
}

/*
 * Whether this is the application an update was to put here. update.sh opens
 * one again whatever happens, and the old one coming back looked exactly like
 * an update that had worked, until the next check offered it again.
 */
- (void)tellFailedUpdate
{
	NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
	NSString *to = [ud stringForKey:UPDATING_KEY];
	NSString *mine = [[NSBundle mainBundle]
	    objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
	NSData *d;
	NSString *said;

	if (to == nil)
		return;
	[ud removeObjectForKey:UPDATING_KEY];
	if ([to isEqualToString:mine])
		return;

	d = [NSData dataWithContentsOfFile:[self updateLogPath]];
	said = d == nil ? nil : [[NSString alloc] initWithData:d
	    encoding:NSUTF8StringEncoding];
	[self note:[NSString stringWithFormat:@"Version %@ could not be "
	    "installed, so this is still %@.\n\n%@", to, mine,
	    said.length > 0 ? said : @"The updater did not say why."]];
}

/* Mount the image, take the application out of it, and hand over the swap. */
- (void)applyUpdate:(NSData *)image
{
	NSFileManager *fm = [NSFileManager defaultManager];
	NSString *tmp = [NSTemporaryDirectory()
	    stringByAppendingPathComponent:@"crossover-wheel-update"];
	NSString *dmg = [tmp stringByAppendingPathComponent:@"update.dmg"];
	NSString *mnt = [tmp stringByAppendingPathComponent:@"mnt"];
	NSString *staged = [tmp stringByAppendingPathComponent:
	    @"crossover-wheel.app"];

	[fm removeItemAtPath:tmp error:NULL];
	[fm createDirectoryAtPath:tmp withIntermediateDirectories:YES
	    attributes:nil error:NULL];
	if (![image writeToFile:dmg atomically:YES]) {
		[self updateFailed:@"Could not write the download to disk."];
		return;
	}

	if ([self run:@"/usr/bin/hdiutil" args:@[ @"attach", @"-nobrowse",
	    @"-readonly", @"-mountpoint", mnt, dmg ]] != 0) {
		[self updateFailed:@"Could not open the downloaded disk image."];
		return;
	}

	NSError *err = nil;
	BOOL got = [fm copyItemAtPath:[mnt stringByAppendingPathComponent:
	    @"crossover-wheel.app"] toPath:staged error:&err];

	(void)[self run:@"/usr/bin/hdiutil" args:@[ @"detach", mnt, @"-quiet" ]];

	if (!got) {
		[self updateFailed:[NSString stringWithFormat:@"The "
		    "application could not be copied out of the downloaded "
		    "disk image, so nothing was changed. %@",
		    err.localizedDescription ?: @""]];
		return;
	}

	/*
	 * Two checks before anything replaces a working application, and they
	 * answer different questions.
	 *
	 * The signature, verified deeply, says the bundle arrived whole: every
	 * nested file still hashes to what the seal says it should. That is
	 * what catches a download that was truncated or tampered with in
	 * transit.
	 *
	 * The identifier says it is this application rather than some other
	 * one. A valid signature on its own proves only that somebody signed
	 * something, and ad-hoc signatures carry no authority to compare
	 * against, so the identifier is what is left to check and it is worth
	 * checking: replacing crossover-wheel with a correctly signed
	 * something-else should never be one bad URL away.
	 */
	if ([self run:@"/usr/bin/codesign" args:@[ @"--verify", @"--deep",
	    @"--strict", staged ]] != 0) {
		[self updateFailed:@"The downloaded application is not correctly "
		    "signed. Nothing was changed."];
		return;
	}

	NSBundle *nb = [NSBundle bundleWithPath:staged];
	NSString *want = [[NSBundle mainBundle] bundleIdentifier];

	if (nb == nil || ![nb.bundleIdentifier isEqualToString:want]) {
		[self updateFailed:[NSString stringWithFormat:@"The downloaded "
		    "application identifies itself as %@ rather than %@. "
		    "Nothing was changed.",
		    nb.bundleIdentifier ?: @"nothing", want]];
		return;
	}

	/*
	 * And that this macOS opens it. One that needs a newer macOS took the
	 * place of an application that worked, and could not be started.
	 */
	NSOperatingSystemVersion os =
	    [[NSProcessInfo processInfo] operatingSystemVersion];
	NSString *mine = [NSString stringWithFormat:@"%ld.%ld.%ld",
	    (long)os.majorVersion, (long)os.minorVersion,
	    (long)os.patchVersion];
	NSString *needs = [nb objectForInfoDictionaryKey:
	    @"LSMinimumSystemVersion"];

	if (needs != nil && [needs compare:mine options:NSNumericSearch] ==
	    NSOrderedDescending) {
		[self updateFailed:[NSString stringWithFormat:@"Version %@ "
		    "needs macOS %@ or later and this Mac has %@, so this "
		    "version stays. Nothing was changed.",
		    [nb objectForInfoDictionaryKey:
		    @"CFBundleShortVersionString"], needs, mine]];
		return;
	}

	NSTask *t = [[NSTask alloc] init];

	t.executableURL = [NSURL fileURLWithPath:@"/bin/sh"];
	t.arguments = @[ [self resource:@"update.sh"], staged,
	    [[NSBundle mainBundle] bundlePath],
	    [NSString stringWithFormat:@"%d", getpid()] ];
	/* What it says when it fails is told by the next launch. */
	(void)[fm createFileAtPath:[self updateLogPath] contents:nil
	    attributes:nil];
	NSFileHandle *said = [NSFileHandle fileHandleForWritingAtPath:
	    [self updateLogPath]];

	if (said != nil)
		t.standardError = said;
	if (![t launchAndReturnError:NULL]) {
		[self updateFailed:@"Could not start the updater."];
		return;
	}
	[[NSUserDefaults standardUserDefaults] setObject:
	    [nb objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?:
	    @"" forKey:UPDATING_KEY];

	/*
	 * Quitting stops the daemon this started, and nothing started it
	 * again: a game launched after an update found no daemon and had the
	 * wheel with no force feedback. Whichever copy the updater opens, the
	 * new one or the old one put back, reads this at launch.
	 */
	if (self.daemon != nil && self.daemon.isRunning)
		[[NSUserDefaults standardUserDefaults]
		    setBool:YES forKey:@"daemonBeforeUpdate"];

	[self quit:nil];
}

/* A subprocess run for its exit status alone. */
- (int)run:(NSString *)tool args:(NSArray<NSString *> *)args
{
	NSTask *t = [[NSTask alloc] init];

	t.executableURL = [NSURL fileURLWithPath:tool];
	t.arguments = args;
	t.standardOutput = [NSFileHandle fileHandleWithNullDevice];
	t.standardError = [NSFileHandle fileHandleWithNullDevice];
	if (![t launchAndReturnError:NULL])
		return -1;
	[self waitFor:t];

	return t.terminationStatus;
}

/*
 * The Quit row, an update, a Quit AppleEvent and a logout all end here. The
 * daemon we started is our child: left behind it keeps the wheel, and the next
 * launch cannot see it as its own. Its own shutdown puts the wheel in a safe
 * state, which is the whole reason to stop it and wait rather than just exit.
 *
 * Here and nowhere earlier, because macOS refuses to quit while a dialog is
 * up. The Quit row used to stop the daemon first, and then left the
 * application running without it.
 */
- (void)applicationWillTerminate:(NSNotification *)n
{
	(void)n;

	[self.watch invalidate];
	self.watch = nil;
	[self.healthy invalidate];
	self.healthy = nil;

	if (self.daemon != nil && self.daemon.isRunning) {
		self.daemonWanted = NO;
		[self.daemon terminate];
		[self waitFor:self.daemon];
	}
}

- (void)quit:(id)sender
{
	(void)sender;

	[NSApp terminate:nil];

	/* Still here, so a dialog is up. It may be behind other windows. */
	[NSApp activateIgnoringOtherApps:YES];
}

@end

int
main(void)
{
	@autoreleasepool {
		NSApplication *app = [NSApplication sharedApplication];
		T150Menu *d = [[T150Menu alloc] init];

		app.delegate = d;
		[app run];
	}

	return 0;
}
