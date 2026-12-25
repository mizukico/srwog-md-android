// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

	"ps4-recomp/pkg/target"
)

func hasFlagPair(flags []string, first, second string) bool {
	for i := 0; i+1 < len(flags); i++ {
		if flags[i] == first && flags[i+1] == second {
			return true
		}
	}
	return false
}

func containsFlag(flags []string, want string) bool {
	for _, flag := range flags {
		if flag == want {
			return true
		}
	}
	return false
}

// The host-OS condition that caused P1-D01 must not decide the target flags: the same
// target.ABI has to produce the same clang triple whatever machine generated the build file.
func TestTargetCompileFlagsDependOnlyOnTarget(t *testing.T) {
	darwin := targetCompileFlags(target.DarwinARM64, true)
	if !hasFlagPair(darwin, "-target", "arm64-apple-darwin") {
		t.Fatalf("darwin flags = %q", darwin)
	}
	for _, want := range []string{"-mcpu=apple-m1", "-DRECOMP_ARM64_ASM=1"} {
		if !containsFlag(darwin, want) {
			t.Errorf("darwin flags lack %q: %q", want, darwin)
		}
	}
	if containsFlag(darwin, "arm64-apple-ios27.0") {
		t.Errorf("darwin flags mention the iOS triple: %q", darwin)
	}

	iosFlags := targetCompileFlags(target.IOSARM64, true)
	if !hasFlagPair(iosFlags, "-target", "arm64-apple-ios27.0") {
		t.Fatalf("ios flags = %q", iosFlags)
	}
	if !containsFlag(iosFlags, "-DRECOMP_ARM64_ASM=1") {
		t.Errorf("ios flags lack RECOMP_ARM64_ASM: %q", iosFlags)
	}
	if containsFlag(iosFlags, "arm64-apple-darwin") {
		t.Errorf("ios flags mention the macOS triple: %q", iosFlags)
	}

	if got := targetCompileFlags(target.AndroidARM64, true); got != nil {
		t.Errorf("Android compile flags should be left to its CMake project, got %q", got)
	}
}

func TestTargetLinkFlagsByTarget(t *testing.T) {
	darwin := targetLinkFlags(target.DarwinARM64, true)
	if !containsFlag(darwin, "-Wl,-dead_strip") || !containsFlag(darwin, "-framework") {
		t.Fatalf("darwin link flags = %q", darwin)
	}
	if idx := indexFlagPair(darwin, "-framework", "Cocoa"); idx < 0 {
		t.Errorf("darwin link flags lack Cocoa: %q", darwin)
	}
	if indexFlagPair(darwin, "-framework", "UIKit") >= 0 {
		t.Errorf("darwin link flags unexpectedly use UIKit: %q", darwin)
	}
	if containsFlag(darwin, "-Wl,--gc-sections") || containsFlag(darwin, "-lpthread") {
		t.Errorf("darwin link flags use GNU linker flags: %q", darwin)
	}

	iosFlags := targetLinkFlags(target.IOSARM64, true)
	if idx := indexFlagPair(iosFlags, "-framework", "UIKit"); idx < 0 {
		t.Errorf("ios link flags lack UIKit: %q", iosFlags)
	}
	if indexFlagPair(iosFlags, "-framework", "Cocoa") >= 0 {
		t.Errorf("ios link flags unexpectedly use Cocoa: %q", iosFlags)
	}
	if !containsFlag(iosFlags, "-Wl,-dead_strip") || !containsFlag(iosFlags, "-lz") || !containsFlag(iosFlags, "-lcurl") {
		t.Errorf("ios link flags lack expected libraries: %q", iosFlags)
	}
	if !containsFlag(iosFlags, "-lzstd") || !containsFlag(iosFlags, "AVFAudio") {
		t.Errorf("ios link flags lack the iOS zstd/AVFAudio pieces: %q", iosFlags)
	}
	if containsFlag(darwin, "-lzstd") {
		t.Errorf("darwin link flags changed unexpectedly: %q", darwin)
	}
	if got := targetLinkFlags(target.AndroidARM64, true); got != nil {
		t.Errorf("Android link flags should be left to its CMake project, got %q", got)
	}
}

func indexFlagPair(flags []string, first, second string) int {
	for i := 0; i+1 < len(flags); i++ {
		if flags[i] == first && flags[i+1] == second {
			return i
		}
	}
	return -1
}

// generateNinjaBuild must write a macOS build file for -target darwin on every host (P1-D01).
// The previous code keyed the target/framework flags off runtime.GOOS, so a Windows-generated
// build.ninja had no -target, no -framework and GNU linker flags.
func TestGenerateNinjaBuildIsTargetDriven(t *testing.T) {
	outDir := t.TempDir()
	incDir := filepath.Join(outDir, "include")
	if err := os.MkdirAll(incDir, 0o755); err != nil {
		t.Fatal(err)
	}
	cFile := filepath.Join(outDir, "a.c")
	sFile := filepath.Join(outDir, "a.s")
	if err := os.WriteFile(cFile, []byte("int a;\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(sFile, []byte(".text\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	bin := filepath.Join(outDir, "ps4_app")
	if err := generateNinjaBuild([]string{cFile, sFile}, outDir, []string{incDir}, bin, "2", false, false, target.DarwinARM64); err != nil {
		t.Fatal(err)
	}
	data, err := os.ReadFile(filepath.Join(outDir, "build.ninja"))
	if err != nil {
		t.Fatal(err)
	}
	text := string(data)
	for _, want := range []string{
		"-target arm64-apple-darwin",
		"-mcpu=apple-m1",
		"-DRECOMP_ARM64_ASM=1",
		"-framework Metal",
		"-framework Cocoa",
		"-Wl,-dead_strip",
	} {
		if !strings.Contains(text, want) {
			t.Errorf("darwin build.ninja lacks %q:\n%s", want, text)
		}
	}
	for _, unwanted := range []string{"-Wl,--gc-sections", "-lpthread", "-lm ", "apple-ios", "UIKit"} {
		if strings.Contains(text, unwanted) {
			t.Errorf("darwin build.ninja contains %q:\n%s", unwanted, text)
		}
	}

	// iOS is a Mach-O target too; its framework set swaps Cocoa for UIKit. Set a fake SDK
	// root so the -isysroot flag is deterministic on builders without Xcode.
	t.Setenv("IPHONEOS_SDKROOT", "/SDKs/iPhoneOS27.0.sdk")
	if err := generateNinjaBuild([]string{cFile, sFile}, outDir, []string{incDir}, bin, "2", false, false, target.IOSARM64); err != nil {
		t.Fatal(err)
	}
	data, err = os.ReadFile(filepath.Join(outDir, "build.ninja"))
	if err != nil {
		t.Fatal(err)
	}
	text = string(data)
	for _, want := range []string{
		"-target arm64-apple-ios27.0",
		"-isysroot /SDKs/iPhoneOS27.0.sdk",
		"-framework UIKit",
		"-framework Metal",
		"-DRECOMP_ARM64_ASM=1",
	} {
		if !strings.Contains(text, want) {
			t.Errorf("ios build.ninja lacks %q:\n%s", want, text)
		}
	}
	for _, unwanted := range []string{"apple-darwin", "-framework Cocoa", "-Wl,--gc-sections", "-lpthread"} {
		if strings.Contains(text, unwanted) {
			t.Errorf("ios build.ninja contains %q:\n%s", unwanted, text)
		}
	}
}
