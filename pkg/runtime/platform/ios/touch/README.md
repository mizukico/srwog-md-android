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
  scene hand-over (the GNM/Metal classifier state is pushed here), surface
  freshness, the speed multiplier handler (ps4_vblank_set_speed), the on-demand
  frame sampler and display-scale handler, and the exit delegate callback.
  W3088: the iOS-only "second left-edge back within 2 s requests background"
  branch was removed (the Home indicator already backgrounds the app), so every
  left-edge right swipe just sends CROSS 120 ms and the 460 ms "◄ 返回" tab.
  The tab's vertical centre is `bounds.height * 0.30` (W3088) to clear the
  Dynamic Island on either landscape side; the 28 pt edge hot zone is unchanged.
  The old guest-memory hint poller only runs until the first flip
  announces the real classifier (or an external `set_scene_state` call).
- `modules/libSceVideoOut/ps4_metal_screen.m` inserts its Metal view below the
  overlay, publishes/invalidates `OgmdPresentedViewport` for the frame actually
  encoded/presented (GPU and CPU present paths) and reports surface freshness.
  Since W3076 its drawable is the whole screen backing and every present path
  blits the game image into the `ogmd_present_rect_for_scale` rectangle
  (Stretch / Smart 12% / Fit16x9; non-16:9 guest frames always Fit); the bars
  are cleared black and the same rectangle is what touch unprojection uses.
- `platform/ios/ps4_ios_save_dialog.c` is the Cocoa-free port of the Android
  headless `ps4_null_dialog.c` interactive LIST save/load dialog, plus the
  `ogmd_save_dialog_pending/snapshot/choose` bridge.  It replaces the excluded
  AppKit `ps4_savedata_dialog.m`.

Exclusions in `pkg/cli/ios.go`: `modules/libScePad/ps4_pad.m` and
`modules/libScePad/ps4_keyboard.m` must not be compiled for iOS because
`Core/ogmd_ios_input.c` defines the same ScePad/SceKeyboard strong symbols (the
AppKit keyboard caller is macOS-only anyway).

State at W3076 (2026-12-26): the three pieces left open at I2 are implemented.

- **Frame sampler**: `ps4_metal_screen_sample_frame()` (iOS) samples the picture
  the game just presented on demand: 384x216 RGBA8, row-major, top-left first,
  the whole presented surface (display-scale rectangle plus black bars), output
  gamma applied, no HUD and no overlay.  A request only sets a pending flag;
  the next present pass encodes one small linear-sampled render pass from the
  same `img` and rectangle and its completed handler reads the shared texture
  once, after the GPU is done, then calls the completion on the main thread
  (`NULL` when no frame served it in 150 ms).  Nothing is read back per frame
  and nothing is written to disk.  `overlay.frameSampler` is wired to it.  The
  overlay cuts the game content out of the whole-surface sample with the
  published viewport (`ogmd_touch_sample_extract_content`) before handing the
  Android-layout 384x216 pixels to `ogmd_touch_target_set_rgba`, and maps the
  finger with `ogmd_touch_sample_tile` (bars reject as tile -1).
- **Scene classifier 0/1/2**: `Core/ogmd_scene.c` is the Android
  `m1c_host.cpp:742-799` state machine with the same thresholds, candidates and
  frame counts.  `ps4_gnm_draw.mm` counts, at every encoded draw, the frame's
  draws (cumulative delta), depth-write draws, MRT>1 draws and the three battle
  pixel-shader hashes; at the flip (`ps4draw::Present`) it exchanges the
  per-flip counters and adds `ps4_h264_is_video_active()` (VideoToolbox decode
  within 1200 ms, `ps4_h264_vt.c`).  A committed transition calls
  `ps4_ios_touch_host_set_scene_state(0|1|2)`, so Smart speed can reach 2x and
  auto-skip can trigger.  The first flip announces the classifier as the scene
  owner and stops the provisional hint poller.  Hot path cost: five relaxed
  atomics per draw and one state-machine step per flip; transitions only log.
