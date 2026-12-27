// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

// TestFlipRateOverride runs tests/flip_rate_override_test.cpp: the W3179/W3180 diagnostic
// guest-flip-rate override policy plus W3203's runtime limit mapping (wheel fps -> flip-rate
// override), startup env/persisted precedence, diagnostic override 2 degradation, and the
// legacy presentation-limit default-off/no-double-gate policy.
func TestFlipRateOverride(t *testing.T) {
	if _, err := exec.LookPath("clang++"); err != nil {
		t.Skip("clang++ not found")
	}
	bin := filepath.Join(t.TempDir(), "flip_rate_override_test")
	if runtime.GOOS == "windows" {
		bin += ".exe"
	}
	src := filepath.Join("..", "..", "tests", "flip_rate_override_test.cpp")
	cmd := exec.Command("clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", src, "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("building flip_rate_override_test: %v\n%s", err, out)
	}
	out, err := exec.Command(bin).CombinedOutput()
	if err != nil {
		t.Fatalf("flip_rate_override_test: %v\n%s", err, out)
	}
	if !strings.Contains(string(out), "all passed") {
		t.Fatalf("flip_rate_override_test did not report all passed:\n%s", out)
	}
}
