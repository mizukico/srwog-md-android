// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"encoding/xml"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"ps4-recomp/pkg/target"
)

func TestRuntimeSourceSelectionByTarget(t *testing.T) {
	// The 11 AppKit-only runtime sources are compiled on darwin and skipped on iOS.
	for rel := range iOSRuntimeExcludedSources {
		if !isRuntimeSourceForTarget(filepath.Base(rel), rel, target.DarwinARM64) {
			t.Errorf("darwin must compile %s", rel)
		}
		if isRuntimeSourceForTarget(filepath.Base(rel), rel, target.IOSARM64) {
			t.Errorf("ios must exclude %s", rel)
		}
	}
	if len(iOSRuntimeExcludedSources) != 11 {
		t.Errorf("iOSRuntimeExcludedSources has %d entries, want 11", len(iOSRuntimeExcludedSources))
	}

	// ps4_metal_screen.m is shared: its AppKit/UIKit branches are guarded by TARGET_OS_OSX.
	for _, abi := range []target.ABI{target.DarwinARM64, target.IOSARM64} {
		if !isRuntimeSourceForTarget("ps4_metal_screen.m", "modules/libSceVideoOut/ps4_metal_screen.m", abi) {
			t.Errorf("%s must compile ps4_metal_screen.m", abi)
		}
		if !isRuntimeSourceForTarget("ps4_log.c", "core/ps4_log.c", abi) {
			t.Errorf("%s must compile core/ps4_log.c", abi)
		}
	}

	if isRuntimeSourceForTarget("ps4_ios_app.m", "platform/ios/ps4_ios_app.m", target.DarwinARM64) {
		t.Error("darwin must not compile the iOS platform entry")
	}
	for _, name := range []string{"ps4_ios_app.m", "ps4_ios_settings.m", "ps4_ios_dialogs.m"} {
		if !isRuntimeSourceForTarget(name, "platform/ios/"+name, target.IOSARM64) {
			t.Errorf("ios must compile platform/ios/%s", name)
		}
	}
	if isRuntimeSourceForTarget("ps4_log.c", "platform/ios/notes.c", target.AndroidARM64) {
		t.Error("only iOS may compile platform/ios sources")
	}

	// The Android-fork event queue is never compiled for a Mach-O target (macOS or iOS):
	// ps4_equeue_android.c needs pthread_condattr_setclock and duplicates ps4_equeue.c's API.
	for _, abi := range []target.ABI{target.DarwinARM64, target.IOSARM64} {
		if isRuntimeSourceForTarget("ps4_equeue_android.c", "kernel/equeue/ps4_equeue_android.c", abi) {
			t.Errorf("%s must not compile the Android event queue", abi)
		}
	}
	if !isRuntimeSourceForTarget("ps4_equeue_android.c", "kernel/equeue/ps4_equeue_android.c", target.AndroidARM64) {
		t.Error("Android must keep compiling its own event queue")
	}
}

func TestIOSInfoPlist(t *testing.T) {
	plist := iosInfoPlist("eboot", bundleMeta{BundleID: "org.ps4recomp.CUSA04712", DisplayName: "Super Robot Wars OG", Version: "01.01"})
	var v any
	if err := xml.Unmarshal([]byte(plist), &v); err != nil {
		t.Fatalf("Info.plist is not well-formed XML: %v", err)
	}
	for _, want := range []string{
		"<key>CFBundleIdentifier</key>\n    <string>org.ps4recomp.CUSA04712</string>",
		"<key>CFBundleExecutable</key>\n    <string>eboot</string>",
		"<key>MinimumOSVersion</key>\n    <string>27.0</string>",
		"<key>UIDeviceFamily</key>",
		"<integer>1</integer>", "<integer>2</integer>",
		"<key>UIRequiredDeviceCapabilities</key>", "<string>arm64</string>",
		"<key>UIFileSharingEnabled</key>\n    <true/>",
		"<key>LSSupportsOpeningDocumentsInPlace</key>\n    <true/>",
		"<key>UISupportedInterfaceOrientations</key>",
		"<string>UIInterfaceOrientationLandscapeLeft</string>",
		"<string>UIInterfaceOrientationLandscapeRight</string>",
		"<key>UILaunchScreen</key>\n    <dict/>",
		"<key>UIApplicationSceneManifest</key>",
		"<string>PS4IOSSceneDelegate</string>",
		"<string>iPhoneOS</string>",
		"<key>NSMicrophoneUsageDescription</key>", "<key>NSCameraUsageDescription</key>",
	} {
		if !strings.Contains(plist, want) {
			t.Errorf("iOS Info.plist lacks %q:\n%s", want, plist)
		}
	}
	for _, unwanted := range []string{"LSMinimumSystemVersion", "LSSupportsGameMode", "NSHighResolutionCapable", "Contents/", "Cocoa"} {
		if strings.Contains(plist, unwanted) {
			t.Errorf("iOS Info.plist carries macOS-only key/word %q", unwanted)
		}
	}
}

func TestPackageIOSAppFlatBundle(t *testing.T) {
	out := t.TempDir()
	bin := filepath.Join(out, "ps4_app")
	if err := os.WriteFile(bin, []byte("fake-mach-o"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(out, "guest_image.bin"), []byte("guest"), 0o644); err != nil {
		t.Fatal(err)
	}
	cfg := &Config{OutDir: out, Target: target.IOSARM64}
	t.Setenv("PS4RECOMP_IOS_BUNDLE_ID", "")
	bundle, err := packageIOSApp(cfg, "eboot", bin)
	if err != nil {
		t.Fatal(err)
	}
	if filepath.Base(bundle) != "eboot.app" {
		t.Fatalf("bundle = %s", bundle)
	}
	for _, rel := range []string{"eboot", "Info.plist", "guest_image.bin"} {
		if _, err := os.Stat(filepath.Join(bundle, rel)); err != nil {
			t.Errorf("flat bundle lacks %s: %v", rel, err)
		}
	}
	if _, err := os.Stat(filepath.Join(bundle, "Contents")); !os.IsNotExist(err) {
		t.Error("iOS bundle must be flat, not a macOS Contents/ bundle")
	}
	if _, err := os.Stat(filepath.Join(bundle, "SharedSupport")); !os.IsNotExist(err) {
		t.Error("iOS bundle must not contain SharedSupport")
	}
	got, _ := os.ReadFile(filepath.Join(bundle, "eboot"))
	if string(got) != "fake-mach-o" {
		t.Errorf("bundle executable = %q", got)
	}
	plistBytes, err := os.ReadFile(filepath.Join(bundle, "Info.plist"))
	if err != nil {
		t.Fatal(err)
	}
	plist := string(plistBytes)
	for _, want := range []string{"<string>eboot</string>", "<string>27.0</string>", "<key>UIFileSharingEnabled</key>"} {
		if !strings.Contains(plist, want) {
			t.Errorf("bundle Info.plist lacks %q", want)
		}
	}

	// A bundle id override is for the provisioning profile used by the signer.
	t.Setenv("PS4RECOMP_IOS_BUNDLE_ID", "io.example.ogmd")
	if _, err := packageIOSApp(cfg, "eboot", bin); err != nil {
		t.Fatal(err)
	}
	plistBytes, _ = os.ReadFile(filepath.Join(bundle, "Info.plist"))
	if !strings.Contains(string(plistBytes), "<string>io.example.ogmd</string>") {
		t.Error("bundle id override was not written to Info.plist")
	}
}
