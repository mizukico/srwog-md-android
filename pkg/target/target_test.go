package target

import "testing"

func TestParseABI(t *testing.T) {
	cases := []struct {
		in   string
		want ABI
	}{
		{"", DarwinARM64},
		{"darwin", DarwinARM64},
		{"macOS", DarwinARM64},
		{"macho", DarwinARM64},
		{"ios", IOSARM64},
		{"iOS-arm64", IOSARM64},
		{"iphoneos", IOSARM64},
		{"android", AndroidARM64},
		{"aarch64-linux-android", AndroidARM64},
		{"elf", AndroidARM64},
	}
	for _, c := range cases {
		got, err := ParseABI(c.in)
		if err != nil {
			t.Errorf("ParseABI(%q): %v", c.in, err)
			continue
		}
		if got != c.want {
			t.Errorf("ParseABI(%q) = %s, want %s", c.in, got, c.want)
		}
	}
	if _, err := ParseABI("windows"); err == nil {
		t.Fatal("ParseABI accepted an unknown target")
	}
}

func TestSymbolAndRelocations(t *testing.T) {
	if got := DarwinARM64.Symbol("fn_0x10"); got != "_fn_0x10" {
		t.Fatalf("Darwin Symbol = %q", got)
	}
	if got := AndroidARM64.Symbol("fn_0x10"); got != "fn_0x10" {
		t.Fatalf("Android Symbol = %q", got)
	}
	if got := DarwinARM64.PageOffset("_x"); got != "_x@PAGEOFF" {
		t.Fatalf("Darwin PageOffset = %q", got)
	}
	if got := AndroidARM64.PageOffset("x"); got != ":lo12:x" {
		t.Fatalf("Android PageOffset = %q", got)
	}
	if DarwinARM64.GuestSectionName() != "__TEXT,__recomp_guest" {
		t.Fatalf("Darwin section = %q", DarwinARM64.GuestSectionName())
	}
	if AndroidARM64.GuestSectionName() != ".recomp_guest" {
		t.Fatalf("Android section = %q", AndroidARM64.GuestSectionName())
	}
}

// iOS and macOS share the Mach-O object format: the iOS target only differs in the platform
// toolchain that consumes the emitted assembly.
func TestIOSMatchesDarwinObjectRules(t *testing.T) {
	if IOSARM64.IsELF() || !IOSARM64.IsMachO() || !IOSARM64.IsIOS() {
		t.Fatalf("IOSARM64 classification: IsELF=%v IsMachO=%v IsIOS=%v", IOSARM64.IsELF(), IOSARM64.IsMachO(), IOSARM64.IsIOS())
	}
	if DarwinARM64.IsIOS() || !DarwinARM64.IsMachO() || AndroidARM64.IsIOS() {
		t.Fatal("IOSARM64 classification leaked into another target")
	}
	pairs := []struct{ name, got, want string }{
		{"Symbol", IOSARM64.Symbol("fn_0x10"), "_fn_0x10"},
		{"FunctionSymbol", IOSARM64.FunctionSymbol(0x10), "_fn_0x10"},
		{"GuestSection", IOSARM64.GuestSection(), ".section __TEXT,__recomp_guest,regular,pure_instructions"},
		{"GuestSectionName", IOSARM64.GuestSectionName(), "__TEXT,__recomp_guest"},
		{"ConstSection", IOSARM64.ConstSection(), ".section __DATA,__const"},
		{"PageBase", IOSARM64.PageBase("_x"), "_x@PAGE"},
		{"PageOffset", IOSARM64.PageOffset("_x"), "_x@PAGEOFF"},
	}
	for _, p := range pairs {
		if p.got != p.want {
			t.Errorf("IOS %s = %q, want %q", p.name, p.got, p.want)
		}
	}
}
