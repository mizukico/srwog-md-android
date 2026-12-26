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
//
// Logging: stdout/stderr go to Documents/PS4Recomp/logs/runtime.log (so the user can export it
// from Files). The earliest initializer (+load / C constructor, before main and independent of
// constructor order) opens boot.log and redirects fds 1/2 directly there, so a crash between
// static constructors and main can no longer swallow the log. On top of the runtime's own lines
// this file emits [ios-probe] records: a launch header with ISO time/version/device, one device
// & data inventory probe, mem footprint probes, and t=<ms> stage marks (didFinishLaunching,
// bootGuest_start/return, sceneActive). A fatal signal is written to
// Documents/PS4Recomp/logs/crash.log with async-signal-safe write() calls by recomp_runtime.c;
// an uncaught NSException is appended there by the handler below.

#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>

#include "ps4_ios_probe.h"
#include "ps4_ios_touch_host.h"
#include "ps4_ios_gamedata_unpack.h"
#include "recomp_runtime.h"

#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach.h>
#include <mach/task_info.h>
#include <os/proc.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

extern void ps4_ios_boot_guest(int argc, char **argv);
extern void ps4_metal_screen_set_active(int active);
extern volatile int g_ps4_gnm_dump_request;
static void ps4_ios_uncaught_exception_handler(NSException *exception);

static int g_boot_argc;
static char **g_boot_argv;
static int g_boot_started;
static int g_gamedata_gate_started;
static int g_ios_app0_created_by_host;
static uint64_t g_ios_probe_t0_ms;
static _Atomic int g_ios_scene_active;
static _Atomic int g_ios_gnm_scene_state;

// Called from SceneClassifyFlip (ps4_gnm_draw.mm) on iOS after the classifier commits a scene
// state; the watcher below uses it for a `when=battle` dump flag without reading touch state.
void ps4_ios_gnm_scene_flip(int state) {
    atomic_store(&g_ios_gnm_scene_state, state);
}

// The guest_image.bin shipped beside the executable (P1/P0 baseline, CUSA04712 01.01).
#define PS4_IOS_GUEST_IMAGE_SIZE 21729280ULL
#define PS4_IOS_GUEST_IMAGE_SHA256 "cb12486a8a2042d7cbfea7c76d07f6a7fc460d6f920a1c39895b4ebbb96c9156"

static uint64_t ps4_ios_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

uint64_t ps4_ios_probe_elapsed_ms(void) {
    const uint64_t now = ps4_ios_monotonic_ms();
    return now >= g_ios_probe_t0_ms ? now - g_ios_probe_t0_ms : 0;
}

void ps4_ios_probe_log(const char *fmt, ...) {
    char message[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[ios-probe] t=%llums %s\n", (unsigned long long)ps4_ios_probe_elapsed_ms(), message);
}

// Test-only fault injection. OGMD_IOS_BOOT_FAULT is a comma-separated list of stage names
// ("pre_main", "didFinishLaunching", "bootGuest_start", "sceneActive", "metal_first_flip",
// "metal_first_presented", ...); the first time a listed stage is reached this raises SIGSEGV
// so a real device can prove boot.log/crash.log and the system .ips path. Unset by default.
static int ps4_ios_fault_requested(const char *stage) {
    const char *list = getenv("OGMD_IOS_BOOT_FAULT");
    if (!list || !list[0] || !stage) return 0;
    const size_t want = strlen(stage);
    const char *p = list;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char *q = p;
        while (*q && *q != ',') q++;
        size_t len = (size_t)(q - p);
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len == want && strncmp(p, stage, want) == 0) return 1;
        p = q;
        if (*p == ',') p++;
    }
    return 0;
}

static void ps4_ios_fault_inject(const char *stage) {
    if (!ps4_ios_fault_requested(stage)) return;
    ps4_ios_probe_log("fault_injection stage=%s action=raise(SIGSEGV) env=OGMD_IOS_BOOT_FAULT", stage);
    raise(SIGSEGV);
}

void ps4_ios_probe_stage(const char *stage) {
    ps4_ios_probe_log("stage=%s", stage ? stage : "(null)");
    ps4_ios_fault_inject(stage);
}

void ps4_ios_probe_error(const char *fmt, ...) {
    char message[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[ios-probe] ERROR t=%llums %s\n", (unsigned long long)ps4_ios_probe_elapsed_ms(), message);
}

// Actual process footprint from the kernel, not the 7.35 GB of files on disk. Low frequency:
// main, didFinishLaunching, bootGuest_start, metal_first_presented, sceneActive, memory warning.
void ps4_ios_probe_mem(const char *stage) {
    struct task_vm_info vm;
    memset(&vm, 0, sizeof vm);
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    const kern_return_t kr = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count);
    const uint64_t available = (uint64_t)os_proc_available_memory();
    const uint64_t physical = (uint64_t)[NSProcessInfo processInfo].physicalMemory;
    if (kr == KERN_SUCCESS) {
        ps4_ios_probe_log("mem stage=%s phys_footprint=%llu phys_footprintMiB=%.2f resident_size=%llu "
                          "residentMiB=%.2f virtual_size=%llu virtualGiB=%.2f available=%llu physical=%llu",
                          stage ? stage : "(null)", (unsigned long long)vm.phys_footprint,
                          (double)vm.phys_footprint / (1024.0 * 1024.0),
                          (unsigned long long)vm.resident_size,
                          (double)vm.resident_size / (1024.0 * 1024.0),
                          (unsigned long long)vm.virtual_size,
                          (double)vm.virtual_size / (1024.0 * 1024.0 * 1024.0),
                          (unsigned long long)available, (unsigned long long)physical);
    } else {
        ps4_ios_probe_error("mem stage=%s task_info_failed kr=%d available=%llu physical=%llu",
                            stage ? stage : "(null)", (int)kr, (unsigned long long)available,
                            (unsigned long long)physical);
    }
}

// A memory warning is reported by both the app-delegate callback and the notification; log at
// most one mem line per warning (they fire back to back for the same memory pressure event).
static _Atomic uint64_t g_ios_mem_warning_last_ms;
static void ps4_ios_probe_mem_warning(void) {
    const uint64_t now = ps4_ios_monotonic_ms();
    const uint64_t last = atomic_load(&g_ios_mem_warning_last_ms);
    if (last != 0 && now >= last && now - last < 500) return;
    atomic_store(&g_ios_mem_warning_last_ms, now);
    ps4_ios_probe_mem("memoryWarning");
}

static NSString *ps4_ios_documents_dir(void) {
    NSArray<NSURL *> *urls = [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory
                                                                   inDomains:NSUserDomainMask];
    if (urls.count > 0) return urls.firstObject.path;
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Documents"];
}

