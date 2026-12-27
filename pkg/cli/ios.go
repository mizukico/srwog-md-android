// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"ps4-recomp/pkg/target"
)

// iOSRuntimeExcludedSources are the macOS/AppKit-only runtime sources that must not be compiled
// for -target ios. They fall into three groups:
//   - ps4_pad.m and ps4_keyboard.m: Cocoa/IOKit gamepad+keyboard backends, replaced by
//     iOS-touch's ogmd_ios_input.c (pad pulses, touch buttons, GCController bridge and inert
//     keyboard ABI stubs; the AppKit keyboard handler is never called from UIKit);
//   - ps4_settings.m: its iOS replacement is pkg/runtime/platform/ios/ps4_ios_settings.m;
//   - the AppKit dialog windows: replaced by the headless *_ui_* stubs in
//     pkg/runtime/platform/ios/ps4_ios_dialogs.m;
//   - ps4_savedata_dialog.m: its save-dialog shims fall back to the generated weak stubs in I1.
//
// ps4_metal_screen.m is NOT in this list: it is compiled for both hosts with #if TARGET_OS_OSX
// branches (UIKit/CAMetalLayer on iOS).
var iOSRuntimeExcludedSources = map[string]bool{
	"modules/libSceErrorDialog/ps4_error_dialog_ui.m":                     true,
	"modules/libSceGameCustomDataDialog/ps4_game_custom_data_dialog_ui.m": true,
	"modules/libSceIme/ps4_ime_ui.m":                                      true,
	"modules/libSceImeDialog/ps4_ime_dialog_ui.m":                         true,
	"modules/libSceInvitationDialog/ps4_invitation_dialog_ui.m":           true,
	"modules/libSceMsgDialog/ps4_msg_dialog_ui.m":                         true,
	"modules/libSceNpCommerce/ps4_np_commerce_ui.m":                       true,
	"modules/libSceNpProfileDialog/ps4_np_profile_dialog_ui.m":            true,
	"modules/libScePad/ps4_pad.m":                                         true,
	"modules/libScePad/ps4_keyboard.m":                                    true,
	"modules/libSceSaveDataDialog/ps4_savedata_dialog.m":                  true,
	"modules/libSceSystemService/ps4_settings.m":                          true,
}

// isRuntimeSourceForTarget reports whether a copied runtime source belongs to the selected
// target. rel is slash-separated and relative to the runtime directory.
//
// The runtime tree is shared by every host: files under platform/ios are iOS-only, and the
// AppKit-only .m files above are skipped on iOS. Everything else keeps the old behaviour.
func isRuntimeSourceForTarget(name, rel string, abi target.ABI) bool {
	if !isRuntimeSource(name) {
		return false
	}
	rel = strings.TrimPrefix(filepath.ToSlash(filepath.Clean(rel)), "./")
	if strings.HasPrefix(rel, "platform/ios/") {
		return abi.IsIOS()
	}
	// The Android fork's portable event queue uses pthread_condattr_setclock (not on Darwin) and
	// both queue implementations export the same kernel API. Mach-O targets (macOS and iOS) use
	// the kqueue ps4_equeue.c instead; the P1 workflow patched Darwin the same way.
	if abi.IsMachO() && rel == "kernel/equeue/ps4_equeue_android.c" {
		return false
	}
	if abi.IsIOS() && iOSRuntimeExcludedSources[rel] {
		return false
	}
	return true
}

