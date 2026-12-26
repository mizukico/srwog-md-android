// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"embed"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// iosIconPNGs is the iOS app-icon set derived from the game's official ICON0 (512x512 RGB;
// see iosicons/README.md for the source and the resize pipeline). Embedding the PNGs keeps
// `ps4-recomp -target ios` self-contained: the packaged flat .app gets the icons even though
// there is no Xcode asset catalog / actool step in this build.
//
//go:embed iosicons/*.png
var iosIconPNGs embed.FS

// iosIconSizes are the distinct pixel sizes shipped in iosicons/: iPhone notification (40,
// 60), settings (58, 87), spotlight (80, 120) and home screen (120, 180); iPad notification
// (20, 40), settings (29, 58), spotlight (40, 80), home screen (76, 152) and iPad Pro (167);
// plus the 1024 App Store master.
var iosIconSizes = []int{20, 29, 40, 58, 60, 76, 80, 87, 120, 152, 167, 180, 1024}

// iosIconName is the bundle-root file name of the icon for this pixel size.
func iosIconName(size int) string { return fmt.Sprintf("AppIcon-%d.png", size) }

// iosIconNames lists the icon files in ascending pixel-size order.
func iosIconNames() []string {
	names := make([]string, 0, len(iosIconSizes))
	for _, size := range iosIconSizes {
		names = append(names, iosIconName(size))
	}
	return names
}

// iosIconListPlist renders the CFBundleIconFiles array items (the caller supplies the nested
// indentation). Every loose PNG is listed by its full file name; iOS then picks the size that
// fits the idiom and usage.
func iosIconListPlist(indent string) string {
	var b strings.Builder
	for _, name := range iosIconNames() {
		b.WriteString(indent)
		b.WriteString("<string>")
		b.WriteString(xmlEscape(name))
		b.WriteString("</string>\n")
	}
	return b.String()
}

// iosIconsPlistXML is the Info.plist block for the loose PNGs at the .app root. CFBundleIcons
// (and CFBundleIcons~ipad, since UIDeviceFamily includes both 1 and 2) points at
// CFBundlePrimaryIcon/CFBundleIconFiles; the top-level CFBundleIconFiles is the legacy fallback
// for tools that still read it. There is no CFBundleIconName: that key names an Assets.car
// asset, and this build ships no compiled asset catalog.
func iosIconsPlistXML() string {
	const nestedIndent = "                " // inside CFBundlePrimaryIcon/CFBundleIconFiles/array
	const flatIndent = "        "           // inside the top-level CFBundleIconFiles array
	return fmt.Sprintf(`    <key>CFBundleIcons</key>
    <dict>
        <key>CFBundlePrimaryIcon</key>
        <dict>
            <key>CFBundleIconFiles</key>
            <array>
%s            </array>
        </dict>
    </dict>
    <key>CFBundleIcons~ipad</key>
    <dict>
        <key>CFBundlePrimaryIcon</key>
        <dict>
            <key>CFBundleIconFiles</key>
            <array>
%s            </array>
        </dict>
    </dict>
    <key>CFBundleIconFiles</key>
    <array>
%s    </array>
`, iosIconListPlist(nestedIndent), iosIconListPlist(nestedIndent), iosIconListPlist(flatIndent))
}

// writeIOSIcons copies the embedded icon set into the flat .app root. The names are the same
// ones iosInfoPlist lists under CFBundleIcons/CFBundlePrimaryIcon/CFBundleIconFiles.
func writeIOSIcons(bundleDir string) error {
	for _, name := range iosIconNames() {
		data, err := iosIconPNGs.ReadFile("iosicons/" + name)
		if err != nil {
			return fmt.Errorf("read embedded iOS icon %s: %w", name, err)
		}
		if err := os.WriteFile(filepath.Join(bundleDir, name), data, 0o644); err != nil {
			return fmt.Errorf("write iOS icon %s: %w", name, err)
		}
	}
	return nil
}