static NSString *ps4_ios_app0_dir(void) {
    const char *env = getenv("PS4_APP_DIR");
    if (env && env[0]) return [NSString stringWithUTF8String:env];
    return [ps4_ios_documents_dir() stringByAppendingPathComponent:@"app0"];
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

    if (![[NSFileManager defaultManager] fileExistsAtPath:app0]) g_ios_app0_created_by_host = 1;
    ps4_ios_mkdir(app0);
    ps4_ios_mkdir(data);
    ps4_ios_mkdir(logs);
    ps4_ios_mkdir(shots);

    ps4_ios_setenv_default("PS4_APP_DIR", app0);           // /app0 root
    ps4_ios_setenv_default("PS4RECOMP_DATA_DIR", data);    // saves/settings/mnt
    // Do NOT default PS4_SCREENSHOT_DIR to Documents/Screenshots: when it is set the runtime's
    // engine capture cadence reads back Metal textures and encodes PNGs on the frame path,
    // which can stall presentation. Users take system screenshots/recordings instead. A
    // developer can still export PS4_SCREENSHOT_DIR explicitly for a one-off debug capture.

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

// ---------------------------------------------------------------------------
// Diagnostics without a launch environment (a Home-screen launch cannot set one).
//
// A text file in the app's Documents (visible in Files) or a string in Info.plist
// supplies extra GNM debug switches for A/B tests on the device. Only PS4_GNM_*
// keys are accepted. Examples:
//   PS4_GNM_GPU_UPLOAD_MIN_KB=-1
//   PS4_GNM_VERIFY_GPU_UPLOAD=1
// This runs in main after the log files are open and before the runtime creates
// the renderer; every GNM option is read lazily on its first use.
// ---------------------------------------------------------------------------
static void ps4_ios_diag_apply_text(NSString *text, const char *source, int *applied) {
    if (text.length == 0) return;
    NSCharacterSet *ws = [NSCharacterSet whitespaceCharacterSet];
    NSCharacterSet *nl = [NSCharacterSet newlineCharacterSet];
    NSString *normalized = [text stringByReplacingOccurrencesOfString:@";" withString:@"\n"];
    for (NSString *raw in [normalized componentsSeparatedByCharactersInSet:nl]) {
        NSString *line = [raw stringByTrimmingCharactersInSet:ws];
        if (line.length == 0 || [line hasPrefix:@"#"]) continue;
        NSRange eq = [line rangeOfString:@"="];
        if (eq.location == NSNotFound) {
            fprintf(stderr, "[ios-diag] source=%s ignored=no_equals\n", source);
            continue;
        }
        NSString *key = [[line substringToIndex:eq.location] stringByTrimmingCharactersInSet:ws];
        NSString *value = [[line substringFromIndex:eq.location + 1] stringByTrimmingCharactersInSet:ws];
        if (![key hasPrefix:@"PS4_GNM_"] || key.length > 80 || value.length == 0) {
            fprintf(stderr, "[ios-diag] source=%s ignored key=%s (only non-empty PS4_GNM_* values are accepted)\n",
                    source, key.UTF8String);
            continue;
        }
        if (setenv(key.UTF8String, value.UTF8String, 1) == 0) {
            (*applied)++;
            fprintf(stderr, "[ios-diag] source=%s applied key=%s value=%s\n", source, key.UTF8String,
                    value.UTF8String);
        } else {
            fprintf(stderr, "[ios-diag] source=%s setenv_failed key=%s errno=%d\n", source, key.UTF8String, errno);
        }
    }
}

static void ps4_ios_apply_diag_environment(void) {
    NSString *path = [[ps4_ios_documents_dir() stringByAppendingPathComponent:@"PS4Recomp"]
        stringByAppendingPathComponent:@"diag.env"];
    NSString *text = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:NULL];
    id plist = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"OGMDGNMEnv"];
    const int has_plist = [plist isKindOfClass:[NSString class]] && [(NSString *)plist length] > 0;
    int applied = 0;
    ps4_ios_diag_apply_text(text, "Documents/PS4Recomp/diag.env", &applied);
    if (has_plist) ps4_ios_diag_apply_text((NSString *)plist, "Info.plist:OGMDGNMEnv", &applied);
    fprintf(stderr, "[ios-diag] diag_env=%s present=%d plist_env=%d applied=%d prefix=PS4_GNM_\n",
            path.UTF8String, text.length > 0 ? 1 : 0, has_plist, applied);
}

// Default-off, user-triggered GNM diagnostic: creating
//   Documents/PS4Recomp/gnm_capture_next.flag
// while the game runs arms the existing PS4_PAD_CTL dump request for the next present:
// bit 0 dumps every GPU-owned color/depth target, bit 2 traces every draw of that present
// ([gnm-trace] lines: VS/PS hashes, primitives, MRTs, viewport/scissor). DumpTargets calls
// Commit/WaitAll before reading, so this is not a synchronous-encode full pass capture. The flag
// is consumed; files go to Documents/PS4Recomp/captures/gnm_<epoch>/ and DONE is written there
// by DumpTargets when the dump has finished. Nothing is polled unless didFinishLaunching ran.
// The flag is only consumed while a UIScene is active. A manual flag arms 3000 ms after the
// scene becomes active (the time to switch back from Files and choose the attack); an optional
// `delay_ms=<0..60000>` token in the flag's text overrides it. A flag with `when=battle` waits
// (without being consumed) for the scene classifier to publish state 2, then arms once after
// 1000 ms by default. This makes a file created in Files capture the battle without timing it.
static NSString *ps4_ios_dump_flag_text(NSString *flag) {
    NSString *text = [NSString stringWithContentsOfFile:flag encoding:NSUTF8StringEncoding error:NULL];
    if (text.length == 0) return @"";
    return [text stringByReplacingOccurrencesOfString:@";" withString:@"\n"];
}

static int ps4_ios_dump_flag_is_battle(NSString *flag) {
    NSString *text = ps4_ios_dump_flag_text(flag);
    for (NSString *tok in [text componentsSeparatedByCharactersInSet:
                                      [NSCharacterSet whitespaceAndNewlineCharacterSet]])
        if ([tok isEqualToString:@"when=battle"]) return 1;
    return 0;
}

static uint64_t ps4_ios_dump_delay_ms(NSString *flag, uint64_t fallback) {
    NSString *text = ps4_ios_dump_flag_text(flag);
    if (text.length == 0) return fallback;
    for (NSString *tok in [text componentsSeparatedByCharactersInSet:
                                      [NSCharacterSet whitespaceAndNewlineCharacterSet]]) {
        if (![tok hasPrefix:@"delay_ms="]) continue;
        const char *v = tok.UTF8String + strlen("delay_ms=");
        char *end = NULL;
        const unsigned long long n = strtoull(v, &end, 10);
        if (end != v && n <= 60000) return (uint64_t)n;
    }
    return fallback;
}

static void ps4_ios_dump_poll(void) {
    static int flag_seen = 0;
    static int scheduled = 0;
    static uint64_t arm_at_ms = 0;
    static char scheduled_dir[PATH_MAX];
    static char scheduled_done[PATH_MAX];
    static unsigned long long scheduled_free = 0;
    static int scheduled_consumed = 0;
    NSString *data = [ps4_ios_documents_dir() stringByAppendingPathComponent:@"PS4Recomp"];
    NSString *flag = [data stringByAppendingPathComponent:@"gnm_capture_next.flag"];
    NSFileManager *fm = [NSFileManager defaultManager];
    const int active = atomic_load(&g_ios_scene_active);
    if (scheduled) {
        if (!active || ps4_ios_monotonic_ms() < arm_at_ms) return;
        const int env_dir = setenv("OGMD_IOS_DUMP_DIR", scheduled_dir, 1);
        const int env_done = setenv("OGMD_IOS_DUMP_DONE_FILE", scheduled_done, 1);
        if (env_dir != 0 || env_done != 0) {
            fprintf(stderr, "[ios-diag] dump_arm_failed setenv errno=%d dir=%s done=%s\n", errno,
                    scheduled_dir, scheduled_done);
            scheduled = 0;
            return;
        }
        // The request is consumed by DumpTargets at the end of the current present; it then
        // arms its render-target dump and one-present trace for the following present.
        g_ps4_gnm_dump_request |= 1 | 4;
        fprintf(stderr, "[ios-diag] dump_armed targets=1 trace=1 dir=%s done=%s free=%llu "
                "flag_consumed=%d\n", scheduled_dir, scheduled_done, scheduled_free, scheduled_consumed);
        scheduled = 0;
        return;
    }
    if (![fm fileExistsAtPath:flag]) {
        flag_seen = 0;
        return;
    }
    if (flag_seen) return;
    if (!active) return; // the user is still in Files (or another app), not in the battle screen
    const int battle_only = ps4_ios_dump_flag_is_battle(flag);
    if (battle_only && atomic_load(&g_ios_gnm_scene_state) != 2) return; // keep flag; wait for scene 2
    flag_seen = 1;
    NSString *captures = [data stringByAppendingPathComponent:@"captures"];
    ps4_ios_mkdir(captures);
    NSString *dir = [captures stringByAppendingPathComponent:
        [NSString stringWithFormat:@"gnm_%lld", (long long)[[NSDate date] timeIntervalSince1970]]];
    ps4_ios_mkdir(dir);
    NSDictionary *fs = [fm attributesOfFileSystemForPath:dir error:NULL];
    const unsigned long long free_bytes = [fs[NSFileSystemFreeSize] unsignedLongLongValue];
    const unsigned long long reserve_bytes = 512ULL << 20;
    if (free_bytes > 0 && free_bytes < reserve_bytes) {
        fprintf(stderr, "[ios-diag] dump_refused reason=low_space free=%llu reserve=%llu dir=%s "
                "flag_kept=1 (free space, delete this flag and create it again)\n",
                free_bytes, reserve_bytes, dir.UTF8String);
        return;
    }
    NSString *done = [dir stringByAppendingPathComponent:@"DONE"];
    const uint64_t delay_ms = ps4_ios_dump_delay_ms(flag, battle_only ? 1000 : 3000);
    const int unlinked = unlink(flag.fileSystemRepresentation) == 0;
    snprintf(scheduled_dir, sizeof scheduled_dir, "%s", dir.fileSystemRepresentation);
    snprintf(scheduled_done, sizeof scheduled_done, "%s", done.fileSystemRepresentation);
    scheduled_free = free_bytes;
    scheduled_consumed = unlinked;
    arm_at_ms = ps4_ios_monotonic_ms() + delay_ms;
    scheduled = 1;
    fprintf(stderr, "[ios-diag] dump_scheduled mode=%s delay_ms=%llu dir=%s done=%s free=%llu "
            "flag_consumed=%d (arming waits for the app to be active)\n",
            battle_only ? "battle" : "manual", (unsigned long long)delay_ms, scheduled_dir,
            scheduled_done, free_bytes, unlinked);
}