- **Display scale**: `ps4_metal_screen_set_display_scale(0|1|2)` is applied on
  the next present in both the GPU (`present_encode`) and CPU
  (`present_frame` / `present_texture`) paths.  The overlay's persisted
  `displayScaleMode` (Android default Stretch when unset) drives it through
  `displayScaleHandler`; labels/badges come from the same value.  The drawable
  now covers the screen backing, so Stretch/Smart/Fit are real changes in the
  picture, `ogmd_viewport_publish` reports the exact blitted rectangle, and
  touch + pixel sampling use it.  A frame whose raster aspect is not 16:9
  (guest-only title/movie frames) is always fitted, per Android's
  `original_aspect -> Fit16x9`.
- **Not done**: iOS has no ultrawide projection patch (Android's
  `Ps4RtUltrawide` only matches CUSA03219 anyway, not CUSA04712), so
  `original_aspect` is approximated from the frame's own raster aspect.  The
  presenter/classifier have not been exercised on a device.  The direct-touch
  guest addresses are still inherited from the Android 01.01 work: see
  `direct_touch_evidence.tsv` at the repository root (all rows Unconfirmed on
  iOS; no Anchor Trace / Arena Diff has been run).  An Android host
  `anchor/arena` artifact is not present in this repository either.

Local evidence: 7 changed units compile with `-c` (arm64-apple-ios27.0,
iPhoneOS 27.1 SDK, upstream clang 23.1.4); the host C tests under
`iOS-touch/TouchLayer/Tests/` pass (805 checks, 0 failures; includes the
Android classifier thresholds and the whole-surface sample mapping).  No Go
toolchain or ld64 link was available locally.

W3086 (first long device log: `scene 0 -> 1 (draws=503 dd=0 md=0 bps=0)` once,
never 2; map tap does not move the cursor):

