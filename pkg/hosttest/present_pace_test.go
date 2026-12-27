// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"path/filepath"
	"runtime"
	"testing"
)

// TestPresentPace runs testdata/present_pace/main.c: the presenter's PS4_PRESENT_PACE policies
// (ps4_present_queue.c) against a fake clock. The program checks every case in one run.
func TestPresentPace(t *testing.T) {
	flags := []string{"-I../runtime/modules/libSceVideoOut"}
	if runtime.GOOS == "windows" {
		// Windows clang has no POSIX pthread.h/strings.h/clock_gettime. The present-pace binary
		// only calls the pure pacer functions; these test-only shims satisfy the queue's unused
		// synchronization stubs and let the same simulation run on Windows.
		compat := filepath.Join("testdata", "present_pace", "win_compat")
		flags = append(flags, "-I"+compat, "-include", filepath.Join(compat, "force.h"))
	}
	bin := buildHostCFlags(t, "present_pace", flags,
		"../runtime/modules/libSceVideoOut/ps4_present_queue.c")
	if out, err := exec.Command(bin).CombinedOutput(); err != nil {
		t.Fatalf("present_pace: %v\n%s", err, out)
	}
}