static void ps4_ios_dump_watch_start(void) {
    static int started = 0;
    static dispatch_queue_t queue;
    static dispatch_source_t timer;
    if (started) return;
    started = 1;
    queue = dispatch_queue_create("org.ps4recomp.ios.gnm-dump-watch",
                                  dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                                          QOS_CLASS_UTILITY, 0));
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 50ull * NSEC_PER_MSEC),
                              100ull * NSEC_PER_MSEC, 50ull * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(timer, ^{
        @autoreleasepool {
            ps4_ios_dump_poll();
        }
    });
    dispatch_resume(timer);
}

// ---------------------------------------------------------------------------
// [ios-probe] helpers
// ---------------------------------------------------------------------------

static NSString *ps4_ios_info_string(NSString *key) {
    id value = [[NSBundle mainBundle] objectForInfoDictionaryKey:key];
    if ([value isKindOfClass:[NSString class]]) return (NSString *)value;
    if ([value isKindOfClass:[NSNumber class]]) return [(NSNumber *)value stringValue];
    return @"(unset)";
}

static NSString *ps4_ios_iso8601_now(void) {
    static NSISO8601DateFormatter *formatter;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        formatter = [[NSISO8601DateFormatter alloc] init];
        formatter.formatOptions =
            NSISO8601DateFormatWithInternetDateTime | NSISO8601DateFormatWithFractionalSeconds;
        formatter.timeZone = [NSTimeZone localTimeZone];
    });
    return [formatter stringFromDate:[NSDate date]];
}

static int ps4_ios_sysctl_string(const char *name, char *buf, size_t buf_size) {
    if (buf_size == 0) return 0;
    buf[0] = '\0';
    size_t len = buf_size;
    if (sysctlbyname(name, buf, &len, NULL, 0) != 0) return 0;
    buf[buf_size - 1] = '\0';
    return 1;
}

static NSString *ps4_ios_crash_log_path(void) {
    const char *override = getenv("PS4_CRASH_LOG");
    if (override && override[0]) return [NSString stringWithUTF8String:override];
    const char *data = getenv("PS4RECOMP_DATA_DIR");
    NSString *dataDir = (data && data[0]) ? [NSString stringWithUTF8String:data]
                                          : [ps4_ios_documents_dir() stringByAppendingPathComponent:@"PS4Recomp"];
    return [dataDir stringByAppendingPathComponent:@"logs/crash.log"];
}

// ---------------------------------------------------------------------------
// Earliest boot logging (+load and a plain C constructor, before main)
// ---------------------------------------------------------------------------
// This must not depend on constructor order. On Mach-O the __init_offsets order is not the C
// constructor priority, so ps4_log_init used to run before the old constructor(101) and could
// take fds 1/2 into a pipe that later got torn down again. iOS no longer lets ps4_log take the
// stdio fds (ps4_log_init returns unless PS4_ASYNC_LOG=1); this initializer is called by a
// +load method and by a plain C constructor, both idempotent, and sets up fds 1/2 directly.

static int g_ios_early_initialized;
static char g_ios_early_log_dir[PATH_MAX];
static char g_ios_early_boot_log[PATH_MAX];
static char g_ios_early_runtime_log[PATH_MAX];
static char g_ios_early_crash_log[PATH_MAX];
static int g_ios_early_logs_fallback;
static int g_ios_early_logs_errno;
static char g_ios_early_primary_log_dir[PATH_MAX];

// The NSException handler is installed from the earliest initializer (main calls this again, a
// no-op after the first call). Remember the previously installed handler so ours can chain to
// it after writing crash.log; returning lets Foundation continue its normal uncaught flow.
static NSUncaughtExceptionHandler *g_ios_previous_exception_handler;
static int g_ios_exception_handler_installed;

static void ps4_ios_install_exception_handler(void) {
    if (g_ios_exception_handler_installed) return;
    g_ios_exception_handler_installed = 1;
    NSUncaughtExceptionHandler *previous = NSGetUncaughtExceptionHandler();
    if (previous != &ps4_ios_uncaught_exception_handler) g_ios_previous_exception_handler = previous;
    NSSetUncaughtExceptionHandler(&ps4_ios_uncaught_exception_handler);
}

static void ps4_ios_early_mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    const size_t len = path ? strlen(path) : 0;
    if (len == 0 || len >= sizeof tmp) return;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        (void)mkdir(tmp, 0755); // EEXIST when it already exists is the normal case
        *p = '/';
    }
    (void)mkdir(tmp, 0755);
}