- the classifier counters now use the Android definitions exactly.
  `ps4_gnm_draw.mm`'s `SceneNoteDraw` gets `SceneDepthWrite(regs[0xA200],
  key.depth != nil)` (raw `DB_DEPTH_CONTROL` depth-enable + depth-write bits and
  a bound depth attachment, as `vk_rasterizer_android.cpp:1225`) and
  `SceneMrtCount(ps->info.mrt_mask)` (`std::bit_width`, as
  `vk_rasterizer_android.cpp:3354`), not the render-state `rs.ds.depth_write`
  (which is cleared on depth clears) or a count of bound textures.  The battle
  PS hash test is unchanged (same `bininfo.shader_hash` both backends).
- default-on scene meters (stderr, no env): every 300 flips
  `[ios-touch] scene window: flips=300 state=.. draws(max)=.. dd(max)=.. md(max)=..
  bps(max)=.. enterHits=.. stayHits=.. vdecHits=..`; and for a battle-like frame
  (dd/md >= 20) at most once per 300 flips
  `[ios-touch] scene probe: draws=.. dd=.. md=.. bps=.. vdec=.. state=.. topPS=<low32>:<n>,...`
  so the next log shows whether the three Android battle-PS hashes ever appear.
  State transitions keep the existing `[ios-touch] scene x -> y (...)` line.
- default-on single-tap diagnostics (`host.diag` is always installed now):
  after the pixel classifier: `[ios-touch] tap tile=(x,y) menu=.. on_map=..
  action=.. scene=.. dx=.. dy=.. radar=.. best=.. finger=(..) bounds=..
  vp=(left,top,right,bottom WxH)`; for the map-confirm resample a
  `tap confirm-recheck ... reached=..` line; at the direct-tap call
  `[ios-touch] direct_on_tap ret=.. norm=(..) bounds=.. win=.. rev=..`; and a
  `tap PASS -> CIRCLE fallback` line when the guest-memory resolver rejected.
  `ogmd_direct_touch.c` logs every rejection of `on_tap`/`consume`/`resolve_tap`
  with a reason (`safe_zone`, `scene`, `suppressed`, `background`,
  `surface_stale`, `unproject`, `expired`, `revision`, `MAP_SAFEZONE`,
  `MAP_CURSOR_HALF`, `MAP_VP_DET`, `MAP_SAME_TILE`, `MAP_TELEPORT`,
  `MAP_CAS_FAIL`, `INTERMISSION_*`, `CMD7_MISS`, `UNIT_CMD_MISS`, ...).
- map BLOCK fallback: when the picture classifier detects the radar
  (`on_map`) but its cursor scan scores `best < 16` (BLOCK) even after its two
  resamples, the overlay now tries the guest-memory `direct_on_tap` path
  (Android just forgets).  If the tap was classified PASS, the existing
  direct-tap path is unchanged.  `OgmdTouchTarget.map_best` keeps the scan
  score for the diagnostic line.

W3093 (2026-12-26, device log: map tap -> `MAP on_map=1 BLOCK best=0` ->
direct fallback -> `MAP_CURSOR_READ_FAIL` -> CIRCLE; scene counters work):

- `ogmd_direct_touch.c`'s `guest_range()` now records why it refused the range:
  `bounds` (address/len outside the arena or `mem_size`), `gap` (range crosses
  an extent gap), `free_extent` / `reserved_extent` (with addr/size/prot/
  flags/name), `cross_end` (len crosses the extent), `prot` (want vs
  extent->prot, with name), `untracked` (no extent and outside the initial
  heap), `mincore_fail` (ret + errno + pages + page_size + page_start) and
  `nonresident` (vec bytes).  The detail is appended to
  `[ios-touch] MAP_CURSOR_READ_FAIL gx=.. gy=.. range: <detail>` once per tap
  (not per read; the `touch_diag` buffer is 640 bytes now).  A failed cursor
  write prints `MAP_CAS_RANGE_FAIL range: <detail>` too.
- On the first tap that reaches the resolver, `VM_EXTENT[0..23]` +
  `VM_EXTENT count=N ctx=..` are logged once (addr/size/prot/flags/mtype/
  free/reserved/name); a cursor read failure also prints `MAP_EXTENT cursor
  idx=.. ...` plus its prev/next neighbours.  No tap, no logs.
- The overlay logs `[ios-touch] tap sample stats: 384x216 mean=(r,g,b)
  lum=(min..max) scene=..` for every `on_map` + BLOCK sample (to compare gamma
  / brightness with Android's PixelCopy).
- Opt-in classifier sample dump (default OFF): set
  `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1` in `Documents/PS4Recomp/diag.env` (the
  app's existing `PS4_GNM_*` diag mechanism) and relaunch.  Then each
  `on_map && action==BLOCK` tap (scene map only) writes the 384x216 content
  sample the classifier consumed to `Documents/PS4Recomp/captures/
  tap_<epoch_ms>.png` (RGBA8, top-left first; at most 16 PNGs per run) and
  logs `[ios-touch] tap sample saved=<path> n=<n>/16 bytes=<n>`.  Without the
  env var nothing is written; the normal per-frame path has no extra work
  (sampling is only the on-demand tap sample).
- Why a cursor read fails is not yet known: the logged guess is decided by the
  new `range:` detail.  Candidates: (a) `prot` - the 2 GB direct_mem extent at
  0xfa00000..0x8fa00000 is not PROT_READ (guest protection bookkeeping), (b)
  `nonresident` / `mincore_fail` - the iOS 16 KiB page residency rule is too
  strict, (c) `untracked`/`free_extent` - extent list disagreement.  The arena
  is one mmap(PROT_READ|PROT_WRITE) covering all 6 GiB and sceKernelMprotect is
  bookkeeping only, so "drop the mincore check and read the arena directly"
  is a safe candidate fix to try once the log confirms the reason; the W3093
  commit keeps the original gate + diagnostics only.
