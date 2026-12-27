// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"

	"ps4-recomp/pkg/target"
)

// iosDeploymentTarget is the minimum iOS release of the device target. 26.0 is the
// static floor for the current source: the compiled-in optional Metal 4 backend uses
// MTL4* APIs introduced in iOS 26.0, and targets below 26.0 fail availability checks
// on that backend and other newer Metal APIs without conditional-compilation fallbacks.
// This is a compile/link floor, not a runtime validation on older systems.
const iosDeploymentTarget = "26.0"

// appleTriple is the clang target triple that selects an Apple Mach-O object target. It
// depends only on the selected target ABI, never on the host the recompiler runs on: a
// build.ninja generated on Windows for -target darwin is still a macOS build file.
func appleTriple(abi target.ABI) string {
	switch abi {
	case target.DarwinARM64:
		return "arm64-apple-darwin"
	case target.IOSARM64:
		return "arm64-apple-ios" + iosDeploymentTarget
	default:
		return ""
	}
}

// iosSDKRoot locates the iPhoneOS device SDK. The explicit override makes the choice
// reproducible in tests; otherwise xcrun answers on a macOS host with Xcode installed.
// A non-macOS generator (sources / build.ninja only) has no xcrun and simply leaves the
// sysroot flag out; the build runs on macOS where the flag is filled in again.
func iosSDKRoot() string {
	for _, key := range []string{"IPHONEOS_SDKROOT", "PS4RECOMP_IOS_SDKROOT"} {
		if root := strings.TrimSpace(os.Getenv(key)); root != "" {
			return root
		}
	}
	out, err := exec.Command("xcrun", "--sdk", "iphoneos", "--show-sdk-path").Output()
	if err != nil {
		return ""
	}
	return strings.TrimSpace(string(out))
}

// iosSDKFlags returns the -isysroot pair for the iOS SDK, or nil when this host has none.
func iosSDKFlags() []string {
	if root := iosSDKRoot(); root != "" {
		return []string{"-isysroot", root}
	}
	return nil
}

// targetCompileFlags returns the platform-selecting flags for the object target. It is the
// only place that decides the clang triple and the CPU baseline for a target, so build.ninja
// generation and the direct-clang fallback cannot disagree. The flags are prepended to the
// ordinary -O/-I flags, matching the original macOS invocation.
func targetCompileFlags(abi target.ABI, hasAsm bool) []string {
	triple := appleTriple(abi)
	if triple == "" {
		return nil
	}
	flags := []string{"-target", triple, "-mcpu=apple-m1"}
	if abi.IsIOS() {
		flags = append(flags, iosSDKFlags()...)
		// Optional -I directories for the static iOS third-party libraries (the CLI has no
		// iPhoneOS pkg-config on a Windows host). Empty values are ignored.
		for _, dir := range filepath.SplitList(os.Getenv("PS4RECOMP_IOS_INCLUDES")) {
			if dir = strings.TrimSpace(dir); dir != "" {
				flags = append(flags, "-I"+dir)
			}
		}
	}
	if hasAsm {
		flags = append(flags, "-DRECOMP_ARM64_ASM=1")
	}
	return flags
}

// appleFrameworks is the framework set linked into a game binary for an Apple target. The
// iOS target uses UIKit instead of Cocoa (AppKit does not exist on iOS); everything else is
// the same Metal/AVFoundation stack.
func appleFrameworks(abi target.ABI) []string {
	switch abi {
	case target.IOSARM64:
		return []string{
			"Metal", "UIKit", "QuartzCore", "GameController", "CoreHaptics", "AudioToolbox",
			"ImageIO", "MetalFX", "VideoToolbox", "CoreMedia", "CoreVideo", "AVFoundation", "AVFAudio",
			// clang does not autolink frameworks here: the runtime's NS* (NSBundle, NSFileManager,
			// NSProcessInfo, NSThread, NSString) and CG* (CGBitmapContextCreate, CGColorSpace*,
			// CGImage*, CGContext*) references need these two linked explicitly on iOS.
			"Foundation", "CoreGraphics",
		}
	case target.DarwinARM64:
		return []string{
			"Metal", "Cocoa", "QuartzCore", "GameController", "CoreHaptics", "AudioToolbox",
			"ImageIO", "MetalFX", "VideoToolbox", "CoreMedia", "CoreVideo", "AVFoundation",
		}
	default:
		return nil
	}
}

// targetLinkFlags returns the linker flags for an Apple Mach-O target, or nil for targets
// that are not linked by this CLI (Android is built by its own CMake project).
func targetLinkFlags(abi target.ABI, debug bool) []string {
	triple := appleTriple(abi)
	if triple == "" {
		return nil
	}
	flags := []string{"-target", triple}
	if abi.IsIOS() {
		flags = append(flags, iosSDKFlags()...)
		for _, dir := range filepath.SplitList(os.Getenv("PS4RECOMP_IOS_LIBDIR")) {
			if dir = strings.TrimSpace(dir); dir != "" {
				flags = append(flags, "-L"+dir)
			}
		}
	}
	flags = append(flags, "-Wl,-dead_strip")
	if !debug {
		flags = append(flags, "-Wl,-x")
	}
	for _, framework := range appleFrameworks(abi) {
		flags = append(flags, "-framework", framework)
	}
	flags = append(flags, "-lz", "-lcurl")
	if abi.IsIOS() {
		// The .zpsarc VFS needs Zstandard. iOS links the static iOS build of libzstd; the
		// Homebrew/darwin pkg-config flags are not usable for a device binary.
		flags = append(flags, "-lzstd")
	}
	return flags
}

// hasAssemblySource reports whether any input is an assembly source. The Mach-O trampoline
// is switched in by RECOMP_ARM64_ASM, which must only be defined for a build that has it.
func hasAssemblySource(files []string) bool {
	for _, file := range files {
		if strings.EqualFold(filepath.Ext(file), ".s") {
			return true
		}
	}
	return false
}