static void ps4_ios_early_append(const char *path, const char *line) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    const size_t len = strlen(line);
    size_t off = 0;
    while (off < len) {
        const ssize_t n = write(fd, line + off, len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
    close(fd);
}

static int ps4_ios_early_open_log_pair(const char *dir, char *boot_path, size_t boot_cap,
                                       char *runtime_path, size_t runtime_cap) {
    ps4_ios_early_mkdir_p(dir);
    const int nb = snprintf(boot_path, boot_cap, "%s/boot.log", dir);
    const int nr = snprintf(runtime_path, runtime_cap, "%s/runtime.log", dir);
    if (nb <= 0 || (size_t)nb >= boot_cap || nr <= 0 || (size_t)nr >= runtime_cap) return 0;
    int fd = open(boot_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return 0;
    close(fd);
    fd = open(runtime_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static void ps4_ios_early_init(void) {
    if (g_ios_early_initialized) return;
    g_ios_early_initialized = 1;
    // The [ios-probe] t= clock starts here, not in a constructor(101) that may run late.
    g_ios_probe_t0_ms = ps4_ios_monotonic_ms();

    const char *home = getenv("HOME");
    int have_logs = 0;
    if (home && home[0]) {
        char docs[PATH_MAX];
        char data[PATH_MAX];
        const int nd = snprintf(docs, sizeof docs, "%s/Documents", home);
        const int na = snprintf(data, sizeof data, "%s/Documents/PS4Recomp", home);
        const int nl = snprintf(g_ios_early_primary_log_dir, sizeof g_ios_early_primary_log_dir,
                                "%s/logs", data);
        if (nd > 0 && (size_t)nd < sizeof docs && na > 0 && (size_t)na < sizeof data &&
            nl > 0 && (size_t)nl < sizeof g_ios_early_primary_log_dir) {
            ps4_ios_early_mkdir_p(docs);
            ps4_ios_early_mkdir_p(data);

            // The runtime's crash handler resolves its crash.log from this variable. Setting it
            // here (only if the launch environment did not) gives early crashes a path too.
            if (!getenv("PS4RECOMP_DATA_DIR") || !getenv("PS4RECOMP_DATA_DIR")[0])
                setenv("PS4RECOMP_DATA_DIR", data, 1);

            have_logs = ps4_ios_early_open_log_pair(g_ios_early_primary_log_dir,
                                                    g_ios_early_boot_log, sizeof g_ios_early_boot_log,
                                                    g_ios_early_runtime_log,
                                                    sizeof g_ios_early_runtime_log);
            if (have_logs) {
                snprintf(g_ios_early_log_dir, sizeof g_ios_early_log_dir, "%s",
                         g_ios_early_primary_log_dir);
            } else {
                // Never fail silently. Try a visible sibling directory inside Documents first,
                // then Library/Caches and tmp; record the failure in the fallback log and keep
                // stderr-only as the last resort.
                g_ios_early_logs_errno = errno;
                static const char *const kFallbacks[] = {
                    "Documents/PS4Recomp-logs",
                    "Library/Caches/PS4Recomp/logs",
                    "tmp/PS4Recomp-logs",
                };
                char candidate[PATH_MAX];
                for (size_t i = 0; i < sizeof kFallbacks / sizeof kFallbacks[0]; i++) {
                    const int n = snprintf(candidate, sizeof candidate, "%s/%s", home, kFallbacks[i]);
                    if (n <= 0 || (size_t)n >= sizeof candidate) continue;
                    if (ps4_ios_early_open_log_pair(candidate, g_ios_early_boot_log,
                                                    sizeof g_ios_early_boot_log,
                                                    g_ios_early_runtime_log,
                                                    sizeof g_ios_early_runtime_log)) {
                        snprintf(g_ios_early_log_dir, sizeof g_ios_early_log_dir, "%s", candidate);
                        have_logs = 1;
                        g_ios_early_logs_fallback = 1;
                        break;
                    }
                }
                if (have_logs) {
                    char errline[PATH_MAX + 320];
                    snprintf(errline, sizeof errline,
                             "[ios-probe] ERROR boot logs_dir_unavailable primary=%s errno=%d (%s) "
                             "fallback=%s\n",
                             g_ios_early_primary_log_dir, g_ios_early_logs_errno,
                             strerror(g_ios_early_logs_errno), g_ios_early_log_dir);
                    ps4_ios_early_append(g_ios_early_boot_log, errline);
                } else {
                    char errline[PATH_MAX + 320];
                    snprintf(errline, sizeof errline,
                             "[ios-probe] ERROR boot logs_dir_unavailable primary=%s errno=%d (%s) "
                             "fallback=(none) stderr-only\n",
                             g_ios_early_primary_log_dir, g_ios_early_logs_errno,
                             strerror(g_ios_early_logs_errno));
                    const ssize_t ignored = write(STDERR_FILENO, errline, strlen(errline));
                    (void)ignored;
                }
            }
        } else {
            const char msg[] =
                "[ios-probe] ERROR boot logs_dir_unavailable home path too long (stderr-only)\n";
            const ssize_t ignored = write(STDERR_FILENO, msg, sizeof msg - 1);
            (void)ignored;
        }
    } else {
        const char msg[] =
            "[ios-probe] ERROR boot HOME is unset; cannot create Documents/PS4Recomp/logs "
            "(stderr-only)\n";
        const ssize_t ignored = write(STDERR_FILENO, msg, sizeof msg - 1);
        (void)ignored;
    }

    if (have_logs) {
        // If the primary logs dir failed, point the crash handler at the fallback directory too.
        if (g_ios_early_logs_fallback) {
            char fallback_crash[PATH_MAX];
            const int nc = snprintf(fallback_crash, sizeof fallback_crash, "%s/crash.log",
                                    g_ios_early_log_dir);
            if (nc > 0 && (size_t)nc < sizeof fallback_crash &&
                (!getenv("PS4_CRASH_LOG") || !getenv("PS4_CRASH_LOG")[0]))
                setenv("PS4_CRASH_LOG", fallback_crash, 1);
        }

        char line[1024];
        const int n = snprintf(line, sizeof line,
                               "[ios-probe] boot pre-main t=%llums pid=%d home=%s runtimeLog=%s\n",
                               (unsigned long long)ps4_ios_probe_elapsed_ms(), (int)getpid(), home,
                               g_ios_early_runtime_log);
        if (n > 0) ps4_ios_early_append(g_ios_early_boot_log, line);

        // Redirect stdout/stderr directly to runtime.log before anything else in this
        // initializer can print. main's ps4_ios_open_log() opens the same file again.
        const int lfd = open(g_ios_early_runtime_log, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            if (lfd > STDERR_FILENO) close(lfd);
            if (g_ios_early_logs_fallback) {
                ps4_ios_probe_error("boot logs_dir_unavailable primary=%s errno=%d (%s) fallback=%s",
                                    g_ios_early_primary_log_dir, g_ios_early_logs_errno,
                                    strerror(g_ios_early_logs_errno), g_ios_early_log_dir);
            }
            const int m = snprintf(line, sizeof line,
                                   "[ios-probe] boot pre-main-stderr t=%llums pid=%d\n",
                                   (unsigned long long)ps4_ios_probe_elapsed_ms(), (int)getpid());
            if (m > 0) {
                const size_t len = (size_t)m < sizeof line ? (size_t)m : sizeof line - 1;
                const ssize_t ignored = write(STDERR_FILENO, line, len);
                (void)ignored;
            }
        }
    }

    const char *crash_override = getenv("PS4_CRASH_LOG");
    const char *data_env = getenv("PS4RECOMP_DATA_DIR");
    if (crash_override && crash_override[0]) {
        snprintf(g_ios_early_crash_log, sizeof g_ios_early_crash_log, "%s", crash_override);
    } else if (data_env && data_env[0]) {
        snprintf(g_ios_early_crash_log, sizeof g_ios_early_crash_log, "%s/logs/crash.log", data_env);
    } else if (have_logs) {
        snprintf(g_ios_early_crash_log, sizeof g_ios_early_crash_log, "%s/crash.log", g_ios_early_log_dir);
    }

    // C-callable crash hookup: the NSException handler and the four fatal-signal handlers are
    // installed before main. The signal path writes with write() to the crash.log path that
    // recomp_install_crash_handler resolved from PS4_CRASH_LOG / PS4RECOMP_DATA_DIR.
    ps4_ios_install_exception_handler();
    recomp_install_crash_handler();

    if (have_logs) {
        ps4_ios_probe_log("stage=early_handlers_installed signals=SIGSEGV,SIGBUS,SIGTRAP,SIGILL "
                          "nsExceptionHandler=1 crashLog=%s",
                          g_ios_early_crash_log[0] ? g_ios_early_crash_log : "(unset)");
    }

    // Test-only: OGMD_IOS_BOOT_FAULT=pre_main raises SIGSEGV after the earliest logging and
    // handler installation are in place (default off).
    ps4_ios_fault_inject("pre_main");
}

// +load runs before main. A plain C constructor calls the same idempotent function as a second
// chance (C constructor priorities are not honoured on Mach-O, so neither ordering is assumed).
@interface PS4IOSEarlyBoot : NSObject
@end

@implementation PS4IOSEarlyBoot
+ (void)load {
    ps4_ios_early_init();
}
@end

__attribute__((constructor)) static void ps4_ios_early_constructor(void) {
    ps4_ios_early_init();
}

// One separator record per launch: ISO wall time, app version/build and the device we can see
// this early (UIDevice works before UIApplicationMain, uname gives the hardware identifier).
static void ps4_ios_log_launch_header(void) {
    struct utsname uts;
    memset(&uts, 0, sizeof uts);
    const int have_uts = uname(&uts) == 0;

    char hw_model[256] = "";
    const int have_hw_model = ps4_ios_sysctl_string("hw.model", hw_model, sizeof hw_model);

    NSBundle *bundle = [NSBundle mainBundle];
    UIDevice *device = [UIDevice currentDevice];
    NSString *version = ps4_ios_info_string(@"CFBundleShortVersionString");
    NSString *build = ps4_ios_info_string(@"CFBundleVersion");
    NSString *bundleID = bundle.bundleIdentifier;
    if (!bundleID) bundleID = @"(unset)";
    NSString *executable = bundle.executablePath.lastPathComponent;
    if (!executable) executable = @"(unset)";
    NSString *machine = have_uts ? [NSString stringWithUTF8String:uts.machine] : nil;
    if (!machine) machine = @"(uname failed)";

    fprintf(stderr,
            "\n==================== [ios-probe] t=%llums launch=%s version=%s build=%s bundle=%s "
            "executable=%s device=%s (%s) system=%s %s hw.model=%s ====================\n",
            (unsigned long long)ps4_ios_probe_elapsed_ms(), ps4_ios_iso8601_now().UTF8String,
            version.UTF8String, build.UTF8String, bundleID.UTF8String, executable.UTF8String,
            device.model.UTF8String, machine.UTF8String, device.systemName.UTF8String,
            device.systemVersion.UTF8String, have_hw_model ? hw_model : "(unavailable)");
}

// Device/system/disk inventory. Called once from didFinishLaunchingWithOptions.
static void ps4_ios_log_device_probe(void) {
    NSBundle *bundle = [NSBundle mainBundle];
    NSProcessInfo *info = [NSProcessInfo processInfo];
    UIDevice *device = [UIDevice currentDevice];

    struct utsname uts;
    memset(&uts, 0, sizeof uts);
    const int have_uts = uname(&uts) == 0;
    char hw_machine[256] = "";
    char hw_model[256] = "";
    const int have_hw_machine = ps4_ios_sysctl_string("hw.machine", hw_machine, sizeof hw_machine);
    const int have_hw_model = ps4_ios_sysctl_string("hw.model", hw_model, sizeof hw_model);
    const int is_phone = device.userInterfaceIdiom == UIUserInterfaceIdiomPhone ? 1 : 0;

    const char *bundle_id = bundle.bundleIdentifier.UTF8String;
    if (!bundle_id) bundle_id = "(unset)";
    const char *executable = bundle.executablePath.lastPathComponent.UTF8String;
    if (!executable) executable = "(unset)";

    ps4_ios_probe_log("app shortVersion=%s build=%s bundle=%s executable=%s",
                      ps4_ios_info_string(@"CFBundleShortVersionString").UTF8String,
                      ps4_ios_info_string(@"CFBundleVersion").UTF8String, bundle_id, executable);
    ps4_ios_probe_log("device systemName=%s systemVersion=%s model=%s idiomPhone=%d isPhone=%d",
                      device.systemName.UTF8String, device.systemVersion.UTF8String,
                      device.model.UTF8String, is_phone, is_phone);
    ps4_ios_probe_log("uname sysname=%s release=%s machine=%s hw.machine=%s hw.model=%s",
                      have_uts ? uts.sysname : "(uname failed)", have_uts ? uts.release : "",
                      have_uts ? uts.machine : "", have_hw_machine ? hw_machine : "(unavailable)",
                      have_hw_model ? hw_model : "(unavailable)");

    const uint64_t physical = (uint64_t)info.physicalMemory;
    const uint64_t available = (uint64_t)os_proc_available_memory();
    ps4_ios_probe_log("memory physicalBytes=%llu physicalGiB=%.2f availableBytes=%llu availableMiB=%.1f "
                      "lowPowerMode=%d thermalState=%ld activeProcessors=%lu",
                      (unsigned long long)physical, (double)physical / (1024.0 * 1024.0 * 1024.0),
                      (unsigned long long)available, (double)available / (1024.0 * 1024.0),
                      info.lowPowerModeEnabled ? 1 : 0, (long)info.thermalState,
                      (unsigned long)info.activeProcessorCount);

    NSString *docs = ps4_ios_documents_dir();
    NSError *error = nil;
    NSDictionary<NSFileAttributeKey, id> *attrs =
        [[NSFileManager defaultManager] attributesOfFileSystemForPath:docs error:&error];
    if (attrs) {
        const uint64_t free_bytes = [attrs[NSFileSystemFreeSize] unsignedLongLongValue];
        const uint64_t total_bytes = [attrs[NSFileSystemSize] unsignedLongLongValue];
        ps4_ios_probe_log("storage documents=%s freeBytes=%llu freeGiB=%.2f totalBytes=%llu totalGiB=%.2f",
                          docs.UTF8String, (unsigned long long)free_bytes,
                          (double)free_bytes / (1024.0 * 1024.0 * 1024.0),
                          (unsigned long long)total_bytes,
                          (double)total_bytes / (1024.0 * 1024.0 * 1024.0));
    } else {
        ps4_ios_probe_error("storage attributes failed: %s",
                            error ? error.localizedDescription.UTF8String : "(no error object)");
    }

    // UIFileSharingEnabled + LSSupportsOpeningDocumentsInPlace make Documents visible to the
    // Files app; print them with the real paths so a screenshot alone is actionable.
    const int file_sharing =
        [[bundle objectForInfoDictionaryKey:@"UIFileSharingEnabled"] boolValue] ? 1 : 0;
    const int open_in_place =
        [[bundle objectForInfoDictionaryKey:@"LSSupportsOpeningDocumentsInPlace"] boolValue] ? 1 : 0;
    NSString *runtime_log = (g_ios_early_logs_fallback && g_ios_early_runtime_log[0])
                                ? [NSString stringWithUTF8String:g_ios_early_runtime_log]
                                : [[docs stringByAppendingPathComponent:@"PS4Recomp"]
                                      stringByAppendingPathComponent:@"logs/runtime.log"];
    const char *shot_env = getenv("PS4_SCREENSHOT_DIR");
    const int engine_shots = (shot_env && shot_env[0]) ? 1 : 0;
    NSString *shots = engine_shots ? [NSString stringWithUTF8String:shot_env]
                                   : [docs stringByAppendingPathComponent:@"Screenshots"];
    ps4_ios_probe_log("filesApp UIFileSharingEnabled=%d LSSupportsOpeningDocumentsInPlace=%d "
                      "documents=%s runtimeLog=%s crashLog=%s screenshots=%s engineScreenshots=%s",
                      file_sharing, open_in_place, docs.UTF8String, runtime_log.UTF8String,
                      ps4_ios_crash_log_path().UTF8String, shots.UTF8String,
                      engine_shots ? "enabled" : "disabled (use system screenshot)");
}

static NSString *ps4_ios_sha256_hex(NSString *path) {
    int fd = open(path.fileSystemRepresentation, O_RDONLY);
    if (fd < 0) return nil;
    uint8_t *buf = malloc(65536);
    if (!buf) {
        close(fd);
        return nil;
    }
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    BOOL ok = YES;
    for (;;) {
        const ssize_t n = read(fd, buf, 65536);
        if (n > 0) {
            CC_SHA256_Update(&ctx, buf, (CC_LONG)n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = NO;
        break;
    }
    close(fd);
    free(buf);
    if (!ok) return nil;

    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &ctx);
    NSMutableString *hex = [NSMutableString stringWithCapacity:CC_SHA256_DIGEST_LENGTH * 2];
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) [hex appendFormat:@"%02x", digest[i]];
    return hex;
}

static NSString *ps4_ios_guest_image_path(void) {
    const char *env = getenv("PS4_GUEST_IMAGE");
    if (env && env[0]) return [NSString stringWithUTF8String:env];
    NSString *doc_image = [ps4_ios_documents_dir() stringByAppendingPathComponent:@"guest_image.bin"];
    if ([[NSFileManager defaultManager] fileExistsAtPath:doc_image]) return doc_image;
    return [[NSBundle mainBundle] pathForResource:@"guest_image" ofType:@"bin"];
}

// Probe-only case-insensitive resolver: walk each path component with caseInsensitiveCompare.
// iOS APFS is case-sensitive, so a canonical key list cannot assume the on-disk spelling.
// (The VFS has its own case_insensitive_lookup; this only keeps the inventory probe honest.)
static NSString *ps4_ios_probe_resolve_ci(NSString *root, NSString *relative) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray<NSString *> *parts = [relative componentsSeparatedByString:@"/"];
    NSString *current = root;
    for (NSString *part in parts) {
        if (part.length == 0) continue;
        NSArray<NSString *> *entries = [fm contentsOfDirectoryAtPath:current error:NULL];
        if (!entries) return nil;
        NSString *match = nil;
        for (NSString *entry in entries) {
            if ([entry caseInsensitiveCompare:part] == NSOrderedSame) {
                match = entry;
                break;
            }
        }
        if (!match) return nil;
        current = [current stringByAppendingPathComponent:match];
    }
    return current;
}

// Data-root inventory: app0 present? file count? the files P1 mounted? guest_image size/sha256?
// Missing pieces are ERROR lines, never silent.
static void ps4_ios_log_data_probe(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *docs = ps4_ios_documents_dir();
    const char *app_env = getenv("PS4_APP_DIR");
    NSString *app0 = (app_env && app_env[0]) ? [NSString stringWithUTF8String:app_env]
                                             : [docs stringByAppendingPathComponent:@"app0"];
    BOOL is_dir = NO;
    const BOOL exists = [fm fileExistsAtPath:app0 isDirectory:&is_dir];
    if (!exists) {
        ps4_ios_probe_error("data_root missing path=%s hint=copy app0 into Documents/app0", app0.UTF8String);
    } else if (!is_dir) {
        ps4_ios_probe_error("data_root not_a_directory path=%s", app0.UTF8String);
    } else {
        NSUInteger files = 0;
        NSUInteger dirs = 0;
        unsigned long long bytes = 0;
        NSDirectoryEnumerator<NSString *> *en = [fm enumeratorAtPath:app0];
        NSString *rel;
        while ((rel = [en nextObject]) != nil) {
            NSDictionary<NSFileAttributeKey, id> *attr = [en fileAttributes];
            if ([attr[NSFileType] isEqual:NSFileTypeDirectory]) {
                dirs++;
                continue;
            }
            files++;
            bytes += [attr[NSFileSize] unsignedLongLongValue];
        }
        const BOOL default_root = [app0 isEqualToString:[docs stringByAppendingPathComponent:@"app0"]];
        ps4_ios_probe_log("data_root path=%s exists=1 isDirectory=1 createdByHost=%d files=%lu dirs=%lu bytes=%llu",
                          app0.UTF8String, (default_root && g_ios_app0_created_by_host) ? 1 : 0,
                          (unsigned long)files, (unsigned long)dirs, bytes);
        if (files == 0) {
            ps4_ios_probe_error("data_root empty path=%s hint=copy app0 into Documents/app0",
                                app0.UTF8String);
        }

        unsigned long missing = 0;
        const size_t n_key = PS4_IOS_GAMEDATA_FILE_COUNT;
        for (size_t i = 0; i < n_key; i++) {
            const char *key = ps4_ios_gamedata_files[i].relative_path;
            const uint64_t expected = ps4_ios_gamedata_files[i].size;
            NSString *relative = [NSString stringWithUTF8String:key];
            NSString *full = [app0 stringByAppendingPathComponent:relative];
            BOOL key_is_dir = NO;
            BOOL found = [fm fileExistsAtPath:full isDirectory:&key_is_dir] && !key_is_dir;
            int case_insensitive = 0;
            if (!found) {
                NSString *alternate = ps4_ios_probe_resolve_ci(app0, relative);
                BOOL alt_is_dir = NO;
                if (alternate && [fm fileExistsAtPath:alternate isDirectory:&alt_is_dir] && !alt_is_dir) {
                    full = alternate;
                    found = YES;
                    case_insensitive = 1;
                }
            }
            if (found) {
                NSDictionary<NSFileAttributeKey, id> *attr = [fm attributesOfItemAtPath:full error:NULL];
                const unsigned long long actual = [attr[NSFileSize] unsignedLongLongValue];
                if (actual != expected) {
                    missing++;
                    ps4_ios_probe_error("data key=%s size_mismatch path=%s got=%llu expected=%llu",
                                        key, full.UTF8String, actual,
                                        (unsigned long long)expected);
                } else {
                    ps4_ios_probe_log("data key=%s exists=1 size=%llu expected=%llu resolved=%s "
                                      "caseInsensitive=%d",
                                      key, actual, (unsigned long long)expected, full.UTF8String,
                                      case_insensitive);
                }
            } else {
                missing++;
                ps4_ios_probe_error("data key=%s missing path=%s", key, full.UTF8String);
            }
        }
        ps4_ios_probe_log("data keys present=%lu missing=%lu expected=%lu",
                          (unsigned long)(n_key - missing), missing, (unsigned long)n_key);
    }

    NSString *image = ps4_ios_guest_image_path();
    if (!image) {
        ps4_ios_probe_error("guest_image missing (PS4_GUEST_IMAGE unset, no Documents/guest_image.bin, "
                            "no guest_image.bin in the bundle)");
        return;
    }
    NSError *attr_error = nil;
    NSDictionary<NSFileAttributeKey, id> *attr = [fm attributesOfItemAtPath:image error:&attr_error];
    if (!attr) {
        ps4_ios_probe_error("guest_image unreadable path=%s error=%s", image.UTF8String,
                            attr_error ? attr_error.localizedDescription.UTF8String : "(no error object)");
        return;
    }
    const unsigned long long size = [attr[NSFileSize] unsignedLongLongValue];
    NSString *digest = ps4_ios_sha256_hex(image);
    if (!digest) {
        ps4_ios_probe_error("guest_image sha256_failed path=%s size=%llu", image.UTF8String, size);
        return;
    }
    const int size_match = size == PS4_IOS_GUEST_IMAGE_SIZE ? 1 : 0;
    const int sha_match = [digest isEqualToString:[NSString stringWithUTF8String:PS4_IOS_GUEST_IMAGE_SHA256]] ? 1 : 0;
    ps4_ios_probe_log("guest_image path=%s size=%llu sha256=%s expectedSizeMatch=%d expectedSha256Match=%d",
                      image.UTF8String, size, digest.UTF8String, size_match, sha_match);
    if (!size_match)
        ps4_ios_probe_error("guest_image size mismatch path=%s got=%llu expected=%llu",
                            image.UTF8String, size, PS4_IOS_GUEST_IMAGE_SIZE);
    if (!sha_match)
        ps4_ios_probe_error("guest_image sha256 mismatch path=%s got=%s expected=%s",
                            image.UTF8String, digest.UTF8String, PS4_IOS_GUEST_IMAGE_SHA256);
}

// Screen facts from the connected UIWindowScene. UIScreen has coordinateSpace but no
// safeAreaInsets property; the scene's UIWindow owns the safe area, so both are logged here
// after makeKeyAndVisible + layout.
static void ps4_ios_log_screen_probe(UIWindow *window) {
    if (!window) {
        ps4_ios_probe_error("screen no_window");
        return;
    }
    UIScreen *screen = window.windowScene.screen;
    if (!screen) {
        ps4_ios_probe_error("screen unavailable");
        return;
    }
    const CGRect bounds = screen.bounds;
    const CGRect native = screen.nativeBounds;
    const CGRect space = screen.coordinateSpace.bounds;
    const UIEdgeInsets safe = window.safeAreaInsets;
    ps4_ios_probe_log("screen bounds=%.2fx%.2f nativeBounds=%.2fx%.2f scale=%.3f nativeScale=%.3f "
                      "coordinateSpace=%.2fx%.2f safeAreaInsets=top=%.2f left=%.2f bottom=%.2f right=%.2f "
                      "maximumFramesPerSecond=%ld idiomPhone=%d",
                      bounds.size.width, bounds.size.height, native.size.width, native.size.height,
                      screen.scale, screen.nativeScale, space.size.width, space.size.height,
                      safe.top, safe.left, safe.bottom, safe.right,
                      (long)screen.maximumFramesPerSecond,
                      UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone ? 1 : 0);
}

// An Objective-C exception that nobody catches ends the process without a signal. Append its
// name, reason and backtraces to crash.log and mirror them to runtime.log (fd 2), both with
// write() so no stdio lock can lose the record.
static void ps4_ios_uncaught_exception_handler(NSException *exception) {
    @try {
        NSMutableString *report = [NSMutableString string];
        NSString *name = exception.name ?: @"(null)";
        NSString *reason = exception.reason ?: @"(null)";
        [report appendFormat:@"\n==================== [ios-probe] NSException %@ name=%@ reason=%@ ====================\n",
                              ps4_ios_iso8601_now(), name, reason];
        NSArray<NSString *> *symbols = exception.callStackSymbols;
        if (symbols.count > 0) {
            [report appendString:@"callStackSymbols:\n"];
            [report appendString:[symbols componentsJoinedByString:@"\n"]];
            [report appendString:@"\n"];
        }
        NSArray<NSNumber *> *addresses = exception.callStackReturnAddresses;
        if (addresses.count > 0) {
            [report appendString:@"callStackReturnAddresses:"];
            for (NSNumber *address in addresses)
                [report appendFormat:@" 0x%llx", address.unsignedLongLongValue];
            [report appendString:@"\n"];
        }
        NSData *data = [report dataUsingEncoding:NSUTF8StringEncoding];
        const char *path = ps4_ios_crash_log_path().fileSystemRepresentation;
        int fd = path ? open(path, O_WRONLY | O_CREAT | O_APPEND, 0644) : -1;
        if (fd >= 0) {
            const uint8_t *p = data.bytes;
            size_t left = data.length;
            while (left > 0) {
                const ssize_t written = write(fd, p, left);
                if (written <= 0) break;
                p += written;
                left -= (size_t)written;
            }
            close(fd);
        }
        const char *utf8 = report.UTF8String;
        if (utf8) {
            const char *p = utf8;
            size_t left = strlen(utf8);
            while (left > 0) {
                const ssize_t written = write(STDERR_FILENO, p, left);
                if (written <= 0) break;
                p += written;
                left -= (size_t)written;
            }
        }
        // Chain to the previously installed handler, then return. Foundation continues its
        // normal uncaught-exception termination (and the system report) after this returns.
        NSUncaughtExceptionHandler *previous = g_ios_previous_exception_handler;
        if (previous && previous != &ps4_ios_uncaught_exception_handler) previous(exception);
    } @catch (NSException *handler_error) {
        (void)handler_error;
        static const char fallback[] = "\n[ios-probe] NSException handler failed\n";
        const ssize_t ignored = write(STDERR_FILENO, fallback, sizeof fallback - 1);
        (void)ignored;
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

// ---------------------------------------------------------------------------
// First-launch GameData.zip gate: unpack on a background queue with a progress page
// ---------------------------------------------------------------------------

@interface PS4IOSUnpackViewController : UIViewController {
    UILabel *_unpackTitle;
    UILabel *_unpackDetail;
    UIView *_unpackTrack;
    UIView *_unpackFill;
    double _unpackFraction;
}
- (void)updateBytesDone:(uint64_t)done total:(uint64_t)total;
- (void)showError:(NSString *)message;
@end

@implementation PS4IOSUnpackViewController

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];

    _unpackTitle = [[UILabel alloc] init];
    _unpackTitle.text = @"首次启动：正在解压游戏素材\n请勿退出或切后台";
    _unpackTitle.textColor = [UIColor whiteColor];
    _unpackTitle.font = [UIFont systemFontOfSize:24.0 weight:UIFontWeightSemibold];
    _unpackTitle.textAlignment = NSTextAlignmentCenter;
    _unpackTitle.numberOfLines = 0;
    [self.view addSubview:_unpackTitle];

    _unpackDetail = [[UILabel alloc] init];
    _unpackDetail.text = @"正在准备…";
    _unpackDetail.textColor = [UIColor colorWithWhite:0.88 alpha:1.0];
    _unpackDetail.font = [UIFont monospacedDigitSystemFontOfSize:18.0 weight:UIFontWeightRegular];
    _unpackDetail.textAlignment = NSTextAlignmentCenter;
    _unpackDetail.numberOfLines = 0;
    [self.view addSubview:_unpackDetail];

    _unpackTrack = [[UIView alloc] init];
    _unpackTrack.backgroundColor = [UIColor colorWithWhite:0.25 alpha:1.0];
    [self.view addSubview:_unpackTrack];
    _unpackFill = [[UIView alloc] init];
    _unpackFill.backgroundColor = [UIColor colorWithWhite:0.92 alpha:1.0];
    [_unpackTrack addSubview:_unpackFill];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    const CGRect b = self.view.bounds;
    const CGFloat w = b.size.width;
    const CGFloat h = b.size.height;
    const CGFloat text_w = MAX((CGFloat)240.0, w - 96.0);
    _unpackTitle.frame = CGRectMake((w - text_w) / 2.0, h * 0.5 - 150.0, text_w, 92.0);
    _unpackDetail.frame = CGRectMake((w - text_w) / 2.0, h * 0.5 - 42.0, text_w, 136.0);
    const CGFloat bar_w = MIN((CGFloat)520.0, w - 160.0);
    _unpackTrack.frame = CGRectMake((w - bar_w) / 2.0, h * 0.5 + 108.0, bar_w, 6.0);
    _unpackFill.frame = CGRectMake(0, 0, bar_w * (CGFloat)_unpackFraction, 6.0);
}

- (void)updateBytesDone:(uint64_t)done total:(uint64_t)total {
    const double pct = total > 0 ? (100.0 * (double)done / (double)total) : 0.0;
    _unpackDetail.text = [NSString stringWithFormat:@"已解压 %.1f MB / %.1f MB（%.0f%%）",
                                                          (double)done / (1024.0 * 1024.0),
                                                          (double)total / (1024.0 * 1024.0), pct];
    _unpackFraction = total > 0 ? (double)done / (double)total : 0.0;
    if (_unpackFraction < 0.0) _unpackFraction = 0.0;
    if (_unpackFraction > 1.0) _unpackFraction = 1.0;
    [self.view setNeedsLayout];
}

- (void)showError:(NSString *)message {
    _unpackTitle.text = @"游戏素材准备失败";
    _unpackDetail.font = [UIFont systemFontOfSize:15.0];
    _unpackDetail.text = message;
    _unpackTrack.hidden = YES;
    _unpackFill.hidden = YES;
}

@end

static PS4IOSUnpackViewController *g_unpack_controller;

static void ps4_ios_begin_boot(UIWindow *window) {
    if (g_boot_started) return;
    g_boot_started = 1;
    ps4_ios_log_screen_probe(window);
    ps4_ios_probe_stage("bootGuest_start");
    ps4_ios_probe_mem("bootGuest_start");
    ps4_ios_boot_guest(g_boot_argc, g_boot_argv);
    ps4_ios_probe_stage("bootGuest_return");
}

static void ps4_ios_gamedata_progress_cb(void *ctx, uint64_t done, uint64_t total,
                                         int entries_done, int entry_count) {
    (void)ctx;
    const double pct = total > 0 ? (100.0 * (double)done / (double)total) : 0.0;
    ps4_ios_probe_log("stage=gamedata_unpack_progress doneBytes=%llu totalBytes=%llu "
                      "doneMB=%.1f totalMB=%.1f percent=%.1f entries=%d/%d",
                      (unsigned long long)done, (unsigned long long)total,
                      (double)done / (1024.0 * 1024.0), (double)total / (1024.0 * 1024.0), pct,
                      entries_done, entry_count);
    dispatch_async(dispatch_get_main_queue(), ^{
        PS4IOSUnpackViewController *vc = g_unpack_controller;
        if (vc != nil) [vc updateBytesDone:done total:total];
    });
}

static void ps4_ios_show_gamedata_error_page(UIView *host_view, NSString *message) {
    if (g_unpack_controller == nil) {
        PS4IOSUnpackViewController *vc = [[PS4IOSUnpackViewController alloc] init];
        g_unpack_controller = vc;
        vc.view.frame = host_view.bounds;
        vc.view.autoresizingMask =
            UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        [host_view addSubview:vc.view];
    }
    [g_unpack_controller showError:message];
}

static NSString *ps4_ios_check_zip_candidate(NSString *path, NSMutableSet<NSString *> *seen) {
    if (path.length == 0 || [seen containsObject:path]) return nil;
    [seen addObject:path];
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL is_dir = NO;
    if (![fm fileExistsAtPath:path isDirectory:&is_dir] || is_dir) return nil;
    char detail[512] = "";
    if (ps4_ios_gamedata_zip_validate(path.fileSystemRepresentation, ps4_ios_gamedata_files,
                                      PS4_IOS_GAMEDATA_FILE_COUNT, detail, sizeof detail)) {
        return path;
    }
    ps4_ios_probe_log("stage=gamedata_zip_rejected path=%s reason=%s", path.UTF8String, detail);
    return nil;
}

static NSString *ps4_ios_find_gamedata_zip(NSString *docs, NSString *app0) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    NSMutableArray<NSString *> *dirs = [NSMutableArray arrayWithObjects:docs, app0, nil];
    NSString *inbox = [docs stringByAppendingPathComponent:@"Inbox"];
    BOOL inbox_is_dir = NO;
    if ([fm fileExistsAtPath:inbox isDirectory:&inbox_is_dir] && inbox_is_dir) [dirs addObject:inbox];

    NSArray<NSString *> *exact_names = @[@"GameData.zip", @"gamedata.zip"];
    for (NSString *dir in @[docs, app0]) {
        for (NSString *name in exact_names) {
            NSString *hit =
                ps4_ios_check_zip_candidate([dir stringByAppendingPathComponent:name], seen);
            if (hit) return hit;
        }
    }
    for (NSString *dir in dirs) {
        NSArray<NSString *> *entries = [fm contentsOfDirectoryAtPath:dir error:NULL];
        for (NSString *entry in entries) {
            if ([[entry pathExtension] caseInsensitiveCompare:@"zip"] != NSOrderedSame) continue;
            NSString *hit =
                ps4_ios_check_zip_candidate([dir stringByAppendingPathComponent:entry], seen);
            if (hit) return hit;
        }
    }
    // A zip renamed without .zip: > 4 GiB, PK\x03\x04 magic, central directory with app0/.
    for (NSString *dir in dirs) {
        NSArray<NSString *> *entries = [fm contentsOfDirectoryAtPath:dir error:NULL];
        for (NSString *entry in entries) {
            NSString *full = [dir stringByAppendingPathComponent:entry];
            NSDictionary<NSFileAttributeKey, id> *attr = [fm attributesOfItemAtPath:full error:NULL];
            if (!attr) continue;
            if ([attr[NSFileType] isEqual:NSFileTypeDirectory]) continue;
            if ([attr[NSFileSize] unsignedLongLongValue] <= (4ULL << 30)) continue;
            FILE *fp = fopen(full.fileSystemRepresentation, "rb");
            if (!fp) continue;
            unsigned char magic[4] = {0, 0, 0, 0};
            const size_t got = fread(magic, 1, 4, fp);
            fclose(fp);
            if (got != 4 || memcmp(magic, "PK\x03\x04", 4) != 0) continue;
            NSString *hit = ps4_ios_check_zip_candidate(full, seen);
            if (hit) return hit;
        }
    }
    return nil;
}

static void ps4_ios_gamedata_gate(UIWindow *window, UIView *host_view) {
    NSString *docs = ps4_ios_documents_dir();
    NSString *app0 = ps4_ios_app0_dir();
    int present = 0;
    int missing = 0;
    ps4_ios_gamedata_check(app0.fileSystemRepresentation, &present, &missing);
    ps4_ios_probe_log("stage=gamedata_check path=%s present=%d missing=%d expected=%d",
                      app0.UTF8String, present, missing, PS4_IOS_GAMEDATA_FILE_COUNT);
    if (missing == 0) {
        // The app0 tree is already complete (for example after a manual extraction), but the
        // user may still have the 7.35 GB GameData.zip next to it. Delete it only when the
        // central directory passes the same strict app0 validation used for unpacking.
        NSString *stale_zip = ps4_ios_find_gamedata_zip(docs, app0);
        if (stale_zip) {
            if (unlink(stale_zip.fileSystemRepresentation) == 0) {
                ps4_ios_probe_log("stage=gamedata_zip_cleanup already_complete=1 zip_removed=1 zip=%s",
                                  stale_zip.UTF8String);
            } else {
                ps4_ios_probe_log("stage=gamedata_zip_cleanup level=warning already_complete=1 "
                                  "zip_removed=0 zip=%s errno=%d (%s)",
                                  stale_zip.UTF8String, errno, strerror(errno));
            }
        }
        ps4_ios_begin_boot(window);
        return;
    }

    NSString *zip = ps4_ios_find_gamedata_zip(docs, app0);
    NSString *log_path = [[[docs stringByAppendingPathComponent:@"PS4Recomp"]
        stringByAppendingPathComponent:@"logs"] stringByAppendingPathComponent:@"runtime.log"];
    if (zip == nil) {
        ps4_ios_probe_error("stage=gamedata_unpack_failed reason=no_valid_zip missing=%d "
                            "hint=put GameData.zip in Documents/ or Documents/app0/", missing);
        NSString *message = [NSString stringWithFormat:
            @"缺少游戏素材（缺失 %d / %d 个文件）。\n请把 GameData.zip 放到 Documents 或 Documents/app0 后重新打开。\n\n日志：%@",
            missing, PS4_IOS_GAMEDATA_FILE_COUNT, log_path];
        ps4_ios_show_gamedata_error_page(host_view, message);
        return;
    }

    NSDictionary<NSFileAttributeKey, id> *attrs =
        [[NSFileManager defaultManager] attributesOfItemAtPath:zip error:NULL];
    const unsigned long long zip_bytes = [attrs[NSFileSize] unsignedLongLongValue];
    ps4_ios_probe_log("stage=gamedata_unpack_begin zip=%s bytes=%llu entries=%d",
                      zip.UTF8String, zip_bytes, PS4_IOS_GAMEDATA_FILE_COUNT);

    PS4IOSUnpackViewController *vc = [[PS4IOSUnpackViewController alloc] init];
    g_unpack_controller = vc;
    vc.view.frame = host_view.bounds;
    vc.view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [host_view addSubview:vc.view];

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        char detail[512] = "";
        const uint64_t t0 = ps4_ios_monotonic_ms();
        const int unpacked = ps4_ios_gamedata_unpack_zip(
            zip.fileSystemRepresentation, app0.fileSystemRepresentation, ps4_ios_gamedata_files,
            PS4_IOS_GAMEDATA_FILE_COUNT, ps4_ios_gamedata_progress_cb, NULL, detail, sizeof detail);
        int present_after = 0;
        int missing_after = 0;
        if (unpacked) {
            ps4_ios_gamedata_check(app0.fileSystemRepresentation, &present_after, &missing_after);
            ps4_ios_probe_log("stage=gamedata_verify data keys present=%d missing=%d expected=%d",
                              present_after, missing_after, PS4_IOS_GAMEDATA_FILE_COUNT);
        }
        if (unpacked && missing_after == 0) {
            int zip_deleted = 0;
            int del_errno = 0;
            if (unlink(zip.fileSystemRepresentation) == 0) {
                zip_deleted = 1;
            } else {
                del_errno = errno;
            }
            ps4_ios_probe_log("stage=gamedata_unpack_done elapsed=%.2f elapsedUnit=s zip_deleted=%d",
                              (double)(ps4_ios_monotonic_ms() - t0) / 1000.0, zip_deleted);
            if (zip_deleted) {
                ps4_ios_probe_log("stage=gamedata_zip_deleted zip=%s zip_deleted=1", zip.UTF8String);
            } else {
                ps4_ios_probe_log("stage=gamedata_zip_delete_failed level=warning zip=%s errno=%d (%s) "
                                  "zip_deleted=0",
                                  zip.UTF8String, del_errno, strerror(del_errno));
            }
            dispatch_async(dispatch_get_main_queue(), ^{
                PS4IOSUnpackViewController *u = g_unpack_controller;
                if (u != nil) {
                    [u.view removeFromSuperview];
                    g_unpack_controller = nil;
                }
                ps4_ios_begin_boot(window);
            });
        } else {
            if (unpacked)
                ps4_ios_probe_error("stage=gamedata_unpack_failed reason=verify_after_unpack "
                                    "missing=%d", missing_after);
            else
                ps4_ios_probe_error("stage=gamedata_unpack_failed zip=%s error=%s", zip.UTF8String,
                                    detail);
            NSString *detail_string = [NSString stringWithUTF8String:detail];
            if (!detail_string) detail_string = @"(unknown)";
            NSString *message = [NSString stringWithFormat:
                @"自动解压失败：%@\n原压缩包已保留，不会被删除。\n\n日志：%@",
                unpacked ? @"解压后数据校验未通过" : detail_string, log_path];
            dispatch_async(dispatch_get_main_queue(), ^{
                PS4IOSUnpackViewController *u = g_unpack_controller;
                if (u != nil) [u showError:message];
            });
        }
    });
}

