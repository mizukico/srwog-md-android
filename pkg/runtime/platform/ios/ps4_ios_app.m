// SPDX-License-Identifier: GPL-2.0-or-later
//
// Minimal UIKit host for the iOS AOT build (I1).
//
// UIApplicationMain owns the main run loop and a UIScene creates the UIWindow. Once the window's
// root view controller exists, the scene delegate calls the generated ps4_ios_boot_guest(), which
// starts the existing guest thread. ps4_metal_screen.m then attaches its CAMetalLayer to the root
// view on the main thread when the guest calls ps4_metal_screen_init().
//
// Host paths (Documents/app0, Documents/PS4Recomp) are set here as environment variables consumed
// by the shared runtime; nothing from the build host is baked into the binary.

#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern void ps4_ios_boot_guest(int argc, char **argv);
extern void ps4_metal_screen_set_active(int active);

static int g_boot_argc;
static char **g_boot_argv;
static int g_boot_started;

// ps4_log.c installs pipe drain threads from a default-priority constructor. On iOS we want
// direct writes into Documents/PS4Recomp/logs/runtime.log so a user can export the file. Set
// PS4_SYNC_LOG early (constructor priority 101 runs before the default constructors).
__attribute__((constructor(101))) static void ps4_ios_early_log_mode(void) {
    setenv("PS4_SYNC_LOG", "1", 1);
}

static NSString *ps4_ios_documents_dir(void) {
    NSArray<NSURL *> *urls = [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory
                                                                   inDomains:NSUserDomainMask];
    if (urls.count > 0) return urls.firstObject.path;
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Documents"];
}

static void ps4_ios_mkdir(NSString *path) {
    NSError *error = nil;
    if (![[NSFileManager defaultManager] createDirectoryAtPath:path
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:&error] && error) {
        fprintf(stderr, "[ps4-ios] mkdir %s failed: %s\n", path.UTF8String,
                error.localizedDescription.UTF8String);
    }
}

static void ps4_ios_setenv_default(const char *name, NSString *value) {
    const char *current = getenv(name);
    if (current && current[0]) return; // an explicit launch environment wins
    if (value.length == 0) return;
    if (setenv(name, value.fileSystemRepresentation, 1) != 0)
        fprintf(stderr, "[ps4-ios] setenv(%s) failed: %s\n", name, strerror(errno));
}

static void ps4_ios_prepare_environment(void) {
    NSString *docs = ps4_ios_documents_dir();
    NSString *app0 = [docs stringByAppendingPathComponent:@"app0"];
    NSString *data = [docs stringByAppendingPathComponent:@"PS4Recomp"];
    NSString *logs = [data stringByAppendingPathComponent:@"logs"];
    NSString *shots = [docs stringByAppendingPathComponent:@"Screenshots"];

    ps4_ios_mkdir(app0);
    ps4_ios_mkdir(data);
    ps4_ios_mkdir(logs);
    ps4_ios_mkdir(shots);

    ps4_ios_setenv_default("PS4_APP_DIR", app0);           // /app0 root
    ps4_ios_setenv_default("PS4RECOMP_DATA_DIR", data);    // saves/settings/mnt/screenshots
    ps4_ios_setenv_default("PS4_SCREENSHOT_DIR", shots);   // runtime PNGs are user-exportable

    if (!getenv("PS4_GUEST_IMAGE")) {
        NSString *docImage = [docs stringByAppendingPathComponent:@"guest_image.bin"];
        if ([[NSFileManager defaultManager] fileExistsAtPath:docImage]) {
            setenv("PS4_GUEST_IMAGE", docImage.fileSystemRepresentation, 1);
        } else {
            // A build may put guest_image.bin next to the executable in the flat .app; the
            // runtime's own bundle discovery handles that case when the variable stays unset.
            NSString *bundleImage = [[NSBundle mainBundle] pathForResource:@"guest_image" ofType:@"bin"];
            if (bundleImage) setenv("PS4_GUEST_IMAGE", bundleImage.fileSystemRepresentation, 1);
        }
    }
}

static void ps4_ios_open_log(void) {
    NSString *logDir = [[ps4_ios_documents_dir() stringByAppendingPathComponent:@"PS4Recomp"]
        stringByAppendingPathComponent:@"logs"];
    ps4_ios_mkdir(logDir);
    NSString *logPath = [logDir stringByAppendingPathComponent:@"runtime.log"];
    int fd = open(logPath.fileSystemRepresentation, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        fprintf(stderr, "[ps4-ios] cannot open %s: %s\n", logPath.UTF8String, strerror(errno));
        return;
    }
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) close(fd);
    fprintf(stderr, "[ps4-ios] log file: %s\n", logPath.UTF8String);
}