// iosInfoPlist is the Info.plist of the flat game .app bundle. It is a device (iPhoneOS) bundle:
// no Contents/, no macOS keys. MinimumOSVersion is shared with the clang triple
// (iosDeploymentTarget), whose statically verified floor is 17.0.
func iosInfoPlist(appName string, meta bundleMeta) string {
	return fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>%s</string>
    <key>CFBundleIdentifier</key>
    <string>%s</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>%s</string>
    <key>CFBundleDisplayName</key>
    <string>%s</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>%s</string>
    <key>CFBundleVersion</key>
    <string>%s</string>
%s    <key>CFBundleSupportedPlatforms</key>
    <array>
        <string>iPhoneOS</string>
    </array>
    <key>DTPlatformName</key>
    <string>iphoneos</string>
    <key>LSRequiresIPhoneOS</key>
    <true/>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>MinimumOSVersion</key>
    <string>%s</string>
    <key>UIDeviceFamily</key>
    <array>
        <integer>1</integer>
        <integer>2</integer>
    </array>
    <key>UIRequiredDeviceCapabilities</key>
    <array>
        <string>arm64</string>
    </array>
    <key>UISupportedInterfaceOrientations</key>
    <array>
        <string>UIInterfaceOrientationLandscapeLeft</string>
        <string>UIInterfaceOrientationLandscapeRight</string>
    </array>
    <key>UISupportedInterfaceOrientations~ipad</key>
    <array>
        <string>UIInterfaceOrientationLandscapeLeft</string>
        <string>UIInterfaceOrientationLandscapeRight</string>
    </array>
    <key>UIRequiresFullScreen</key>
    <true/>
    <key>UIStatusBarHidden</key>
    <true/>
    <key>UIViewControllerBasedStatusBarAppearance</key>
    <true/>
    <key>UILaunchScreen</key>
    <dict/>
    <key>UIApplicationSupportsIndirectInputEvents</key>
    <true/>
    <key>UIApplicationSceneManifest</key>
    <dict>
        <key>UIApplicationSupportsMultipleScenes</key>
        <false/>
        <key>UISceneConfigurations</key>
        <dict>
            <key>UIWindowSceneSessionRoleApplication</key>
            <array>
                <dict>
                    <key>UISceneConfigurationName</key>
                    <string>Default Configuration</string>
                    <key>UISceneDelegateClassName</key>
                    <string>PS4IOSSceneDelegate</string>
                </dict>
            </array>
        </dict>
    </dict>
    <key>UIFileSharingEnabled</key>
    <true/>
    <key>LSSupportsOpeningDocumentsInPlace</key>
    <true/>
    <key>NSMicrophoneUsageDescription</key>
    <string>The game records audio from the microphone (voice chat and voice input).</string>
    <key>NSCameraUsageDescription</key>
    <string>The game uses the camera as a PlayStation Camera.</string>
</dict>
</plist>
`, xmlEscape(appName), xmlEscape(meta.BundleID), xmlEscape(meta.DisplayName), xmlEscape(meta.DisplayName),
		xmlEscape(meta.Version), xmlEscape(meta.Version), iosIconsPlistXML(), iosDeploymentTarget)
}

// packageIOSApp writes the flat iOS device bundle: <app>.app/<app>, Info.plist and the AOT
// guest_image.bin (21.7 MB). The multi-GB app0 data is deliberately NOT copied: it belongs in
// the user's Documents/app0 and is imported at run time (PS4_APP_DIR). Signing with a
// developer certificate/provisioning profile and making the IPA is the build Bot's step.
func packageIOSApp(cfg *Config, appName, compiledBin string) (string, error) {
	appName = filepath.Base(appName)
	if appName == "" || appName == "." || appName == string(filepath.Separator) {
		appName = "ps4_app"
	}
	bundleDir := filepath.Join(cfg.OutDir, appName+".app")
	// A flat iOS bundle holds the executable and Info.plist at its root.
	if err := os.RemoveAll(bundleDir); err != nil {
		return "", fmt.Errorf("remove old iOS app bundle: %w", err)
	}
	if err := os.MkdirAll(bundleDir, 0o755); err != nil {
		return "", fmt.Errorf("create iOS app bundle: %w", err)
	}

	bundleBin := filepath.Join(bundleDir, appName)
	if err := copyFile(compiledBin, bundleBin); err != nil {
		return "", fmt.Errorf("copy iOS executable: %w", err)
	}
	if err := os.Chmod(bundleBin, 0o755); err != nil {
		return "", fmt.Errorf("chmod iOS executable: %w", err)
	}

	// Keep the generated guest memory image beside the executable. It is small enough for the
	// app bundle (21,729,280 bytes); the 7.35 GB app0 content stays outside the IPA.
	guestImage := filepath.Join(cfg.OutDir, "guest_image.bin")
	if fi, err := os.Stat(guestImage); err == nil && !fi.IsDir() {
		if err := copyFile(guestImage, filepath.Join(bundleDir, "guest_image.bin")); err != nil {
			return "", fmt.Errorf("copy guest_image.bin into iOS bundle: %w", err)
		}
	}

	// iOS-touch HUD decoration sprites.  The overlay draws vector fallbacks when
	// they are missing, so a source-only checkout still packages; when the
	// runtime tree was copied into OutDir the two PNGs ride along in the bundle.
	for _, name := range []string{"mecha_edge_anchor.png", "mecha_radar_arc.png"} {
		sprite := filepath.Join(cfg.OutDir, "runtime", "platform", "ios", "touch", "Assets", name)
		if fi, err := os.Stat(sprite); err == nil && !fi.IsDir() {
			if err := copyFile(sprite, filepath.Join(bundleDir, name)); err != nil {
				return "", fmt.Errorf("copy %s into iOS bundle: %w", name, err)
			}
		}
	}

	// Loose PNG app icons at the bundle root; iosInfoPlist lists every one of these names under
	// CFBundleIcons/CFBundlePrimaryIcon/CFBundleIconFiles (no asset catalog in this build).
	if err := writeIOSIcons(bundleDir); err != nil {
		return "", err
	}

	meta := bundleMetaFor(cfg.AppDir, appName)
	// The build Bot may need a bundle id that matches its provisioning profile; let it override
	// the SFO-derived org.ps4recomp.<TITLE_ID> without editing the generated plist by hand.
	if override := strings.TrimSpace(os.Getenv("PS4RECOMP_IOS_BUNDLE_ID")); override != "" {
		meta.BundleID = override
	}
	plist := iosInfoPlist(appName, meta)
	if err := os.WriteFile(filepath.Join(bundleDir, "Info.plist"), []byte(plist), 0o644); err != nil {
		return "", fmt.Errorf("write iOS Info.plist: %w", err)
	}
	return bundleDir, nil
}