@interface PS4IOSAppDelegate : UIResponder <UIApplicationDelegate>
- (void)ps4iOSMemoryWarning:(NSNotification *)note;
@end

@interface PS4IOSSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (strong, nonatomic) UIWindow *window;
@end

@implementation PS4IOSAppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions {
    (void)launchOptions;
    ps4_ios_probe_stage("didFinishLaunching");
    ps4_ios_probe_mem("didFinishLaunching");
    ps4_ios_log_device_probe();
    ps4_ios_log_data_probe();
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(ps4iOSMemoryWarning:)
                                                 name:UIApplicationDidReceiveMemoryWarningNotification
                                               object:nil];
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
    ps4_ios_dump_watch_start();
    return YES;
}

- (void)applicationDidReceiveMemoryWarning:(UIApplication *)application {
    (void)application;
    ps4_ios_probe_mem_warning();
}

- (void)ps4iOSMemoryWarning:(NSNotification *)note {
    (void)note;
    ps4_ios_probe_mem_warning();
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
    [self.window layoutIfNeeded];
    // The touch overlay sits above the Metal view on the same root view.  It is
    // attached before the guest boots so the first presented frame already has
    // a listener for surface freshness and the provisional scene hint.
    ps4_ios_touch_host_attach(root.view);

    // Boot once, after the window and its root view exist. The scene delegate methods below run
    // on the main thread; the guest itself runs on its own 64 MiB stack thread (generated main.c).
    // The gate checks the 17 app0 files first; if they are missing and a valid GameData.zip is
    // present it unpacks on a background queue and shows the progress page, then calls
    // ps4_ios_begin_boot(). Complete data goes straight to the same boot path.
    if (!g_boot_started && !g_gamedata_gate_started) {
        g_gamedata_gate_started = 1;
        ps4_ios_gamedata_gate(self.window, root.view);
    }
}

