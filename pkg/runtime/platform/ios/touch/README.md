# iOS touch layer (ported from android/native + android/app/src/main/java)

This subtree is the iOS target's touch/input layer for CUSA04712 01.01.  It was
ported from the Android port's Java/Kotlin-free UI stack and `ps4_null_input.c` /
`aot_direct_touch.cpp`; see the workspace docs `iOS-touch/docs/触屏模块设计.md` and
`iOS-touch/docs/Android触屏对照清单与验收项.md` for the full design, numbers and
device acceptance list.

Layout:

- `Core/` — portable C11: `ogmd_direct_touch.c` (guest-memory direct touch:
  0x01047090 view-proj, 0x1037b320/b324/b328 cursor, 0x19a3d690 intermission
  menu, 0x19a87838 tactical menus), `ogmd_ios_input.c` (the one ScePad backend:
  defines `scePad*`, `shim_scePadReadState/Read` and the guest-visible keyboard
  stubs; the shims drain one queued direct touch first, then read the pad),
  `ogmd_viewport.c` (published drawable-pixel game rect + revision),
  `ogmd_touch_target.c` (384x216 pixel classifier), `ogmd_gesture.c`,
  `ogmd_virtual_pad.c`, `ogmd_wheel.c`, `ogmd_save_slots.c` (save/load picker
  model and confirmation policy), `ogmd_save_bridge.h` (three-function contract
  implemented by `platform/ios/ps4_ios_save_dialog.c`).
- `UI/` — UIKit/CoreGraphics/GameController overlay: `OGMDTouchOverlayView`
  (single full-screen touch target: gesture routing, implicit left stick,
  double-tap confirm, two-finger cancel/pinch/swipe, long-press fast-forward,
  9-wing command wheel, optional virtual pad, speed badges, save/load panel,
  haptics, left-edge back), `OGMDGamepadBridge` (GCController poller feeding the
  same ScePad snapshot) and `OGMDTouchStyle` (CG plate material).
- `Assets/` — two optional decoration sprites copied from the Android port
  (`mecha_edge_anchor.png` 9,520 B, `mecha_radar_arc.png` 25,329 B).  The overlay
  draws geometric fallbacks if they are absent; `packageIOSApp` copies them to
  the `.app` root when the runtime tree is present.

Married to the iOS host:

- `platform/ios/ps4_ios_app.m` attaches the overlay to the root view before
  booting the guest and reports background surface loss.
- `platform/ios/ps4_ios_touch_host.m/.h` owns the overlay instance, the
  provisional scene state (0/1/2, 5 Hz poll with 3-tick hysteresis), surface
  freshness, the speed multiplier handler (ps4_vblank_set_speed) and the
  exit/background delegate callbacks.
- `modules/libSceVideoOut/ps4_metal_screen.m` inserts its Metal view below the
  overlay, publishes/invalidates `OgmdPresentedViewport` for the frame actually
  encoded/presented (GPU and CPU present paths) and reports surface freshness.
- `platform/ios/ps4_ios_save_dialog.c` is the Cocoa-free port of the Android
  headless `ps4_null_dialog.c` interactive LIST save/load dialog, plus the
  `ogmd_save_dialog_pending/snapshot/choose` bridge.  It replaces the excluded
  AppKit `ps4_savedata_dialog.m`.

Exclusions in `pkg/cli/ios.go`: `modules/libScePad/ps4_pad.m` and
`modules/libScePad/ps4_keyboard.m` must not be compiled for iOS because
`Core/ogmd_ios_input.c` defines the same ScePad/SceKeyboard strong symbols (the
AppKit keyboard caller is macOS-only anyway).

State at I2 (2026-12-26): compiles cleanly against iPhoneOS 27.1 for all 16 new
or changed units (`-c`, arm64-apple-ios27.0).  A local regeneration with the
previous generator binary produced a 452-unit iOS source set (it still
contained `ps4_keyboard.m`, which the updated ios.go now excludes) and all 452
units passed `-fsyntax-only` with that SDK.  Not yet linked locally (no
Go/Xcode in the authoring sandbox).  Known limits of this first integration:

- no Metal 384x216 frame sampler yet (`overlay.frameSampler = nil`): single taps
  use guest direct touch or fall back to CIRCLE; pixel-classified-only menus are
  not available until a sampler is wired;
- the scene state is a provisional guest-memory hint (intermission root menu,
  open command/unit menu, or neutral map with valid cursor/view-proj); the
  Android draw-metric classifier for battle/video scenes (state 2) is not ported
  yet, so smart speed never sees battle state and direct touch can stay enabled
  during a battle if the map cursor/image fields remain valid.  An engine
  classifier can override via `ps4_ios_touch_host_set_scene_state(0|1|2)`;
- the presenter currently presents an aspect-fit frame only; the overlay starts
  in that FIT_16X9 scale mode and the wheel's scale-cycle only changes the label
  and overlay mode (presenter stretch/smart modes are a follow-up);
- direct-touch guest addresses are inherited from the Android 01.01 work and
  still need the iOS `direct_touch_evidence.tsv` + on-device confirmation (see
  验收/iOS测试方案-借鉴Android.md); do not treat them as device-confirmed yet.

The host-agnostic C tests under `iOS-touch/TouchLayer/Tests/` (562 checks,
0 failures) cover the portable logic; run them after editing `Core/`.
