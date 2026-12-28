// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"testing"
)

// TestSaveFunds drives the Android-1.9-equivalent iOS save-funds editor over
// invented CUSA04712 SYSDATA.SAV/param.sfo/param.bin fixtures.
func TestSaveFunds(t *testing.T) {
	bin := buildHostCFlags(t, "save_funds", []string{"-DOGMD_FUNDS_TEST_FAILPOINTS"},
		"../runtime/platform/ios/touch/Core/ogmd_save_funds.c")
	root := t.TempDir()
	if out, err := exec.Command(bin, root).CombinedOutput(); err != nil {
		t.Fatalf("save_funds: %v\n%s", err, out)
	}
}