- (void)sceneDidBecomeActive:(UIScene *)scene {
    (void)scene;
    ps4_ios_probe_stage("sceneActive");
    ps4_ios_probe_mem("sceneActive");
    ps4_ios_log_screen_probe(self.window);
    fprintf(stderr, "[ps4-ios] scene did become active\n");
    atomic_store(&g_ios_scene_active, 1);
    ps4_metal_screen_set_active(1);
}

- (void)sceneWillResignActive:(UIScene *)scene {
    (void)scene;
    ps4_ios_probe_stage("sceneWillResignActive");
    fprintf(stderr, "[ps4-ios] scene will resign active\n");
    atomic_store(&g_ios_scene_active, 0);
    ps4_metal_screen_set_active(0);
}

- (void)sceneDidEnterBackground:(UIScene *)scene {
    (void)scene;
    ps4_ios_probe_stage("sceneDidEnterBackground");
    fprintf(stderr, "[ps4-ios] scene did enter background\n");
    ps4_ios_touch_host_surface_lost();
}

- (void)sceneWillEnterForeground:(UIScene *)scene {
    (void)scene;
    ps4_ios_probe_stage("sceneWillEnterForeground");
    fprintf(stderr, "[ps4-ios] scene will enter foreground\n");
}

@end

int main(int argc, char **argv) {
    ps4_ios_early_init(); // idempotent: usually already ran from +load or the C constructor
    @autoreleasepool {
        g_boot_argc = argc;
        g_boot_argv = argv;
        ps4_ios_probe_mem("main");
        ps4_ios_prepare_environment();
        ps4_ios_open_log();
        ps4_ios_log_launch_header();
        ps4_ios_log_environment();
        ps4_ios_apply_diag_environment();

        ps4_ios_install_exception_handler();

        // Arm the four fatal-signal handlers here, long before the guest thread exists. The
        // generated boot calls recomp_init_runtime, which installs the same handlers again;
        // that keeps faults during early start-up covered by crash.log and runtime.log too.
        recomp_install_crash_handler();
        ps4_ios_probe_log("stage=crash_handler_installed signals=SIGSEGV,SIGBUS,SIGTRAP,SIGILL "
                          "nsExceptionHandler=1 crashLog=%s",
                          ps4_ios_crash_log_path().UTF8String);
    }
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([PS4IOSAppDelegate class]));
}