static void ps4_ios_log_environment(void) {
    NSString *docs = ps4_ios_documents_dir();
    fprintf(stderr, "[ps4-ios] Documents: %s\n", docs.UTF8String);
    fprintf(stderr, "[ps4-ios] bundle: %s\n", [[NSBundle mainBundle] bundlePath].UTF8String);
    const char *names[] = {"PS4_APP_DIR", "PS4_GUEST_IMAGE", "PS4RECOMP_DATA_DIR", "PS4_SCREENSHOT_DIR"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        const char *value = getenv(names[i]);
        fprintf(stderr, "[ps4-ios] %s=%s\n", names[i], value ? value : "(unset)");
    }
}

@interface PS4IOSRootViewController : UIViewController
@end

@implementation PS4IOSRootViewController
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }
@end

@interface PS4IOSAppDelegate : UIResponder <UIApplicationDelegate>
@end

@interface PS4IOSSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (strong, nonatomic) UIWindow *window;
@end

@implementation PS4IOSAppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions {
    (void)launchOptions;
    application.idleTimerDisabled = YES;

    // The shared audio layer uses AudioToolbox AudioUnits; configure the session once here.
    // The actual RemoteIO/DefaultOutput switch in ps4_audioout.c is still an I2 audio task.
    NSError *error = nil;
    AVAudioSession *session = [AVAudioSession sharedInstance];
    if (![session setCategory:AVAudioSessionCategoryPlayback error:&error]) {
        fprintf(stderr, "[ps4-ios] AVAudioSession setCategory failed: %s\n",
                error.localizedDescription.UTF8String);
    }
    error = nil;
    if (![session setActive:YES error:&error]) {
        fprintf(stderr, "[ps4-ios] AVAudioSession setActive failed: %s\n",
                error.localizedDescription.UTF8String);
    }
    return YES;
}

- (UISceneConfiguration *)application:(UIApplication *)application
    configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession
                                   options:(UISceneConnectionOptions *)options {
    (void)application;
    (void)options;
    UISceneConfiguration *config =
        [[UISceneConfiguration alloc] initWithName:@"Default Configuration" sessionRole:connectingSceneSession.role];
    config.delegateClass = [PS4IOSSceneDelegate class];
    return config;
}

@end

@implementation PS4IOSSceneDelegate

- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)connectionOptions {
    (void)session;
    (void)connectionOptions;
    if (![scene isKindOfClass:[UIWindowScene class]]) return;

    UIWindowScene *windowScene = (UIWindowScene *)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
    self.window.backgroundColor = [UIColor blackColor];
    PS4IOSRootViewController *root = [[PS4IOSRootViewController alloc] init];
    root.view.backgroundColor = [UIColor blackColor];
    self.window.rootViewController = root;
    [self.window makeKeyAndVisible];

    // Boot once, after the window and its root view exist. The scene delegate methods below run
    // on the main thread; the guest itself runs on its own 64 MiB stack thread (generated main.c).
    if (!g_boot_started) {
        g_boot_started = 1;
        ps4_ios_boot_guest(g_boot_argc, g_boot_argv);
    }
}

- (void)sceneDidBecomeActive:(UIScene *)scene {
    (void)scene;
    fprintf(stderr, "[ps4-ios] scene did become active\n");
    ps4_metal_screen_set_active(1);
}

- (void)sceneWillResignActive:(UIScene *)scene {
    (void)scene;
    fprintf(stderr, "[ps4-ios] scene will resign active\n");
    ps4_metal_screen_set_active(0);
}

- (void)sceneDidEnterBackground:(UIScene *)scene {
    (void)scene;
    fprintf(stderr, "[ps4-ios] scene did enter background\n");
}

- (void)sceneWillEnterForeground:(UIScene *)scene {
    (void)scene;
    fprintf(stderr, "[ps4-ios] scene will enter foreground\n");
}

@end

int main(int argc, char **argv) {
    @autoreleasepool {
        g_boot_argc = argc;
        g_boot_argv = argv;
        ps4_ios_prepare_environment();
        ps4_ios_open_log();
        ps4_ios_log_environment();
    }
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([PS4IOSAppDelegate class]));
}
