// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"testing"
)

// TestPresentLimit runs testdata/present_limit/main.c: the W3131 presentation-only 0/30/60 fps
// policy (ps4_present_limit.h) over 60/120 Hz displays and 20/30/60/120 fps inputs, plus the
// no-catch-up and bounded non-blocking queue models. It needs no nightlies, GPU or window.
func TestPresentLimit(t *testing.T) {
	bin := buildHostC(t, "present_limit")
	if out, err := exec.Command(bin).CombinedOutput(); err != nil {
		t.Fatalf("present_limit: %v\n%s", err, out)
	}
}
