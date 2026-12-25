// SPDX-License-Identifier: GPL-2.0-or-later

package emitter

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"ps4-recomp/pkg/elfloader"
	"ps4-recomp/pkg/target"
)

func TestEmitMainRunnerResolvesPathsAtRuntime(t *testing.T) {
	tests := []struct {
		name          string
		copyResources bool
	}{
		{name: "resources not copied"},
		{name: "resources copied", copyResources: true},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			e := &AsmEmitter{
				elf:           &elfloader.LoadedELF{EntryPoint: 0x1000},
				AppDir:        "/game",
				CopyResources: tt.copyResources,
			}
			path := filepath.Join(t.TempDir(), "main.c")
			if err := e.EmitMainRunner(path); err != nil {
				t.Fatal(err)
			}
			source, err := os.ReadFile(path)
			if err != nil {
				t.Fatal(err)
			}
			text := string(source)

			// The build host's app directory must not leak into the generated source; both the
			// guest thread and main resolve the /app0 root from PS4_APP_DIR at run time.
			if strings.Contains(text, "/game") {
				t.Fatalf("generated main.c bakes the build host's app directory:\n%s", text)
			}
			want := fmt.Sprintf("ps4_vfs_init(getenv(\"PS4_APP_DIR\"), %t);", !tt.copyResources)
			if got := strings.Count(text, want); got != 2 {
				t.Fatalf("generated main.c contains %d calls matching %q, want 2", got, want)
			}
			for _, also := range []string{
				`getenv("PS4_GUEST_IMAGE")`,
				`getenv("PS4RECOMP_DATA_DIR")`,
				`[ps4-recomp] Data root: `,
				`print_runtime_roots();`,
			} {
				if !strings.Contains(text, also) {
					t.Errorf("generated main.c lacks %q:\n%s", also, text)
				}
			}
		})
	}
}

// On iOS UIApplicationMain owns main(); the generated source exposes a boot function that the
// UIKit scene delegate calls after it has created the window.
func TestEmitMainRunnerIOSBootEntry(t *testing.T) {
	e := &AsmEmitter{
		elf:           &elfloader.LoadedELF{EntryPoint: 0x1000},
		AppDir:        "/game",
		CopyResources: true,
		Target:        target.IOSARM64,
	}
	path := filepath.Join(t.TempDir(), "main.c")
	if err := e.EmitMainRunner(path); err != nil {
		t.Fatal(err)
	}
	source, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	text := string(source)
	if !strings.Contains(text, "void ps4_ios_boot_guest(int argc, char **argv)") {
		t.Errorf("iOS main.c has no ps4_ios_boot_guest entry:\n%s", text)
	}
	if strings.Contains(text, "\nint main(") {
		t.Errorf("iOS main.c must not define main (UIApplicationMain does):\n%s", text)
	}
	if strings.Contains(text, "ps4_host_run_main_loop();") {
		t.Errorf("iOS main.c calls the desktop host run loop:\n%s", text)
	}
	if strings.Contains(text, "/game") {
		t.Errorf("iOS main.c bakes the app dir:\n%s", text)
	}
	want := `ps4_vfs_init(getenv("PS4_APP_DIR"), false);`
	if got := strings.Count(text, want); got != 2 {
		t.Errorf("iOS main.c contains %d calls matching %q, want 2", got, want)
	}
}
