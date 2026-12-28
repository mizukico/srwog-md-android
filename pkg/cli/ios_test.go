// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"bytes"
	"encoding/xml"
	"image/png"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"ps4-recomp/pkg/target"
)

func TestRuntimeSourceSelectionByTarget(t *testing.T) {
	// The 12 AppKit/Cocoa-only runtime sources are compiled on darwin and skipped on iOS
	// (ps4_pad.m + ps4_keyboard.m are replaced by platform/ios/touch/Core/ogmd_ios_input.c).
	for rel := range iOSRuntimeExcludedSources {
		if !isRuntimeSourceForTarget(filepath.Base(rel), rel, target.DarwinARM64) {
			t.Errorf("darwin must compile %s", rel)
		}
		if isRuntimeSourceForTarget(filepath.Base(rel), rel, target.IOSARM64) {
			t.Errorf("ios must exclude %s", rel)
		}
	}
	if len(iOSRuntimeExcludedSources) != 12 {
		t.Errorf("iOSRuntimeExcludedSources has %d entries, want 12", len(iOSRuntimeExcludedSources))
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

	// iOS-touch platform sources: selected only for iOS (the pad backend replaces
	// the excluded ps4_pad.m; the UI is UIKit/CoreGraphics/GameController).
	for _, rel := range []string{
		"platform/ios/ps4_ios_touch_host.m",
		"platform/ios/ps4_ios_save_dialog.c",
		"platform/ios/ps4_ios_gamedata_unpack.c",
		"platform/ios/touch/Core/ogmd_ios_input.c",
		"platform/ios/touch/Core/ogmd_direct_touch.c",
		"platform/ios/touch/Core/ogmd_manual.c",
		"platform/ios/touch/Core/ogmd_save_slots.c",
		"platform/ios/touch/Core/ogmd_save_funds.c",
		"platform/ios/touch/Core/ogmd_scene.c",
		"platform/ios/touch/Core/ogmd_virtual_pad.c",
		"platform/ios/touch/Core/ogmd_viewport.c",
		"platform/ios/touch/UI/OGMDTouchOverlayView.m",
		"platform/ios/touch/UI/OGMDFundsUI.m",
		"platform/ios/touch/UI/OGMDGamepadBridge.m",
		"platform/ios/touch/UI/OGMDTouchManualView.m",
		"platform/ios/touch/UI/OGMDTouchStyle.m",
	} {
		name := filepath.Base(rel)
		if !isRuntimeSourceForTarget(name, rel, target.IOSARM64) {
			t.Errorf("ios must compile %s", rel)
		}
		if isRuntimeSourceForTarget(name, rel, target.DarwinARM64) {
			t.Errorf("darwin must not compile %s", rel)
		}
		if isRuntimeSourceForTarget(name, rel, target.AndroidARM64) {
			t.Errorf("android must not compile %s", rel)
		}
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
		"<key>MinimumOSVersion</key>\n    <string>17.0</string>",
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
	for _, want := range []string{
		"<key>CFBundleIcons</key>\n    <dict>\n        <key>CFBundlePrimaryIcon</key>\n        <dict>\n            <key>CFBundleIconFiles</key>\n            <array>\n                <string>AppIcon-20.png</string>",
		"<key>CFBundleIcons~ipad</key>",
		"<key>CFBundleIconFiles</key>\n    <array>\n        <string>AppIcon-20.png</string>",
		"<string>AppIcon-1024.png</string>",
		"<string>AppIcon-180.png</string>",
	} {
		if !strings.Contains(plist, want) {
			t.Errorf("iOS Info.plist lacks icon block %q", want)
		}
	}
	// No asset catalog is compiled in this build, so the plist must not name an Assets.car icon.
	if strings.Contains(plist, "CFBundleIconName") {
		t.Error("iOS Info.plist names CFBundleIconName without an asset catalog")
	}
	// The same list is repeated under CFBundleIcons, CFBundleIcons~ipad and legacy CFBundleIconFiles.
	if got := strings.Count(plist, "<string>AppIcon-"); got != 3*len(iosIconSizes) {
		t.Errorf("iOS Info.plist lists %d icon names, want %d (3 arrays x %d sizes)", got, 3*len(iosIconSizes), len(iosIconSizes))
	}
}

func TestIOSAppIconSet(t *testing.T) {
	want := map[int]bool{20: true, 29: true, 40: true, 58: true, 60: true, 76: true, 80: true,
		87: true, 120: true, 152: true, 167: true, 180: true, 1024: true}
	if len(iosIconSizes) != len(want) {
		t.Fatalf("iosIconSizes has %d entries, want %d", len(iosIconSizes), len(want))
	}
	for _, size := range iosIconSizes {
		if !want[size] {
			t.Errorf("unexpected icon size %d", size)
			continue
		}
		name := iosIconName(size)
		data, err := iosIconPNGs.ReadFile("iosicons/" + name)
		if err != nil {
			t.Errorf("embedded icon %s: %v", name, err)
			continue
		}
		img, err := png.Decode(bytes.NewReader(data))
		if err != nil {
			t.Errorf("%s is not a valid PNG: %v", name, err)
			continue
		}
		if b := img.Bounds(); b.Dx() != size || b.Dy() != size {
			t.Errorf("%s is %dx%d, want %dx%d", name, b.Dx(), b.Dy(), size, size)
		}
		// The source ICON0 is RGB without alpha; every shipped icon must stay opaque.
		if opaque, ok := img.(interface{ Opaque() bool }); !ok || !opaque.Opaque() {
			t.Errorf("%s has transparent pixels or an unexpected alpha model", name)
		}
	}
	entries, err := iosIconPNGs.ReadDir("iosicons")
	if err != nil {
		t.Fatal(err)
	}
	pngs := 0
	for _, entry := range entries {
		if strings.HasSuffix(entry.Name(), ".png") {
			pngs++
		}
	}
	if pngs != len(iosIconSizes) {
		t.Errorf("embedded iosicons/*.png count = %d, want %d", pngs, len(iosIconSizes))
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
	for _, name := range iosIconNames() {
		got, err := os.ReadFile(filepath.Join(bundle, name))
		if err != nil {
			t.Errorf("flat bundle lacks iOS icon %s: %v", name, err)
			continue
		}
		want, _ := iosIconPNGs.ReadFile("iosicons/" + name)
		if !bytes.Equal(got, want) {
			t.Errorf("bundle icon %s differs from the embedded icon", name)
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
	for _, want := range []string{"<string>eboot</string>", "<string>17.0</string>", "<key>UIFileSharingEnabled</key>"} {
		if !strings.Contains(plist, want) {
			t.Errorf("bundle Info.plist lacks %q", want)
		}
	}
	for _, want := range []string{"<key>CFBundleIcons</key>", "<key>CFBundlePrimaryIcon</key>",
		"<key>CFBundleIconFiles</key>", "<string>AppIcon-1024.png</string>"} {
		if !strings.Contains(plist, want) {
			t.Errorf("bundle Info.plist lacks icon key %q", want)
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
