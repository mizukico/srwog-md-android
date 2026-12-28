# iOS touch layer (ported from android/native + android/app/src/main/java)

This subtree is the iOS target's touch/input layer for CUSA04712 01.01.  It was
ported from the Android port's Java/Kotlin-free UI stack and `ps4_null_input.c` /
`aot_direct_touch.cpp`; see the workspace docs `iOS-touch/docs/触屏模块设计.md` and
`iOS-touch/docs/Android触屏对照清单与验收项.md` for the full design, numbers and
device acceptance list.

Layout:

- `Core/` — portable C11: `ogmd_direct_touch.c` (guest-memory direct touch:
  P->Rm->C camera VP since W3272, engine map-state cursor, 0x19a3d690
  intermission menu, 0x19a87838 tactical menus), `ogmd_ios_input.c` (the one ScePad backend:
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
  12-wing command wheel (wing 7 = FPS cap, 10 = pad layout, 11 = manual), optional editable
  virtual pad, speed badges, offline manual, save/load panel,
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
  W3159: the tab's vertical centre is `ogmd_back_tab_center_y(bounds.height)`
  (nominal 0.17 H; 68.34 pt on 874x402, clamped on old 210 pt notched sides;
  see the W3159 section below).  The 28 pt edge hot zone is unchanged.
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

- **Frame sampler**: `ps4_metal_screen_sample_frame()` (iOS) samples the game
  picture on demand: 384x216 RGBA8, row-major, top-left first, the complete game
  content alone (W3102: the frame's source texture `img` is mapped once,
  linearly, onto the complete 384x216 target), output gamma applied, no HUD and
  no overlay.  A request only sets a pending flag; the next present pass encodes
  one small render pass from the same `img` into a shared 384x216 texture and
  its completed handler reads that texture once, after the GPU is done, then
  calls the completion on the main thread (`NULL` when no frame served it in
  150 ms) with the presented viewport/revision of that sampled frame.  Nothing
  is read back per frame and nothing is written to disk.
  `overlay.frameSampler` is wired to it.  The overlay copies the RGBA sample
  directly to `_sampleRGBA` / `ogmd_touch_target_set_rgba` (no second cut or
  resample) and maps the finger with `ogmd_touch_sample_tile` using the
  viewport delivered with the sample; bars reject as tile -1.  A sample whose
  viewport/revision was superseded before its callback is retried.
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
`iOS-touch/TouchLayer/Tests/` pass (805 checks at W3076, 931 at W3102; includes
the Android classifier thresholds and the W3102 direct content sample
mapping).  No Go toolchain or ld64 link was available locally.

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
- map BLOCK fallback (W3086; **removed in W3102**): an on-map BLOCK used to try
  the guest-memory `direct_on_tap` path, whose failed range check then pulsed
  CIRCLE.  2604 showed every map cursor read was refused by the `prot=0x2`
  extent, so this turned a tap on another tile into an immediate confirm.  See
  W3102 below.  `OgmdTouchTarget.map_best` keeps the scan score for the
  diagnostic line.  If the tap was classified PASS the direct-tap path is
  unchanged (subject to W3102's no-Circle-on-reject rule).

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

W3102 (2026-12-26; after the W3098/W3100 review confirmed the sampling and
prot evidence above):

- **Direct content sample** (the core fidelity fix).  The iOS frame sampler no
  longer renders the display-scale rectangle plus black bars into part of the
  384x216 target and lets the overlay cut and upscale that part.  The complete
  presented source texture `img` is mapped once, linearly, onto the complete
  384x216 sample (`ogmd_touch_sample_geometry`: dst 0,0,384,216; source uv
  0..1,0..1).  For the 2604 Smart parameters (2622x1206 drawable, frame
  1920x1080, presented rect 110..2511 x 0..1206) the old content was 351.6
  columns wide and then bilinearly inflated to 384; the new sample has 384
  real columns over the whole frame, about 9.2% more, with no second resample
  and no bars.  `ogmd_touch_sample_content` and
  `ogmd_touch_sample_extract_content` were removed (their only caller was the
  overlay).
- **Sampled viewport/revision**: `ps4_metal_screen_sample_frame` completion now
  also receives the `OgmdPresentedViewport` and revision of the frame the
  sample was taken from (the geometry the presenter is about to publish;
  `ogmd_viewport_publish` bumps the revision only when the rectangle changed).
  The overlay checks `ogmd_viewport_equal` and the revision against
  `ogmd_viewport_read()`; a sample superseded by a layout change is retried.
  Tile mapping (`ogmd_touch_sample_tile`) and the map-move arrival recheck use
  that delivered viewport, never the state at callback time.  Three-mode host
  tests cover Stretch / Smart / Fit16x9 picture top-left/centre/bottom-right
  mapping and bar rejection.
- **Map BLOCK is terminal again (Android-aligned)**: the W3086 iOS-only
  `on_map && BLOCK -> direct_on_tap` fallback was removed.  After the two
  35 ms resamples a map BLOCK only logs `tap BLOCK(on_map) -> forget (no
  Circle, no direct)`, optional sample statistics/dump, and `forgetTactical`.
  No Circle pulse, no direct touch call.  A map MOVE still sends d-pad steps
  and confirms only when a 64 ms resample proves arrival (pixel CONFIRM or
  `reached_cell`) — `ogmd_touch_target_plan_after_move_recheck`; if the
  attempts run out it stays unconfirmed.  Double tap (immediate Circle) and
  tapping the current tile are unchanged.
- **No immediate Circle from a rejected map tap**: `forwardSinglePassTap`
  keeps the Android PASS -> direct path, but on scene 1 a rejected
  `direct_on_tap` now logs `tap PASS direct rejected on map -> drop` instead of
  pulsing Circle; the forwarded one-finger-tap path does the same.  On the
  guest thread `ogmd_direct_touch_consume` now gets a three-way resolution:
  handled (teleport/jump), deliberate pass-Circle (menu row confirm, dialogue
  safe zone, same map tile, cutscene lock) or reject (unreadable/invalid map
  cursor or view-projection, e.g. the 2604 `MAP_CURSOR_READ_FAIL` prot=0x2
  case).  Only pass-Circle pulses Circle(110 ms); reject logs
  `consume reject(no Circle)` and never writes.  The direct-touch resolver and
  its strict `guest_range`/half-tile gate + 128-bit CAS are otherwise
  unchanged; W3102 adds no write relaxation and no new guest write and the
  `0x1037b320` cursor remains Unconfirmed in `direct_touch_evidence.tsv`.
- **Tests/evidence**: `ogmd_touch_target_plan_after_sample` is the pure policy
  used by the overlay (BLOCK -> DROP, CONFIRM -> FINISH, MOVE/PASS/etc. ->
  DEFER); host tests pin it plus the moved-reached rule.  `direct_touch` host
  tests add the 2 GB `prot=PROT_WRITE` extent shape (no Circle, no cursor or
  CAS-word write) and assert half-tile/free-extent failures no longer pulse
  Circle; same-tile, cutscene-lock, safe-zone and menu confirm still do.
  `ogmd_touch_sample_geometry` / `ogmd_touch_sample_source_coord` tests cover
  the 1920x1080 -> 384x216 single-pass mapping and the three-mode tile edges.
  The host C suite is 931 checks, 0 failures.

W3108 (2026-12-26; build 2026122605: W3102 content-only sampling works, but
the map cursor still scores below 16 on real frames):

- **Evidence (2605, three content-only captures)**.  File names below are
  under `...\PS4Recomp\captures\`; each was replayed through the production
  `ogmd_touch_target.c`:
  * `tap_1798273142032.png` (tap tile 311,125): old best **0** (clear white
    four-arrow cursor, yet no candidate).  Arrow pixels measure neutral grey
    (123,125,126) with a (201,200,205) core and edges around 116.  The old
    white gate `r>150` kept only the brightest core: of the four arrowheads
    only the top one was marked, so no 3-corner candidate could form.
  * `tap_1798273245992.png` (tap tile 160,156): old best **8/8/12** (log
    retries).  Cyan arrows peak at (0,90,137) with dim edges (0,72,114).  The
    old `ally` gate `b>135, b-r>110, g-r>68` kept only the brightest line;
    the right/bottom corners scored 4+4 (one-arrow normalised 12), below 16.
  * `tap_1798273250058.png` (tap tile 197,112): old best **9/7/7**.  The same
    cyan cursor over the highlighted (blue) movement-range tiles: dim pixels
    fall below the old gate and a 3-corner candidate only reaches 7.
  * Later tap (190,122) was `MOVE best=19 dx=-1 dy=-3`; its three
    confirm-recheck frames were not saved (capture is only for BLOCK), and
    the recheck could not form a candidate under the old gates (best < 16).
- **Recoloured thresholds (measured, not just lowered `best<16`)**:
  * `white`: `r > 150` -> **`r > 80`**, the same upper bound `r < 253`,
    `b >= r-12`, `b <= r+34`, `|g-r| < 18`.  Observed white-arrow range is
    r 116..201 (pulse dim-to-core); r>80 keeps the dim arrows and still
    excludes the dark-blue map background (r<=30).  A 0.8x dimmed capture
    still detects (best 26), 0.6x still 17.
  * `ally`: `b>135, b-r>110, g-r>68` -> **`b>96, b-r>74, g-r>41`**, same
    `r<62, g<163`.  Observed cyan-arrow range b 113..192, g 60..133; the
    highlighted map fill is b<=56, g<=23.  0.8x dimmed captures still detect
    (best 19/18), 0.9x gives the original 21/20.
  * The `ally_card` bright-cyan fallback, `enemy` red rule, radius 11..21,
    tilt -4..4, corner arithmetic, one-arrow occlusion normalisation, and
    `best < 16` block gate are unchanged.  The white `+peak` stays for color 1.
- **Results on the three captures** (production C, real `tap` tile):
  * 2032: best **26**, cand centre (191,116) r16 -> `MOVE dx=4 dy=-3`
    (was BLOCK best=0).  This is the far-tap negative: it is a move, not a
    confirm; recheck with expand=false also reports MOVE.
  * 245992: best **21**, cand (154,157) r18 -> `CONFIRM` for tile (160,156)
    (was BLOCK best=8/8/12).
  * 250058: best **20**, cand (155,159) r17 -> `MOVE dx=-1 dy=-3` for tile
    (197,112) (was BLOCK best=9/7/7).
- **False-positive checks**: replaying all 16 real captures (13 old W3098
  whole-surface samples + these 3) gives exactly one candidate cluster per
  image where a cursor exists and none for `tap_1798265213500` (no cursor).
  11 of the 13 old captures now also detect their real cursor (was 3); the
  existing no-cursor sample stays BLOCK.  Threshold sweep: white-only
  relaxation down to r>60 stayed single-cluster; lowering the cyan floor to
  b>80 produced extra clusters near the bottom HUD bar (y~197..202), so 96
  keeps a margin above that.  Synthetic solid blue range tile (0,60,100),
  bright cyan block (0,120,180), grey block (123,125,126), radar corners and
  a grey grid all stay BLOCK (<16).  A synthetic white or cyan rhombus made
  from the measured colours (and 80% pulse-dimmed / top-arrow-occluded
  variants) is CONFIRM at its centre; the white variant reports a non-zero
  dx/dy MOVE for a far tap.  Residual: the old water-tinted pale-blue cursor
  in `tap_1798265185268` is still below threshold (best 10 with a dimmer test
  rule, best 0 at the shipped rule) - no false positive, but a future
  content-only sample over water is still evidence to collect.
- **Diagnostics**: `OgmdTouchTarget` gained `map_best_radius` (the radius of
  the best candidate even when `map_best < 16`; `center_x/center_y` already
  hold that candidate).  The always-on `tap tile=...` line and the
  `tap confirm-recheck ...` line now append `best=.. cand=(x,y,r)`; the
  recheck line also prints `best`.  No pixel dumps, no extra sampling, no
  change to W3102's map semantics (BLOCK is still terminal, MOVE only
  confirms when the recheck is reached).
- **Tests**: host C suite **963 checks, 0 failures**; new sections cover
  white cursor real colours, 80% pulse dim, top-arrow occlusion, cyan cursor
  real colours, and blue-tile / bright-cyan / grey-block negatives plus the
  preserved `map_best_radius`.


W3134 (2026-12-27; the user rejected W3133's standalone top-left chip; the
presentation-only FPS cap now lives in the radial command wheel; no change to
the core limit algorithm or to `ps4_metal_screen.*`):

> **Superseded in W3203 (below):** wing 7 is now a runtime guest flip-rate
> limit ("限帧"), not a presentation-only cap. `PS4_PRESENT_LIMIT` /
> `PS4_GNM_PRESENT_LIMIT` are retired; the history in this W3134 block is
> retained only as history.

- **Chip fully removed**: `OGMDRoutePresentLimit`, `_presentLimitTouch`, the
  chip rect/hit rect/text/shown helpers, the top-left drawing, and all
  `touchesBegan/Moved/Ended/Cancelled` chip handling are gone.  There is no
  ordinary-play touch hit area for FPS any more; the only entry is the wheel
  wing below.  `ogmd_present_limit_chip_rect` and `OgmdPresentLimitRect` were
  deleted from Core with their tests, so no dead chip code remains.
- **Wing order (10 total, 5 visible slots)**: 0 speed, 1 skip scene, 2 command
  list, 3 unit details, 4 cycle unit, 5 auto-skip, 6 display scale, **7 FPS
  cap**, 8 workshop, 9 virtual pad.  `OgmdWheelAction` now has
  `OGMD_WHEEL_PRESENT_LIMIT = 7`, `OGMD_WHEEL_WORKSHOP = 8`,
  `OGMD_WHEEL_VIRTUAL_PAD = 9`; the Android original order (speed..vpad) is
  otherwise preserved, with the iOS-only cap inserted directly below display
  scale.  Core: `OGMD_WHEEL_WING_COUNT = 10`,
  `OGMD_WHEEL_MAX_SCROLL = 5.0f`, `OGMD_WHEEL_VISIBLE_SLOTS = 5`; a
  `_Static_assert` pins `WING_COUNT - VISIBLE_SLOTS == MAX_SCROLL`.
  `ogmd_wheel_slot_visibility` uses the visible-slot last index (0..4) so the
  visible window is unchanged.  Scrolling to 3 shows wing 7 at slot 4; fully
  down (5) shows wings 5..9 with wing 7 at slot 2.  The bottom scroll chevron
  already keys on `OGMD_WHEEL_MAX_SCROLL`, so it disappears only at 5; all
  hit/detent/snap/rubber-band limits follow the same constant.
- **Label/icon/state**: wing 7's label is the three-state helper text
  **"限帧 原" / "限帧 60" / "限帧 30"** from
  `ogmd_present_limit_label(_presentLimitFPS)`.  Its new line icon (case 7 in
  `drawWingSymbol:`) is a small clock/gauge: circle, four hour ticks and two
  hands — distinct from the unit-details glyph.  The old workshop lines icon
  and virtual-pad pill icon moved to cases 8/9; labels and the cyan active
  accents for workshop/virtual pad moved to 8/9 respectively.  Wing 7 is
  `OGMD_ICE` when original, `OGMD_CYAN` at 60 and `OGMD_GOLD` at 30.  Labels
  use the existing centred auto-shrink text (`maxWidth 94*sx`), so "限帧 60"
  fits in the fixed wing width.
- **Interaction**: `fireWheelWing:atX:` case 7 = haptic key, then
  `cyclePresentLimitFPS`, then `return` (the wheel stays open like display
  scale).  Cycle is **original(0) -> 60 -> 30 -> original**; 45 never
  appears.  The handler contract and persistence are unchanged from W3133:
  `presentLimitHandler(requested)` maps to the host's
  `ps4_metal_screen_set_present_limit` (0/-1 status) + accepted-value read;
  only `accepted == requested && accepted ∈ {0,30,60}` updates
  `_presentLimitFPS`, writes `NSUserDefaults` **`moon_present_limit_fps`**,
  and logs `[ios-touch] present limit: user A -> B (persisted)`.  A reject
  keeps the old value, persists nothing and logs the error.  The host seed
  `overlay.presentLimitFPS = ps4_metal_screen_present_limit()` stays, so the
  initial label/cycle start is the core's effective value even with an env
  override.  Env override still wins next launch unless removed; the value
  survives background/foreground (ivar never reset).
- **Touch routing**: the standalone `routeForNewTouchAtPoint` checks and
  route cases are deleted.  A tap on wing 7 arrives through the wheel's
  `ogmd_wheel_hit_node` (now 10 wings / max scroll 5), into
  `wheelTouchEnded -> fireWheelWing:`, so it consumes only the wheel gesture
  and cannot leak to Tactical/pixel-classifier/direct touch/long-press.
  Picker/gauge/handle/pad priorities are unchanged.  Hot highlight works for
  wing 7 through `_wheelHot` like the other wings.
- **Tests / build**: host C **1023 checks, 0 failures** (W3108 963 plus the
  wheel/growth and FPS cycle tests; the deleted W3133 chip-rect checks are
  gone).  New/updated tests cover 10 wings, max scroll 5, the
  `WING_COUNT - VISIBLE_SLOTS == MAX_SCROLL` invariant, wing 7 hit at scrolls
  3 / 4.5 / 5, neighbours 5/6/8/9 still hit, old wing 8/9 targets at the
  bottom slots, rubber-band/detent/snap at 5, and 0->60->30->0 with 45
  rejected.  `ogmd_wheel.c`, `ogmd_present_limit.c`, `OGMDTouchOverlayView.m`
  and `ps4_ios_touch_host.m` compile with the real iPhoneOS 27.1 SDK / clang
  23.1.4 at `-target arm64-apple-ios27.0 -c -O2` — see W3134 self-check log
  for the exact warning list (no new warnings expected).
- **Device check**: open the right-edge wheel, scroll down past display scale
  (two slots; scroll cue at bottom), see **限帧 原** directly below **畫面全屏 /
  畫面智能 / 原生 16:9**, and tap it three times — the wheel remains open and
  the label cycles 原 → 60 → 30 → 原.  Log: `[ios-touch] present limit: user
  0 -> 60 (persisted)` + `[metal-screen] present limit 60 fps (set)`; the
  existing `[metal-screen] present: displayed …` / `present limit … admitted
  … dropped by limit …` stats show the presented rate.  Relaunch (remove env
  first) to confirm `moon_present_limit_fps` reloads.

W3203 (2026-12-27; wing 7 now paces guest flips at runtime instead of
throttling presentation):

- **Semantics**: the same wing 7, label and cycle remain (`限帧 原 -> 60 -> 30 ->
  原`, 10 wings, scroll/hit/animation unchanged). `原` = no guest flip-rate
  override; `60` = force flip-rate override `0` (60 Hz); `30` = force override
  `1` (30 Hz). The override is the existing `_Atomic
  g_guest_flip_rate_override` consumed by `effective_guest_flip_rate` on the
  next pacing/step-pacer decision; no restart or asset reload. The old
  presentation-only `g_present_limit` gate and `PS4_PRESENT_LIMIT` /
  `PS4_GNM_PRESENT_LIMIT` env readers were removed from `ps4_metal_screen.m`
  (the pure `ps4_present_limit.h` policy and its historical host test remain
  internal and are no longer called from present paths).
- **API / persistence**: `ps4_metal_screen_set_runtime_limit_fps(int fps)`
  accepts `0/30/60`, returns `0` or `-1` (invalid keeps the previous state),
  and `ps4_metal_screen_runtime_limit_fps()` returns the accepted wheel value
  `0/30/60`; both are thread-safe via the atomic and a `dispatch_once` startup
  load. The touch host handler calls this setter/getter and the overlay keeps
  persisting the accepted value under the same `NSUserDefaults` key
  `moon_present_limit_fps` (old saved `30`/`60` take the new semantics at
  once). The overlay property name `presentLimitFPS` is kept for a minimal
  diff; logs now say `[ios-touch] runtime limit` and `[metal-screen] runtime
  limit`.
- **Startup / env precedence**: before the first pacing, the core loads
  `moon_present_limit_fps` (valid 0/30/60; missing or invalid -> original and
  a log) and maps it (`0 -> no override`, `60 -> override 0`, `30 -> override
  1`). A valid diagnostic `PS4_GNM_FORCE_FLIP_RATE=0|1|2` still wins over the
  persisted/default value for that launch and is not persisted. Any later
  wheel setter call supersedes the env/default choice for the rest of the
  process; env is not re-applied. Legacy `PS4_PRESENT_LIMIT` /
  `PS4_GNM_PRESENT_LIMIT` never affect pacing (a non-empty legacy env only
  logs a retired warning). `PS4_GNM_FORCE_FLIP_RATE=2` (20 Hz) remains active
  for pacing; because the wheel has no 20 Hz state, its getter/label degrades
  to `原` (0) without crashing, and the next wheel tap sets a normal value.
- **Logs**: `[metal-screen] runtime limit: <fps/original> (source:
  moon_present_limit_fps|PS4_GNM_FORCE_FLIP_RATE|user wheel; guest flip rate
  override N)` and, when the pacing source changes, the existing `[metal-screen]
  guest flip rate N paced by ...` line now ends with `[runtime limit: ...,
  source ...]`. `[ios-touch] runtime limit: user A -> B (persisted)` and the
  host `touch runtime_limit request=... rc=... accepted=...` are the new
  touch logs.
- **Tests**: `tests/flip_rate_override_test.cpp` (also run by `go test
  ./pkg/hosttest -run TestFlipRateOverride`) covers the 0/30/60 <-> override
  mapping, original preserving the guest rate, round-trip persisted values,
  env-wins precedence, override 2 degradation, and the legacy presentation
  module staying default-off (no double gating).

W3213 (2026-12-27; runtime limit is now a wall-clock target under the speed
warp):

- **Bug / semantics**: r013's runtime `30` at `2x` became about 60 displayed
  fps because the guest flip-rate divider/step-pacer cap was applied on the
  warped guest timeline (`30 Hz guest` = 60 wall frames at 2x). An active
  runtime limit (wheel or `PS4_GNM_FORCE_FLIP_RATE` override) now multiplies
  the guest vblank divider by `ps4_vblank_speed()`:
  `guest_divider = base_divider(limit) * speed`; the wall period stays
  `base_divider / 60` (`60/30/20` wall fps at `1x/2x/3x`). `原` (no override)
  does not cap by wall time: it keeps the guest's base divider and follows
  `speed` (60 guest -> 120 wall at 2x on a 120 Hz panel; 3x policy is tested
  for future use without changing the current UI/vblank clamp). The vblank
  clock's 2x guest time is untouched; runtime limit changes only when frames
  are presented, not guest logic speed.
- **Code**: pure conversion helpers `ps4_flip_guest_divider_for_speed` /
  `ps4_flip_wall_period_for_speed` in `ps4_flip_rate_override.h`;
  `ps4_display_paces_wall_hz`, `ps4_flip_pacer_plan_speed` and
  `ps4_step_pacer_cap_speed` in `ps4_present_queue.{c,h}` (the old
  `ps4_flip_pacer_plan` / `ps4_step_pacer_cap` remain 1x wrappers).
  `ps4_metal_screen.m` `pace_frame` step path and `pace_vblank` use the
  speed-aware functions; fixed-Hz `min_duration` is computed from the wall
  period, and guest-timeline deadlines still use guest ticks. Speed/limit
  changes are read on the next frame; changing the divider reuses the
  last guest tick / planner state (no long stall or burst).
- **Logs**: the pacing line now reads e.g. `guest flip rate 1 (base divider
  2, guest divider 4, speed 2x, wall target 30.0 fps) paced by ... [runtime
  limit: 30 fps, source: user wheel]`. The runtime-limit setter log includes
  speed, guest divider and wall target. The old `PS4_PRESENT_LIMIT` envs remain
  retired; `[ios-touch] runtime limit` persistence is unchanged.
- **Tests**: `tests/flip_rate_override_test.cpp` covers the speed 1/2/3 x
  base 60/30/20 conversion; `pkg/hosttest/testdata/present_pace/main.c` adds
  a wall-clock display simulation for speed 1/2/3 x original/60/30/20 on
  fixed 60/120 Hz and adaptive 120 Hz (average and maximum intervals),
  original-at-2x no-cap, future 3x policy at 240 Hz, immediate switch
  recomputation, and `ps4_step_pacer_cap_speed` (same speed x rate matrix).

W3153 (2026-12-27; radar-less map probe for the attack-target screen; built on
the W3149 read-only report):

> **Superseded default and probe rules (W3164, below).**  Real 2026-12-27
> attack frames (52972/53778/54262) showed this default-on probe accepted
> top-HUD legend white candidates (best 18/20/19 at centers (134,25)/(134,24)/
> (119,25)) and red-ground enemy candidates, while the real pink-tinted white
> cursor was not marked.  W3164 changes the switch to **default OFF, opt-in
> only** (`PS4_GNM_TOUCH_NO_RADAR_MAP=1`) and replaces the probe detector as
> described in the W3164 section.  The W3153 PASS-sample capture, recheck
> wiring and diagnostic fields remain.
>
> **W3169 update**: after the r010 real tap samples, the corrected probe is
> safe to be **default ON** again (only the exact `PS4_GNM_TOUCH_NO_RADAR_MAP=0`
> disables it); W3164's default-OFF stop applied only to that intermediate
> commit.  See the W3169 section for the new acceptance rules and tests.

- **Why**: in the attack/target-selection screen the top-right radar can be
  hidden or tinted, so `radar()` (the four cyan patches at 324/13, 307/32,
  346/33, 325/54) is false.  `ogmd_touch_target_tap()` then returns PASS
  without ever running `map_tap()`, and PASS falls to the guest direct-touch
  fallback whose cursor read is refused by the `prot=0x2` extent.  W3149's
  report has the full evidence.
- **Core probe**: `ogmd_touch_target_map_probe(t, x, y, expand_cursor,
  &probe_best)` (exported in `ogmd_touch_target.h`) is called by the overlay
  only when all of these hold: `_sceneState == OGMD_SCENE_MAP`, the ordinary
  `ogmd_touch_target_tap()` returned `OGMD_HIT_PASS`, and the A/B switch below
  is enabled.  It reuses `map_tap()` verbatim (no copied algorithm) and
  accepts only **`map_best >= 16`**, the same gate as normal map taps.  On a
  hit it sets `menu=MAP`, `on_map=true` and returns map_tap's result: MOVE /
  CONFIRM, or BLOCK when map_tap's card/tap guard returns BLOCK (that BLOCK is
  kept as a map BLOCK and never falls back to PASS/direct).  On a miss it
  restores the plain-PASS state (`menu=NONE`, `on_map=false`, dx/dy=0,
  center/radius/map_best/map_best_radius cleared) and returns PASS.  The
  optional `probe_best` out-param reports the scan score even on a miss.
  `radar()` thresholds, the W3108 white/ally gates, `best < 16`, W3102's
  BLOCK-forget / no-Circle / MOVE-only-when-reached rules, and the guest
  direct-touch gate are untouched; the probe never writes guest memory.
- **Overlay wiring**: both `ogmd_touch_target_tap` call sites use the same
  fallback: the initial sample (`sampleDidCompleteWithRGBA...`, expand=true)
  and the `_confirmTile` arrival recheck (expand=false) inside the MOVE loop.
  Without the recheck probe an attack-state MOVE could never reach
  CONFIRM/reached.  There are no other callers.  On probe-hit BLOCK the
  existing `plan_after_sample`/retry logic treats it as a map BLOCK (stats,
  optional capture, forget; no direct, no Circle); on a hit MOVE/CONFIRM the
  existing `finishAction`/`plan_after_move_recheck` path is unchanged.
- **A/B switch**: `PS4_GNM_TOUCH_NO_RADAR_MAP` is read with `getenv` on each
  tap (same mechanism as the existing capture switch; `diag.env` accepts
  every non-empty `PS4_GNM_*` key).  **Default ON when unset**; only the
  exact value `0` disables the probe.  `PS4_GNM_TOUCH_NO_RADAR_MAP=0` in
  `Documents/PS4Recomp/diag.env` gives the old behavior without rebuilding.
- **Diagnostics**: the always-on initial-tap line and the confirm-recheck line
  now append `probe=<0|1> probeBest=<score|-1> radarCounts=(c1,c2,c3,c4)`
  (`radar=` was already on the initial line and is also on recheck now).
  `probe=1` means the probe was attempted and accepted (`probeBest >= 16`);
  `probeBest=-1` means it was not attempted.  On a miss `best=0` (the restored
  PASS state) but `probeBest` carries the score.  `radarCounts` are the four
  `cyan_rect` counts behind `radar()`, so a log can distinguish a hidden
  radar (all low) from a tinted one without a screenshot.
- **Opt-in sample for attack-state taps**: reuse
  `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1`.  On an **initial** tap whose ordinary
  result is PASS in scene MAP (the first sample of that tap only, so retries
  do not spam PNGs), the same 384x216 `_sampleRGBA` is saved through the
  existing `tap_<epoch_ms>.png` capture path.  It shares the existing 16 PNGs
  per run cap.  If a file with the same millisecond name exists, a `_1`,
  `_2` … suffix is added before writing (never overwrite an earlier sample).
  Default OFF: no file and no extra stats loop without the env var.  Existing
  `on_map && BLOCK` captures still work as before; a probe-hit BLOCK after an
  original PASS does not save the same sample twice.
- **Tests**: host C **1064 checks, 0 failures** (W3134 1023 + W3153 additions).
  New `touch-target/radar-less-map-probe` synthetic cases use the
  W3149 red background (150,30,30), no radar corners and cyan (0,90,137) or a
  bright blue (0,120,220) cursor: ordinary tap is PASS, probe returns MOVE /
  CONFIRM; no-cursor red background probe stays PASS and restores every state
  field; probe-hit card-guard BLOCK stays a map BLOCK with on_map=true and
  dx/dy=0; a moved-to-goal cursor with radars still absent rechecks via the
  probe to CONFIRM/reached; the normal radar-present path still uses ordinary
  tap MOVE unchanged.  `ogmd_touch_target_radar_counts` counts the four 81/81
  cyan patch pixels.  Existing 1023 checks are unchanged.
- **Known remaining (need real attack-state PNG)**: the synthetic red
  background already makes `enemy_card=true` (it fills both cardRail rows and
  zeroes `x38..136,y114..189` / blocks taps inside that rect); the probe does
  not fix that.  Also a darker pure-blue cursor with `g-r <= 41` still misses
  the W3108 ally gate.  The opt-in PASS capture plus `probe=..probeBest=..`
  logs are what the next build needs to confirm whether either remains.
- **Device check**: put `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1` (and optionally
  `PS4_GNM_TOUCH_NO_RADAR_MAP=0` for an A/B run) in
  `Documents/PS4Recomp/diag.env`, reproduce the red-tile attack state and tap
  an enemy.  Expected with fallback on:
  `tap tile=... menu=MAP on_map=1 action=MOVE ... radar=0 probe=1
  probeBest=.. radarCounts=(...)` then
  `tap confirm-recheck ... on_map=1 action=CONFIRM reached=1 ... probe=1` and
  `tap sample saved=.../tap_<ms>.png`.  If it logs `radar=0 ... action=PASS
  probe=0 probeBest=<16`, the radar-less cursor still is not recognised and
  the saved PNG gives the red/blue pixel distribution for the next fix.

W3159 (2026-12-27; move the left-edge "◄ 返回" pull-tab higher; only its y
centre changes):

- **Problem**: the W3088 centre at `bounds.height * 0.30` (120.6 pt on 402 H)
  sat inside / right beside the long (~210 pt) side camera-indent area of
  older notched iPhones in landscape.  The user asked for the tab just below
  the top-left corner curve ("贴着圆角下边缘").
- **Core helper**: `Core/ogmd_back_tab.c/.h` exports
  `double ogmd_back_tab_center_y(double view_height)`.  Nominal centre is
  `0.17 H` (874x402 -> 68.34 pt, top 51.34, bottom 85.34).  To keep the old
  812x375 phone clear, centre is clamped to
  `H/2 - tabH/2 - 105 - 3` (old notch estimated 210 pt tall, centred, with a
  3 pt gap); 375 therefore uses 62.50 instead of 63.75.  For valid heights the
  tab stays in the view (`top >= 0`, `bottom <= H`); below 34 pt (cannot fit)
  it is centred.  The overlay calls this helper for `cy` and nothing else.
- **Numbers** (tab height unchanged 34 pt; `old notch top = H/2 - 105`):

  | view height | centre | top | bottom | old-notch top | gap |
  |---|---|---|---|---|---|
  | 375 (812 wide) | 62.50 | 45.50 | 79.50 | 82.50 | 3.00 |
  | 390 (844 wide) | 66.30 | 49.30 | 83.30 | 90.00 | 6.70 |
  | 393 (852 wide) | 66.81 | 49.81 | 83.81 | 91.50 | 7.69 |
  | 402 (874 wide) | 68.34 | 51.34 | 85.34 | 96.00 | 10.66 |
  | 414 (896 wide) | 70.38 | 53.38 | 87.38 | 102.00 | 14.62 |
  | 430 (932 wide) | 73.10 | 56.10 | 90.10 | 110.00 | 19.90 |

  On 874x402 the top edge (51.34) sits at the end of the top-left corner
  curve; if the real corner radius is a few points larger, the system screen
  corner mask naturally trims that tiny top-left sliver while the text (14 pt
  centred at 68.34, around 60..77 pt) stays fully clear.  For 375 H the
  bottom is 79.50, 3 pt above the estimated old 210 pt notch top 82.50.  This
  is the deliberate "tucked under the corner" look, not a calculation
  overflow; no other geometry is changed.
- **Unchanged**: left-edge right-swipe gesture, CROSS 120 ms, 460 ms
  ease/fade, `◄ 返回` label, W3088 (no double-back-to-background),
  `tabW = max(72, textW + 26)`, `tabH = 34`, chamfer 9, font size/colour,
  safe-area-inset / 28 pt hot zone / touch routing.  Only the tab's vertical
  centre expression changed (plus its pure helper/tests/docs).
- **Tests**: host C **1134 checks, 0 failures** (W3153 1064 + 70 W3159
  checks).  `back-tab/center-y` asserts centre/top/bottom for heights
  375/390/393/402/414/430, `top>=0`, `bottom<=H`, old-notch 3 pt clearance,
  and `cy < 0.30 H`; `back-tab/small-height` covers 34/50/100/200 pt, a
  20 pt view centred, zero/negative/NaN/Infinity -> 0 and a tall 2000 pt
  view.  The helper source is in `run_host_tests.ps1`; independent
  `iOS-touch/TouchLayer/Core` is synced.
- **Build**: `OGMDTouchOverlayView.m` and `ogmd_back_tab.c` compile with the
  real iPhoneOS 27.1 SDK / clang 23.1.4, `-target arm64-apple-ios27.0 -c -O2`
  with **no warnings** (2/2 OK).  Not verified on a device in this task.

W3164 (2026-12-27; corrected attack-target probe; opt-in, default OFF):
> **Superseded by W3169 below**: the detector rules gained a weak-runner-up
> margin rule, a 14-point bright-red bracket floor, a near-goal confirm-recheck
> rule and the normal-map radar-shadow guard; the switch is default ON again.
> This W3164 section is kept as the historical W3162/W3164 evidence and base
> detector description.

- **Evidence**: the read-only replay report
  `_i1_selftest\触屏-攻击态真实抓帧回放-20261227.md` (workspace, W3162)
  reconstructed the 384x216 classifier input from three real 1920x1080
  attack-target dumps: 52972 (cursor on own unit), 53778 (white four-arrow
  cursor), 54262 (enemy red brackets + enemy card).  `radar()` is 0 on all
  three (`radarCounts` (17,40,32,21)/(17,35,32,21)/(17,35,31,21), first
  rect 17 <= 23).  The old W3153 probe (re-running W3153 `map_tap` rules)
  returned false MOVE candidates from the top HUD legend / red danger ground
  on every frame (best 18/20/19, centers (134,25),(134,24),(119,25)) and
  would emit bogus d-pad steps.  The real white cursor is pink-tinted by the
  red ground, e.g. (251,235,232)/(204,188,184), and missed W3108's
  `b >= r-12`; the salmon ground (210,133,105) filled the old enemy gate.
  53778 has no card but old `card_rail` set `enemy_card=1` from the red
  ground (rows 122/181: 75/70 of 78); 52972/54262 have genuine ally/enemy
  cards (78/78 both rows).
- **Default OFF / opt-in only (security fix)**: `OGMDNoRadarMapFallbackOn`
  now calls `ogmd_touch_target_no_radar_probe_enabled(getenv(
  "PS4_GNM_TOUCH_NO_RADAR_MAP"))`.  Only the exact value `"1"` enables the
  probe; unset, `"0"`, `"true"`, `"01"` etc. keep the safe old PASS path
  (no probe call, no bogus d-pad).  The old W3153 semantics ("default ON;
  only 0 disables") are gone.  `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1` in
  `Documents/PS4Recomp/diag.env` still captures the initial scene-MAP PASS
  sample to `tap_<epoch_ms>.png`; with the probe off the log shows
  `probe=0 probeBest=-1`.  To test the corrected probe set both
  `PS4_GNM_TOUCH_NO_RADAR_MAP=1` and `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1`.
- **Separate probe detector, normal map path untouched**: `ogmd_touch_target_tap()`
  and `map_tap()` are byte-for-byte the W3153/W3108 logic.  The probe uses
  its own marks only after the ordinary tap returned PASS, scene==MAP and
  the opt-in switch is 1:
  - white: `r>80 && r<253 && b>=r-22 && b<=r+34 && |g-r|<18` (blue lower
    bound relaxed from `r-12` to `r-22`; r ceiling/neutral condition kept),
    so the measured pink-tinted white cursor marks (53778 five cursor ROIs:
    0 -> 21/27/29/21/17 pixels; 52972 diamond 4 -> 29; 54262 diamond 0 -> 25);
  - ally: W3108 cyan gate unchanged (with the ally-card enhancement only
    when a genuine ally card is found);
  - enemy: only bright saturated red brackets `r>180 && g<95 && b<100 &&
    r-g>100` (measured (235,69,66)); salmon ground (207,125,98)/(210,133,105)
    is not marked.  Real 54262 has 177 such pixels, 102 in the red bracket
    box; raw old-gate enemy pixels were 19,764 / 20,469 / 15,815 on the three
    frames;
  - candidate centre is `middle/W` (the W3153 scan's `center_y`), restricted
    to `center_y >= 56`: the top HUD legend false candidates sit at y 19..25
    and are excluded (a synthetic pink cursor at (134,24) yields best=0);
  - confidence margin: the best candidate must beat every candidate at a
    different site (`|dx|>6 || |dy|>6`) by at least 5 score points; otherwise
    PASS.  The candidate at the same cursor yields radius/tilt variants within
    +/-2 px that are one site.  Measured on the three real frames: 53778
    best 28 vs second 12 (margin 16); 54262 best 21 vs second 16
    (margin 5, at the threshold); 52972 start best 14 vs second 8
    (margin 6);
  - genuine card evidence for the probe: `card_rail` rows 122 AND 181 plus
    a dark panel in x38..136,y114..189 (`max(R,G,B)<96` on >= 1/3 of the
    7524 pixels; measured 52972 ally card 0.670, 54262 enemy card 0.837,
    53778 phantom red-ground 0.080).  Only genuine cards clear marks in the
    box and return BLOCK for taps inside it.  53778 `enemy_card` is now false
    and taps in the old box move normally; 54262/52972 cards still block;
  - own-unit start cursor: only when no normal candidate reaches 16, the
    best candidate is an ally 3-corner shape scoring 12..15, is the unique
    best site with margin >= 5, and has a compact bright warm-white diamond
    14..28 px directly above it (`probe_diamond_above`: 16..64 warm-white
    pixels, bbox <= 12x11, centroid x within 4 px; 52972 diamond x209..215,
    y117..122, 26 px, centroid offset ~21.6 px).  52972 then accepts
    `(212,141) r14` (score 14, second 8, margin 6) as the start cursor:
    tapping the real enemy/log point tile (278,101) gives MOVE dx=0,dy=-4
    (goal (276,102), on the real green enemy at (276,98)); tiles (294,105)
    and (241,121)/(239,125) give dx=1,dy=-4 and dx=0,dy=-2.  Without the
    diamond, or with a diamond not above the base, the probe stays PASS.
- **API and diagnostics**: new
  `ogmd_touch_target_map_probe_ex(t,x,y,expand)` returns
  `OgmdMapProbeResult { action, best, second, center_x, center_y, radius,
  color, accepted, start_cursor, ally_card, enemy_card }`.  The old
  `ogmd_touch_target_map_probe(..., &probe_best)` wrapper remains for
  compatibility and reports `.best` (which is 12..15 for an accepted start
  cursor).  The overlay initial and recheck lines keep
  `probe= probeBest= radarCounts=` and add
  `probeSecond= probeMargin= probeStart= probeCard= allyCard= enemyCard=
  probeCand=(x,y,r)`.  `probe=1` now means the probe accepted; `probeBest=-1`
  means it was not attempted (switch off).  On a refused probe `probeBest` /
  `probeSecond` / `probeCand` carry the rejected winner for diagnosis while
  the target restores the plain PASS state.  `probeMargin = best - second`.
- **Real-frame replay (new code, scene-MAP tap already PASS)**:

  | frame / tap tile | probe action | best, second, margin | center/radius | start | cards ally/enemy |
  |---|---|---|---|---|---|
  | 52972 (278,101) | MOVE dx=0,dy=-4 | 14, 8, 6 | (212,141) r14 | 1 | 1/0 |
  | 52972 (239,125) | MOVE dx=0,dy=-2 | 14, 8, 6 | (212,141) r14 | 1 | 1/0 |
  | 52972 (100,150) | BLOCK (genuine ally card) | 14, 8, 6 | (212,141) r14 | 1 | 1/0 |
  | 53778 (278,101) | MOVE dx=0,dy=-4 | 28, 12, 16 | (222,136) r15 | 0 | 0/0 |
  | 53778 (241,121) enemy | MOVE dx=0,dy=-1 | 28, 12, 16 | (222,136) r15 | 0 | 0/0 |
  | 53778 (100,150) old phantom card box | MOVE dx=-3,dy=4 (no BLOCK) | 28, 12, 16 | (222,136) r15 | 0 | 0/0 |
  | 54262 (239,125) red bracket | CONFIRM | 21, 16, 5 | (239,125) r16 | 0 | 0/1 |
  | 54262 (241,121) | CONFIRM | 21, 16, 5 | (239,125) r16 | 0 | 0/1 |
  | 54262 (278,101) | MOVE dx=0,dy=-3 | 21, 16, 5 | (239,125) r16 | 0 | 0/1 |
  | 54262 (100,150) genuine enemy card | BLOCK | 21, 16, 5 | (239,125) r16 | 0 | 0/1 |

  The normal `map_tap()` on the same frames is unchanged (still best 18/20/19
  at the HUD false candidates); that is why the probe is a separate opt-in
  path.  Old 16 real normal-map tap samples: 96 `tap()` point checks (six
  points x 16 samples) against a HEAD-baseline binary gave 0 differences;
  their `MAP_TAP action/best/center/radius` also matched exactly.
- **Tests**: host C **1253 checks, 0 failures** (W3159 1134 + 119 W3164
  checks).  New sections: `touch-target/no-radar-probe-opt-in`;
  `probe-pink-white-cursor` (measured colour, old-gate rejection,
  confirm/MOVE, normal radar path still BLOCK); `probe-red-brackets-vs-ground`
  (salmon cursor accepted by the untouched normal radar path but ignored by
  the probe; salmon ground alone PASS; red brackets on ground CONFIRM/MOVE);
  `probe-hud-false-candidate-excluded` (pink cursor at (134,24) gives PASS
  best=0; with a play-field cursor it does not disturb the winner);
  `probe-confidence-margin` (two cursors -> PASS with best==second, target
  fields cleared); `probe-real-cards-vs-phantom` (salmon box no card/no
  BLOCK; dark maroon enemy card + dark navy ally card still BLOCK);
  `probe-own-unit-start` (3 blue base blobs + compact diamond -> MOVE
  dx=0,dy=-4 to (278,101), CONFIRM on the base centre; base only, diamond
  only, and mislocated diamond all stay PASS).  Existing W3153 synthetic
  probe cases were kept, except the old solid-red "enemy_card" fixture now
  uses a genuine dark maroon card panel (the solid red background no longer
  creates a probe card).
- **Build**: regenerated `_i2_touch_gen` from this commit's tree and compiled
  with real iPhoneOS 27.1 SDK + clang 23.1.4, `-target arm64-apple-ios27.0
  -c -O2`: `ogmd_touch_target.c` OK 83,832 B; `OGMDTouchOverlayView.m` OK
  266,656 B; **2/2 OK, 0 warnings**.
- **Not verified on device / remaining**:
  - These are offline replays of dump frames captured ~3 s after returning
    to the foreground (the 2026-12-27 11:17 report was build 2026122607 and
    contains no tap-time samples).  The next real build with the opt-in
    switch and capture on must collect tap-instant `tap_*.png` for all three
    states and nearby pulse phases.
  - 54262's margin is exactly 5 (21 vs 16).  Any dimmer red bracket frame
    falls below the margin gate and stays PASS (safe, no false move); if
    that happens on device the margin/threshold needs more real samples.
  - 52972's start rule is joint diamond+ally-base evidence from one real
    frame plus synthetic variants; a brighter/whiter own-unit base (normal
    16+ cursor) would take the ordinary path, a dimmer or occluded diamond
    will conservatively PASS.  Real 2702 samples are needed for wider
    confidence.
  - Normal `map_tap()` (radar=1) still has its old color gates; the probe
    changes do not apply there by design.  Only the probe's card test fixes
    the phantom red-ground card; normal-map card semantics are unchanged.
  - The probe remains opt-in (default OFF) pending those real tap samples
    and the main Bot's decision on enabling it by default.

W3169 (2026-12-27; r010 real tap samples: normal-map radar false cursor, near
one-tile attack taps; probe default ON again):

- **r010 evidence**: `_user-report-20261227-1430\PS4Recomp` (zip 4,043,490 B,
  sha256 `3D1FBDAF…AA10`, build r010/2100000010, all three diag.env lines
  enabled) has 16 click-instant 384×216 `tap_*.png` samples and a 2,082,851 B
  runtime log.  Every sample was replayed with the same content-only sampler
  harness; the log fields and the PNG-derived replay agreed on all 16.
  - **Normal-map false radar candidates (radar=1)** from the log:
    line 3381 tap (165,171) `MOVE dx=-1 dy=10 best=24 cand=(332,79,14)` with a
    true cursor later at (150,156) best 28; line 3701 tap (165,136)
    `best=21 cand=(334,62,13)` vs true (121,138) best 28; line 6111 tap
    (124,112) `best=21 cand=(335,62,13)`; line 8295 tap (162,148)
    `best=25 cand=(328,73,13)`; line 12207 tap (156,153)
    `MOVE dx=-1 dy=9 best=25 cand=(317,72,12)` with rechecks stuck at
    `reached=0` while the true cursor sat at (137,148) best 28.  All five
    false candidates are just below the radar ring (ring footprint seen at
    x309..353,y16..59); the old exclusion `x>=300 && y<68` used the bottom
    arrow row and missed them (their candidate centres are y 62..79).
  - **Near one-tile attack taps**: 16 samples capture 5/16 accepted before the
    fixes (centres (225,115,11), (241,106,16), (243,127,15), (206,107,14) and
    one white/ally (225,115,11) again).  The rejected frames are genuine
    cursors whose runner-up was a weak white friendly-unit artefact at 13..15
    points: e.g. red `(206,108) r13` best 17 / second 13 / margin 4, red
    `(205,106) r14` best 14..15 / second 13, red `(242,127) r15` best
    14..15 / second 14.  Log rechecks failed on the same weak margin:
    `probe=0 pBest=16..17 second=13..15 margin=1..4`, candidate (242,127)
    within 1.0–2.2 px of the computed goal (243,125)/(242,126); another
    failed recheck had (155,114) 2.2 px from goal (157,115) at pBest 14.
    Wrong candidates were 21–26 px away (e.g. (236,114) vs goal (222,98),
    (233,115) vs goal (208,108)).
- **Normal `map_tap()` radar-shadow guard** (fixes normal-map false radar
  cursor without touching probe): `ogmd_touch_target_radar_shadow(x, center_y,
  r)` rejects a candidate when its true top-arrow anchor
  `(x, center_y - jround(r*.55f))` lies in the radar footprint x[302..362],
  y[8..72] (W3171 corrected W3169's accidental double offset `2*k`; the
  same single-k anchor is used by the white top-arrow scan in `map_tap`).
  All five r010 false (centre,radius) pairs return true (top anchors
  65/66/71/55/55); real
  candidates (282,125,15), (280,125,15), (287,119,16), (310,95,19),
  (300,80,19), (192,108,21) and all 16 old normal samples return false.  The
  old `x>=300 && y<68` check is kept.  Integration host test: a radar-zone
  white rhombus at (332,79) and a real white rhombus at (150,156) produce the
  same shape; the normal path now picks the real cursor (150,156) rather
  than the radar-zone one, and a real cursor at (310,95) below the radar is
  still accepted.
- **Probe acceptance (r010 false-negative fix, no HUD/ground regression)**:
  - Margin is checked only against a runner-up that itself reaches the normal
    16-point bar: `second < 16 || best - second >= 5`.  A weak 13..15 point
    white artefact no longer vetoes a real 16..17 point cursor.
  - Bright-red enemy brackets (color 3) have a 14-point floor
    (`best >= 14` and the same runner-up rule).  A non-red cursor still needs
    16.  Pure helper `ogmd_touch_target_probe_accept_score(color, best,
    second)` pins the rule (r010 red 17/13 and 14/13 accept; white 15/13
    rejects; 17/17 and 3/20/16 reject; W3162 54262 21/16 accepts).
  - On the 16 real r010 samples: **5/16 accepted before → 16/16 accepted**;
    replayed centres match the visible cursors: (225,115,11) ×2,
    (241,106,16), (242,127,15) red, (243,127,15) red, (206,108,13) red ×8,
    (205,106,14) red ×2, (206,107,14) red; accepted scores 14..24.
  - Log counterfactual across 56 probe-attempted initial taps: margin rule
    adds 12 accepts (all burst-target frames), red 14-floor covers 5 dim
    frames (3 in the PNG set, 2 log-only), so at most 33/56 accepted; the
    later 23 non-target/high-margin false frames (best>=16, second>=16,
    margin 0..3, e.g. 22/19, 25/24, 24/23) remain rejected.
- **Confirm-recheck near-goal rule**: `ogmd_touch_target_map_probe_recheck()`
  is a new entry used only by the overlay `confirm-recheck` branch.  If the
  normal gate refuses, it accepts the best candidate inside the remembered
  goal box (`|dx|<=8`, `|dy|<=5` — the same tolerance as
  `ogmd_touch_target_reached_cell`'s shortcut) when its score is >= 13.
  Result fields `goal_match` and `goal_best` report it; the target centre /
  radius are set to that candidate so the existing `reached` check confirms.
  The normal initial-tap probe never uses the goal box.  In the r010 log, of
  23 `probe=0` rechecks, 10 newly accepted by the margin rule all had
  candidates within 1.0–4.0 px of the goal; 7 of 9 red 14–15 rows were
  within 1.0–3.6 px while two wrong candidates at 21.3 px stay non-reached;
  the goal box also covers a correct 14-point candidate at 2.2 px.  Host
  test `probe-recheck-goal`: a 13-point 3-corner shape at (212,144) is PASS
  through the initial probe and through recheck when the goal is far
  (100,100), but accepted (`goal_match=1`) and `reached_cell=1` when the goal
  is (212,144); (220,148) inside the box accepts, (221,144) dx=9 rejects.
- **Default switch changed to ON again**: `ogmd_touch_target_no_radar_probe_enabled`
  now returns false only for exact `"0"`; `"1"`, unset, `""` and other values
  enable the probe.  Overlay reads the same helper and the W3164 default-OFF
  stop is removed.  `PS4_GNM_TOUCH_NO_RADAR_MAP=0` in diag.env remains the
  exact A/B off switch; `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1` unchanged.
  Diagnostics keep `probe= probeBest= probeSecond= probeMargin= probeStart=`
  and add `probeGoal=<0|1> probeGoalBest=<score>` on initial and recheck
  lines; `probe=1` means accepted (normal, start or goal match).
- **Tests**: host C **1307 checks, 0 failures** (W3164 1253 + 54 W3169).
  New/updated sections: `no-radar-probe-default-on` (default ON, only "0"
  off), `probe-accept-score-rules` (14-point red floor, weak runner-up,
  >=16 runner-up margin, W3162 54262 21/16), `radar-shadow-rule` (five exact
  r010 false centres + real examples + decoy-vs-real integration),
  `probe-recheck-goal` (weak 13-point candidate initial PASS, far-goal
  recheck PASS, near-goal recheck accepts/goal_match/reached, box boundary).
  Existing W3102/W3108/W3153/W3164 tests and the old-16-sample regression
  remain: **16 samples × 6 tap points = 96 checks, 0 differences** against
  the HEAD-baseline normal `tap()` (`run_replay.ps1`); W3162 three attack
  frames still give 52972 start `(212,141,14)` best14, 53778 `(222,136,15)`
  best28 / second12, 54262 `(239,125,16)` best21 / second16.
- **Build**: real iPhoneOS 27.1 SDK / clang 23.1.4, `-target
  arm64-apple-ios27.0 -c -O2`: `ogmd_touch_target.c.o` OK **84,760 B**
  (sha256 `B54B4A285DD81569A7B5589E0B444ADAAEB8A0AA6A6BE2089EC7D3F6FB7A6621`),
  `OGMDTouchOverlayView.m.o` OK **266,808 B** (sha256
  `8F91AE105C79365E388C3CA4F26E027467571CF8B218B50C1E2E13017F8FE74D`);
  2/2 OK, 0 warnings.
- **Not verified on device / residual risk**: no r011 device run yet; the
  normal-map radar false frames have no PNG (only log coords/rechecks), so
  the shadow guard is proven by coordinate tests + synthetic shape fixture,
  not a pixel-exact r010 normal frame.  The shadow guard deliberately ignores
  a real cursor whose top-arrow anchor is inside the radar footprint x302..362
  y8..72 (the old code already tried to ignore that area); a real cursor
  below it (310,95) or to its left/below (282,125 etc.) remains accepted.
  Red 14-floor and goal-match are conservative for observed r010 samples but
  could miss an unseen wrong red-14 shape or near-goal terrain candidate; the
  exact `=0` switch remains for A/B and rollback.  Dump/PNG evidence is from
  r010; a fresh r011 sample set after this commit is still needed for final
  device confirmation.

W3171 (2026-12-27; fix the radar-shadow top-arrow anchor from the W3170
independent review):

- **Defect**: W3169 wrote `top = center_y - 2 * jround(r*.55f)` in
  `ogmd_touch_target_radar_shadow()`.  `map_tap()`'s white four-arrow extra
  uses `k = jround(r*.55f)` with the anchor `center_y - k` (its `top =
  middle - (bottom - middle)` is in bottom-row coordinates, i.e. `center_y -
  k` in centre coordinates).  The doubled offset rejected real cursors whose
  true anchor was `center_y - k` inside the radar footprint, e.g. at
  (310,92) r19/20 and (310,89) r20; in the W3170 fixture the old code picked
  fragments at (309,93) r18 and (301,88) r11 instead.
- **Fix**: one line in `ogmd_touch_target_radar_shadow()`:
  `const int top = center_y - jround(r * .55f);`.  Footprint x[302..362],
  y[8..72] unchanged.  Header comment and this README V3169 note updated.
- **Still filters the five r010 false candidates**: their true anchors are
  65 (317,72,12), 66 (328,73,13), 71 (332,79,14), 55 (334,62,13), 55
  (335,62,13) — all in [8,72], so all return true.
- **Fixed false positives in the helper**: `(310,95,19)`, `(310,95,21)`,
  `(310,92,19)`, `(310,92,20)`, `(310,89,20)` now return false.  Same
  r21/d12 rhombus fixture + radar corners through normal `tap` at its own
  centre: `(310,95)` best 28 cand (310,95,19), `(310,92)` best 28 cand
  (310,92,19), `(310,89)` best 28 cand (310,89,19), each CONFIRM at the
  correct centre (W3170 baseline for 92/89 was (309,93,18)/(301,88,11)).
  `(310,80)` stays in the guard's shadow and still differs; outside the
  task's 95/92/89 cases.
- **Regression**: host C **PASS 1319 checks, 0 failures** (W3169 1307 + 12
  new helper/fixture assertions); old 16 normal samples `96 checks / 0
  diffs`; r010 16 tap PNGs still **16/16 accepted**; W3162 three attack
  frames unchanged (52972 start best 14 / center (212,141,14); 53778 best
  28 / (222,136,15); 54262 best 21 / second 16 / margin 5 / (239,125,16)).
  Real iPhoneOS 27.1 SDK / clang 23.1.4 `-c -O2`: `ogmd_touch_target.c.o`
  OK **84,760 B** sha256 `FDAC802E0E28D772F518A67FEC65A8F6D8A67C59EFBD46305A63C5D17A4551E0`;
  `OGMDTouchOverlayView.m.o` OK **266,808 B** sha256
  `8F91AE105C79365E388C3CA4F26E027467571CF8B218B50C1E2E13017F8FE74D`;
  2/2 OK, 0 warnings.  `git diff --check` clean.

W3189 (2026-12-27; R3 follow-up: opt-in, strictly read-only state-diff
diagnostic; default OFF):

- **Purpose**: the W3182 static trace reached the generic input manager
  (`_fn_0x1ea960`, object `*(0x10c3608)`, per-player state at
  `+0x108+player*0xbc`, held/pressed/released/repeat at
  `+0x108/+0x10c/+0x110/+0x114`) and proved the direction getter callers are
  menus/lists, but could not locate the PS4 map tile cursor/target state.
  This diagnostic lets a real device find it by comparing CPU-RW anon/heap
  and initial-image memory across a single D-pad step.  It is **not** the
  map-click replacement and does not change any click/probe behaviour.
- **Switch**: `PS4_GNM_TOUCH_STATE_DIFF=1` in `Documents/PS4Recomp/diag.env`,
  exact `"1"` only.  Unset, `0`, `true`, `01`, empty and all other values are
  off.  When off, `ogmd_touch_state_diff_on_pad_read()` returns before any
  read, allocation, file or log.
- **Hook and zero-write guarantee** (updated by W3201/W3209/W3211): `shim_scePadReadState`
  and `shim_scePadRead` (`Core/ogmd_ios_input.c`) first call the real
  `scePadReadState`/`scePadRead`, then pass the exact `OrbisPadData.buttons`
  just returned to `ogmd_touch_state_diff_on_pad_read(ctx, buttons, valid)`,
  still before `SHIM_RETURN` to the guest.  W3209 removes every guest
  input-manager read (pointer, `+0xf0` disabled, `+0xf4` slot, `+0x108` held):
  a valid raw `buttons` value and the module's own previous-buttons shadow are
  the only trigger inputs, and the event-header `player` field is always 0.
  W3211 makes the state machine root-only again
  (`ctx->process_ctx == ctx`): worker contexts touch no state, file or
  `vm_mutex`, and emit at most one atomic-guarded ignore line.  Snapshot
  regions are still limited to the filtered anon/heap extents and initial
  image and checked with mincore.  It never writes guest memory, pad data,
  never calls
  CAS/`guest_commit_cursor`, never pulses buttons, never touches
  `ogmd_direct_touch`'s queue or the normal touch state machine and never
  changes W3171's switches (only the opt-in env above).  (The only non-const
  operation is locking/unlocking the host `ctx->vm_mutex` while enumerating
  extents / copying / diffing, as existing pad hooks already do.)
- **Edge and after-window trigger** (W3201): direction bits are
  `buttons & 0xf0` (`0x10/0x20/0x40/0x80`) of the raw returned mask; a
  module-owned `g_prev_buttons` shadow detects 0 -> nonzero presses and
  nonzero -> 0 release.  The press-edge baseline is taken after the real read
  but before the guest sees the new press in that frame.  After release, eight
  further pad reads are observed and ONE final snapshot/diff at the eighth
  read is written (not a union of intermediate animation frames).  A new
  direction press before those eight reads closes the old event at its last
  zero-direction observation and opens the next event from the same read.
  `after_reads` is stored per event (0..8).  A hold longer than 600 pad reads
  aborts that event (`STATE_DIFF abort reason=held_timeout`).  At most 8
  events per run; up to 4096 records per event.  An invalid real read
  (`valid=false`, e.g. NULL data/error) is a no-op and advances neither the
  shadow nor the frame counter.
- **Scan set (bounded)**: initial image `[0x100000, min(heap_ptr, 32 MiB))`
  plus tracked extents with `!is_free && !is_reserved && (prot & 3)==3` and
  name empty / `anon` / `heap` only.  `direct_mem`, `sync_objects`, every
  named GPU/audio/font/video pool, read-only extents, free/reserved extents
  and the main stack are excluded.  No scan of the 7 GiB arena, no read of
  write-only direct memory (`prot=0x2`), no scan of `0x1037b320`.
  Regions are sorted by guest address and the first 64 MiB are scanned
  (regions beyond the budget are dropped and `TRUNCATED_SCAN` is reported;
  nonresident pages are skipped via mincore and counted).
- **Diff**: 256-byte block CRC32 (IEEE, 0xEDB88320).  For every block whose
  CRC changed, each 4-byte word is compared with the baseline; changed
  words emit a reversible record `(guest_addr, before, after)` in ascending
  region/block/word order.  Nonresident pages are never dereferenced.
- **Output**: `Documents/PS4Recomp/diag/touch_state_diff.bin` (default
  `$HOME/Documents/...`, directories created recursively; path logged).
  Little-endian binary format:
  - 32-byte file header: `"OGMDSD01"` (8), version=2, header_size=32,
    block_size=256, max_events=8, max_records=4096, record_size=16 (all u32).
  - Per event: 64-byte event header (magic `0x31545645` = `"EVT1"`, u16
    dir_bits, u16 flags, u32 seq, u32 player (always 0), u32 buttons_before, u32
    buttons_after, u32 n_records, u32 n_changed, u32 n_blocks, u32
    skipped_blocks, u64 scanned_bytes, u64 eligible_bytes, u32
    frames_press_to_after, u32 after_reads) followed by `n_records` × 16 bytes:
    u64 guest_addr, u32 before, u32 after.  `buttons_before`/`buttons_after`
    are full raw delivered masks; `after_reads` is 0..8 and
    `frames_press_to_after` counts pad reads from the press baseline to the
    final diff.
  - Flag bits: 0x1 records truncated, 0x2 scan budget truncated, 0x4 file cap
    truncated, 0x8 nonresident blocks skipped, 0x10 unaligned tails skipped.
    Largest possible file is `32 + 8*(64 + 4096*16) = 524,832` bytes; a hard
    1 MiB file cap is also enforced and logged if ever reached.
  - Peak heap allocation: 64 MiB baseline + 1 MiB CRC array + 32 KiB valid
    bitset = **68,190,208 B (65.03 MiB)**; the static record buffer is 64 KiB,
    so the footprint stays below 80 MiB.  Buffers are allocated once on the
    first event and freed by the test reset helper (or process exit).
- **Logs** (stderr -> `runtime.log`, prefix `[ios-touch-diag]`):
  `STATE_DIFF armed ctx=... process_ctx=... mem=... usable=...
  buttons=0x... valid=1 reason=...` once on the root's first valid read
  under env `1` (no direction press needed); nonroot calls emit at most one
  `STATE_DIFF ignore nonroot ctx=... process_ctx=... buttons=... valid=...`
  and never set armed.  Then `STATE_DIFF ready path=... scanCap=67108864 maxEvents=8
  maxRecords=4096 block=256` when the first event starts; per event
  `STATE_DIFF event seq=... dir=... player=...`
  buttonsBefore=... buttonsAfter=... frames=... afterReads=... records=...
  changed=... blocks=... skipped=... scanned=... eligible=... flags=...
  fileBytes=... path=...`
  plus explicit `TRUNCATED_RECORDS` / `TRUNCATED_SCAN` / `TRUNCATED_FILE`
  tokens, `STATE_DIFF truncated=scan eligible=... scanned=...`, at most four
  `STATE_DIFF record seq=... addr=0x... before=0x... after=0x...` lines per
  event, `STATE_DIFF abort reason=...`, and `STATE_DIFF done events=8`.
  Log volume is bounded (<~50 lines per run).
- **Minimal device use (for the next diagnostic build)**: add
  `PS4_GNM_TOUCH_STATE_DIFF=1` next to the existing diag vars, relaunch, go
  to a normal map (not a menu/dialogue; hardware pad or the current working
  touch-drag also generates direction bits), nudge one cell per short press
  with >=0.5 s pause: e.g. Right, Right, Left, Down, Up (5-10 presses), then
  export `Documents/PS4Recomp/diag/touch_state_diff.bin` and
  `logs/runtime.log`.  A second run in attack-target mode does the same for
  target state.  Do not hand-calculate addresses.
- **Host tests**: `run_host_tests.ps1` now links
  `ogmd_touch_state_diff.c`; W3189 adds 154 checks (default-off/env
  parsing; exact binary header/event/record format; player stride; block
  boundaries; nonresident skip; 4096-record truncation; 64 MiB scan-budget
  truncation with excluded tail; anon/heap/initial-only filter proving
  direct_mem/sync_objects/named/read-only/free/reserved are not scanned;
  8-event cap; both `shim_scePadReadState` and `shim_scePadRead` hook sites;
  and byte-for-byte guest/extent zero-write proof covering the data extent,
  initial image, input object and pointer variable).  W3191 adds 12
  lock-domain checks and W3201 adds press-frame timing, consecutive/raw-mask,
  no-change, invalid-read, and both-shim same-frame regression checks (see
  W3209/W3211 below); current `tests_result.txt`:
  **PASS 1677 checks, 0 failures**.
- **Not yet validated on device**: this commit only adds the diagnostic.
  No game start, no window, no push; the map-cursor write prototype and the
  final direct-click switch remain future work, gated on a real log showing
  reversible per-direction state words.  The W3171 pixel path/default probe
  is untouched.

W3191 (2026-12-27; W3190 independent-review lock fix; on top of `664903c`):

- **Defect**: the per-pad-read input lookup in
  `ogmd_touch_state_diff_on_pad_read()` read `*(0x10c3608)` and the input
  fields through `diag_read_u64/u32` -> `diag_range_readable()`, which walked
  `ctx->vm_extents` without `ctx->vm_mutex`.  `recomp_runtime.c` splits /
  coalesces / frees extent nodes while holding that mutex (and the renderer
  may take it too), so a real-device race could have caused a use-after-free.
- **Fix**: the complete input read block at that commit (`input`, `+0xf0`,
  `+0xf4`, `+0x108+player*0xbc`; W3201 later removed the held-word read, and
  W3209 removed the pointer/disabled/player metadata and this lock block
  entirely) ran inside one
  `pthread_mutex_lock(&ctx->vm_mutex)` ... `pthread_mutex_unlock(...)`
  leaf section; the mutex is released before the state machine calls
  `diag_begin_event()` / `diag_finish_event()` (both of which take the mutex
  themselves for their own extent/memory scan).  All early-return error paths
  unlock before calling `diag_abort_event()` or returning.  `diag_read_*` /
  `diag_range_readable` were documented as `LOCKED` helpers whose only
  call site was that critical section (all removed in W3209);
  `diag_collect_regions`,
  `diag_snapshot_baseline` and `diag_diff` remain under their callers'
  mutex (`diag_begin_event` / `diag_finish_event`).  No scan range, budget,
  format, output path or log field changed.
- **Host proof**: the test pthread shim now counts `lock_calls`,
  `unlock_calls`, `recursive_locks`, `unlock_errors`, `locked` and `max_depth`.
  `state-diff/lock-domain-vm-mutex` asserts exact balanced lock counts after
  every pad read (neutral=1; press=+2 sequential; release=+1; wait1=+1;
  wait2=+2 sequential; W3201 now waits eight after reads), `max_depth==1`,
  `recursive_locks==0`,
  `unlock_errors==0`, `locked==0`, including the null-pointer and
  disabled-manager early-return paths; the shim-hook section also asserts
  `locked==0`, `recursive_locks==0`, `max_depth==1`.  Current host result:
  **PASS 1485 checks, 0 failures** (W3189 1473 + 12 W3191 checks).
- **SDK**: real iPhoneOS 27.1 SDK / arm64 / `-O2` compile: 2/2 OK, 0 warnings;
  new `ogmd_touch_state_diff.c.o` **22,576 B**;
  `ogmd_ios_input.c.o` unchanged (24,296 B).  No push/dispatch/device run.

W3194 (2026-12-27; r011 real-device normal-map false cursors; on top of `eb4ac84`):

- **Defect**: the r011 diagnostic run (build 2100000011, three launches)
  logged 114 taps, 25 of them normal-map `MOVE`/`CONFIRM` (15 radar=1,
  10 radar=0).  Four radar=1 initial taps selected non-cursor shapes:
  S1 L1261 and S3 L3717 both picked `(336,81,13)` (best 22, `dx/dy`
  `-1/+10` and `-2/+10`); their confirm-rechecks L1283-1285 and
  L3724/3738/3741 actually saw `(137,148,16)` and `(120,137,16)`.
  S3 L3779 picked `(279,54,14)` (best 26, `dx/dy` 0/+10); its rechecks
  L3784-3786 actually saw `(186,174,17)` then `(185,174,17)` twice.
  S3 L2640 picked `(68,21,16)` at `scene=0` (best 23, `dx=13`), a
  non-gameplay frame misread as `menu=MAP` (no recheck followed).  The other
  11 radar=1 initial taps either returned `CONFIRM` or reached their goal on
  the next recheck.  The 10 radar=0 probe taps are the separate attack/probe
  path and are not changed here.  Across all 15 exported logs, 96 normal-map
  `MOVE`/`CONFIRM` taps were logged (70 radar=1, 26 radar=0); the new guard
  rejects exactly 9 radar=1 candidates: the five earlier r010 radar false
  candidates plus these four r011 candidates, and no other radar=1 tap.
- **Fix**: `ogmd_touch_target_map_candidate_plausible()` is applied inside
  the normal radar-visible `map_tap()` candidate loop, after the existing
  W3171 `radar_shadow()` top-anchor check.  It rejects candidate CENTRES in
  the top HUD band (`center_y < 56`, the same floor the W3164/W3169 probe
  uses) or inside a radar HUD halo: a circle centred at `(332,40)`, radius
  44, the minimal circle enclosing the old radar-shadow rectangle
  `x[302..362], y[8..72]`.  This is a HUD-derived plausible-centre gate, not
  an open-ended enlargement of the radar rectangle.  It rejects
  `(336,81)` (distance 41.2), `(279,54)` and `(68,21)` (top band), keeps the
  W3170/W3174 approved right-top real cursors `(310,89/92/95)` (distances
  53.7/56.4/59.1), and the W3162 attack-frame probe plus its `map_tap`
  replay with `radar_visible=false` are byte-identical.  Defensive scene
  gates in `OGMDTouchOverlayView.m` drop a map-shaped immediate result when
  `_sceneState != OGMD_SCENE_MAP`, drop a deferred map action if the scene
  left the map before it fires, and require the map scene to count a
  confirm-recheck as `reached`.  Title/menu and 3D-battle row handling are
  unchanged.
- **Opt-in capture**: `PS4_GNM_TOUCH_MAP_CAPTURE_MOVES=1` (exact `"1"`,
  default off) saves the 384x216 content sample for the initial raw
  `MOVE`/`CONFIRM` of a normal-map tap to the existing
  `Documents/PS4Recomp/captures/tap_<epoch_ms>.png`; it shares the 16-per-run
  cap with `PS4_GNM_TOUCH_SAMPLE_CAPTURE=1` (raw PASS capture).  Set both to
  cover every initial normal-map outcome.  It never changes classification
  or the tap action; with the env unset there is no capture/logging change.
- **Tests**: `touch-target/w3194-map-candidate-plausibility` adds 36 checks:
  the four r011 false centres, the five earlier r010 false centres, three
  approved `(310,89/92/95)` real cursors, twelve observed real candidates,
  the `radar_visible=false` bypass, three synthetic decoy-rhombus frames
  (with radar corners drawn) rejected by `ogmd_touch_target_tap`, and a real
  synthetic `(191,76,14)` top cursor still accepted end-to-end.  Host:
  **PASS 1521 checks, 0 failures** (1485 + 36).  Offline replay on all 16 old
  normal-map captures: 96 tap points, 0 differences; the 310 fixtures still
  accept `(310,95/92/89)` and the `(310,80)` shadow limitation is unchanged.
- **Evidence limits**: r011 exported no `tap_*.png`; its false candidates are
  proven by log/recheck pairs and the scene tag, not direct frame pixels.
  The top-HUD/radar halo and scene rules are conservative bounds checked
  against all exported logs, the old 16 real normal-map captures and
  synthetic decoys.  A real cursor under the top HUD or a transient scene
  misclassification remains unmeasured; the opt-in capture above exists to
  collect those frames in the next device run.  No game start/window/device
  run was performed here.

W3201 (2026-12-27; state-diff trigger timing against the returned pad state):

- **Defect**: W3189's hook ran at the START of each shim and read the guest
  input manager `input+0x108` (the word written by the previous frame).  A
  guest can consume the first new press and move one cell in the same frame;
  the next pad read then captured a baseline that already included that move,
  so a single-cell short press could produce no before/after record.
- **Fix**: `shim_scePadReadState` / `shim_scePadRead` now call the real
  `scePadReadState` / `scePadRead` first, then pass the exact
  `OrbisPadData.buttons` just returned and a validity flag to
  `ogmd_touch_state_diff_on_pad_read(ctx, buttons, valid)`, still before
  `SHIM_RETURN` to the guest.  The baseline is taken after the real read but
  before the guest executes that frame's logic.  Edge detection uses the
  module-owned `g_prev_buttons` shadow (full raw mask; direction bits
  `0xf0`).  W3201 still read `*(0x10c3608)` / `+0xf0` / `+0xf4` as player
  metadata; W3209 removes those reads too, so the player field is always 0
  and no metadata failure can block an event.
  Invalid reads (`valid=false`, NULL data or failed read) advance neither the
  shadow nor the frame counter.  No guest write, pad-data write, pulse,
  queue change or default touch/probe change.
- **After window**: after the direction bits release, the event stays open
  for **8 further valid pad reads** and writes ONE final snapshot/diff at the
  8th read (not the union of intermediate animation frames).  This covers
  cursor updates delayed by several guest frames while keeping transient
  animation words out unless they are still different at the final read.  A
  new direction press before the window ends finalizes the old event at that
  read using the last zero-direction observation (`after_reads` < 8) and opens
  the next event from the same read; rapid consecutive taps are not dropped.
  `after_reads` is stored in each event (0..8).  Holds longer than 600 reads
  still abort (`held_timeout`); all prior limits (64 MiB scan, 8 events,
  4096 records/event, 1 MiB file cap, flag/truncation semantics) are
  unchanged.
- **Binary format v2** (same sizes, little-endian, output path unchanged):
  file header `"OGMDSD01"` version **2**, header_size 32, block_size 256,
  max_events 8, max_records 4096, record_size 16.  Event header remains 64
  bytes: offset 0 magic `0x31545645`, 4 u16 dir_bits, 6 u16 flags, 8 u32 seq,
  12 u32 player, **16 u32 buttons_before** (full raw mask at press edge),
  **20 u32 buttons_after** (full raw mask at the final zero-direction read),
  24 u32 n_records, 28 u32 n_changed, 32 u32 n_blocks, 36 u32 skipped_blocks,
  40 u64 scanned_bytes, 48 u64 eligible_bytes, 56 u32
  frames_press_to_after (read count from press to final diff), **60 u32
  after_reads (0..8)**.  Records stay 16 bytes: u64 guest_addr, u32 before,
  u32 after.  Host log uses `buttonsBefore=... buttonsAfter=...` and adds
  `afterReads=...` on the `STATE_DIFF event` line; all other prefixes/flags
  and the `STATE_DIFF record` format are unchanged.
- **Tests**: W3201 raised the host count to **PASS 1594 checks, 0 failures**
  (1521 + 73); W3209/W3211 update the metadata/lock and root-only cases, and
  the current count is **PASS 1677 checks, 0 failures** (see W3211 below).
  W3201 sections:
  `state-diff/press-frame-timing` models the exact regression: raw press is
  returned while guest `+0x108` is still zero, guest immediately moves one
  32-bit cell word and only then updates `+0x108`, the next pad read is still
  pressed, then release + 8 after reads; the record contains that same-frame
  move with the old baseline.  `state-diff/consecutive-events-and-raw-masks`
  sends Circle+Up, releases the direction while Circle stays held, presses
  Circle+Down before the 8-read window ends, and checks event 0 has
  `buttons_before=0x2010`, `buttons_after=0x2000`, `after_reads=2`, while
  event 1 has `0x2040`/`0x2000` and `after_reads=8`.
  `state-diff/no-change-event` checks a direction press with no memory change
  produces one event with zero records.  `state-diff/lock-domain-vm-mutex`
  now checks eight after reads (neutral=1; press adds read+begin; release=1;
  after 1..7 each=1; after 8 adds read+finish, total 13 balanced leaf locks
  with max_depth 1 / recursive 0), plus invalid-read no-lock/no-op.
  `state-diff/shim-abi-hook-readonly` drives the real
  `shim_scePadReadState` and `shim_scePadRead` with
  `ogmd_ios_input_set_gamepad` raw masks and verifies BOTH shims contain the
  same-frame cell change.  Existing binary-format, block
  boundaries, nonresident skip, 4096-record truncation, 64 MiB scan budget,
  scan filter, 8-event cap and byte-for-byte zero-write checks were updated
  for the 8-read window and v2 fields and all still pass.
  `state-diff/after-window-final-snapshot` writes a delayed persistent cell
  word after after-read 1 and a transient animation word that is restored
  before the final read; the final event contains only the persistent word,
  proving delayed writes are seen and intermediate animation words are not
  unioned.
- **SDK**: real `iPhoneOS27.1.sdk` + clang 23.1.4,
  `-target arm64-apple-ios27.0 -c -O2` (via `sdk_compile_w3189.py` because
  `ogmd_touch_state_diff.c` is not in the generated `build.ninja`):
  `ogmd_touch_state_diff.c.o` **22,792 B** sha256
  `99BC53F8AD710CB73B006122180615D4F6DB38CD547E2F4D1A57089C63AC286E`;
  `ogmd_ios_input.c.o` **24,424 B** sha256
  `5A4C012665183186E07E876D614CB094A15054805A7E08FCB75D63D7F3C035DB`;
  compiled=2 fails=0, 0 warnings.  No push/dispatch/game start/window/device
  run.
- **Remaining risk / next device run**: the 8-read settle window is a
  bounded heuristic (~133 ms at 60 Hz); a cursor animation still changing at
  the 8th read can still contribute records, and an even longer delayed write
  after the final snapshot will be missed (the event records `after_reads=8`
  and `frames_press_to_after` so this is observable).  A new press before the
  window ends intentionally cuts the earlier event short (`after_reads` 0..7).
  Only direction-bit transitions start events; face-button-only changes still
  do not.  A second direction added while one is already held is not a new
  press edge.  No device run has validated the v2 sample yet; the
  `PS4_GNM_TOUCH_STATE_DIFF=1` default-off switch and no-guest-write guarantee
  are unchanged.

W3209 (2026-12-27; remove remaining input-manager dependency from state-diff):

- **W3211 supersedes the nonroot-acceptance and armed-log format portions of
  this section.**  The input-manager independence and `player=0` results
  remain; the state machine is root-only again, worker calls are ignored
  after one atomic-guarded log, and the current host count is 1677.  See the
  W3211 section at the end for the current contract.
- **Defect**: r012/r013 showed `tap action=MOVE` and gamepad use, but sent
  zips contained no `diag/touch_state_diff.bin` and zero `STATE_DIFF` log
  lines despite `diag.env applied=1`.  W3201 had moved edge detection to raw
  returned buttons, but `ogmd_touch_state_diff_on_pad_read()` still read
  `*(0x10c3608)` and `+0xf0` (disabled) / `+0xf4` (slot) BEFORE testing the
  edge.  A null/unreadable pointer or nonzero disabled field returned early
  (and `diag_abort_event` while IDLE logs nothing), so no event, baseline,
  bin or armed marker could ever be produced.
- **Fix — trigger/event path is now independent of guest input-manager
  metadata**: W3201 raw `buttons` (exact `OrbisPadData.buttons` returned by
  the real pad read before the guest consumes it) plus the module-owned
  `g_prev_buttons` shadow are the only edge inputs.  All input-manager
  pointer/status/slot reads and their early returns were deleted; the event
  header's `player` field is **always 0** (not resolved/parsed).  An event can
  no longer be blocked by `*(0x10c3608)==0`, an unreadable pointer/state or
  `+0xf0!=0`.
- **Context handling / vm root**: any valid caller context may deliver the
  raw buttons; non-root/worker calls are NOT ignored.  For snapshots, extents
  and `vm_mutex` the hook uses
  `root = ctx->process_ctx ? ctx->process_ctx : ctx`, requiring only
  `ctx->mem_base` and `root->mem_base`.  All valid reads feed the one global
  previous-buttons shadow, so repeated polls at the same held state cannot
  create duplicate press edges.  (Multiple pollers can advance the after-read
  counter faster; see residual risk.)
- **Mandatory one-time armed log**: on the first VALID pad read with env
  exact `"1"`, before any `g_finished`/context/root early return, the module
  logs once (stderr `[ios-touch-diag]` prefix):
  `STATE_DIFF armed ctx=0x... process_ctx=0x... root=0x... nonroot=... mem=...
  root_mem=... usable=... buttons=0x... valid=1 reason=...`.
  `reason=ok` when snapshots are usable; `null_ctx` / `no_mem_base` /
  `root_no_mem_base` are still logged once with the same fields.  Invalid
  reads (`valid=false`) do not count as the first valid read.  No direction
  event is required, so an armed line proves the shim reached the hook even
  when the bin is never opened.  `STATE_DIFF ready ...` remains the
  first-event line from `diag_begin_event`; `g_ready_logged` is no longer the
  only hook evidence.
- **Unchanged**: exact env `"1"` default-off; both shims still perform the
  real ScePad read before the hook; 8-after final snapshot, rapid new-press
  splitting, 600-read hold abort, 64 MiB scan, 8 events, 4096 records, 1 MiB
  cap, v2 binary layout (only `player` now documented always 0), read-only
  guarantee and no change to default touch/probe.  Neutral pad reads now take
  **zero** `vm_mutex` locks; only baseline (`begin_event`) and final diff
  (`finish_event`) take the lock.
- **Tests**: W3209 reported **PASS 1621 checks, 0 failures** (W3201 1594 +
  27); current is 1677 after W3211's root-only updates.  W3209's
  `state-diff/input-manager-independence-and-armed`:
  - with `*(0x10c3608)=0`, `+0xf0=1`, `+0xf4=3` and no direction, the first
    neutral valid read logs exactly one `STATE_DIFF armed` with
    `buttons=0x00000000 valid=1`, `mem=1 root_mem=1 usable=1`,
    `nonroot=0 reason=ok`; file stays absent, peak alloc 0; a second neutral
    read does not repeat `armed`;
  - four raw-D-pad scenarios each open a v2 event and write the same-frame
    changed word: pointer `0`; pointer `0xDEADBEEFDEADBEEF`; `+0xf0=1` with
    slot 3; and a non-root `worker` context (`process_ctx=&g_ctx`,
    `vm_extents=NULL`, zeroed own mutex) with pointer 0/disabled 1.  All have
    header `player=0`, armed exactly once, and root lock balanced at
    begin+finish=2; the worker case logs `nonroot=1`.
  - `state-diff/player-field-not-parsed` replaces the old slot-1 stride
    assertion: slot 3 with `+0xf0=1` and a raw down press still yields
    `player=0`.  `state-diff/lock-domain-vm-mutex` now expects neutral=0
    locks, press adds only begin=1, release/after 1..7=0, after 8 adds
    finish=1 (total 2 balanced, max_depth 1, recursive 0); invalid read and
    valid NULL-context read take zero locks (the latter still logs armed with
    `reason=null_ctx`).  All earlier 1594 checks (format, before/after window,
    consecutive events, zero-write, scan budget, truncation, shims) remain and
    pass.
- **SDK**: real iPhoneOS 27.1 SDK / clang 23.1.4 `-c -O2` (same helper):
  `ogmd_touch_state_diff.c.o` **21,424 B** sha256
  `75B5869ED82F1E8314921D2E0C0B8A3BAFEB1F1258D897B4A7681FAD271E140E`;
  `ogmd_ios_input.c.o` **24,424 B** unchanged sha256
  `5A4C012665183186E07E876D614CB094A15054805A7E08FCB75D63D7F3C035DB`;
  compiled=2 fails=0, 0 warnings.  No push/dispatch/game start/window/device
  run.
- **Residual risk**: no device run yet, so the armed log and event under the
  real r014 build still need confirmation.  If the shims are never called,
  env is not loaded, or the very first read is invalid, no armed line is
  expected (valid reads only).  A non-root caller is accepted and resolved to
  its `process_ctx`, but a malformed `process_ctx` pointer itself is not
  validated.  If multiple threads poll the pad concurrently, their valid
  reads all advance `g_frame` / the 8-after count (the shared shadow prevents
  duplicate press edges but the window can complete sooner than 8 video
  frames).  Direct/analog-stick-only input still does not open an event;
  only direction bits `0xf0` do.  The v2 `player` field is now always 0;
  consumers must not interpret it as a real controller slot.

W3211 (2026-12-27; W3210 review fix: restore root-only state machine):

- **Defect fixed**: W3209 accepted any root/worker context to unblock the
  metadata failure, but the mutable state (`g_state`, `g_prev_buttons`,
  `g_frame`, `g_file`, `g_armed_logged`, ...) is non-atomic module state.
  Concurrent worker/root calls could race, open begin twice, or lose edges.
- **Root-only state machine**: at the top of
  `ogmd_touch_state_diff_on_pad_read()`, after the env check, any
  `ctx == NULL || ctx->process_ctx != ctx` call returns immediately.  It does
  not read/write any state, armed flag, shadow, after-count, file or vm_mutex;
  the only mutation is one `_Atomic bool` guard for its bounded log.  Only the
  root context (`ctx->process_ctx == ctx`) drives armed, edges, events and
  output; no `root = process_ctx ? ... : ctx` normalization is used anymore.
  This restores the single-threaded root state-machine domain, so no new lock
  is added; the root still takes `vm_mutex` only in `begin_event` /
  `finish_event` (neutral reads stay lock-free), and only root output/log
  writes occur.
- **W3209 results retained**: no `*(0x10c3608)` / `+0xf0` / `+0xf4` /
  `+0x108` / player-slot read exists; real returned raw `buttons` plus the
  module's `g_prev_buttons` shadow and 8-after v2 logic are unchanged; event
  `player` is always 0.  Bad pointer, disabled flag, bad slot or metadata
  reads cannot block a root event.
- **Logs**:
  - root's first valid read under env exact `"1"` logs once, before
    `g_finished`/`mem_base` checks:
    `STATE_DIFF armed ctx=0x... process_ctx=0x... mem=... usable=...
    buttons=0x... valid=1 reason=...` (`reason=ok` or `no_mem_base`).  It does
    not open a file; no direction is needed.
  - the first nonroot/null-context call under env `"1"` (valid or invalid)
    logs once through the atomic guard:
    `STATE_DIFF ignore nonroot ctx=0x... process_ctx=0x... buttons=0x...
    valid=...`.  It never sets `armed`, never opens a file, never advances
    after-reads and takes no vm_mutex.  No root call is required for this line,
    so a worker-only device log explains why no event was produced.
  - later nonroot calls are silent.  `STATE_DIFF ready ...` is still the
    first-event line; `armed` proves the root hook was reached.
- **Tests**: host now reports **PASS 1677 checks, 0 failures** (W3209 1621 +
  56; 0 warnings), stable across four total runs.  New/changed checks:
  - `state-diff/input-manager-independence-and-armed`: root neutral with
    pointer 0 / disabled / slot 3 still gives exactly one armed with
    `buttons=0`, `mem=1 usable=1 reason=ok`, no file/allocation; three root
    raw-press scenarios (pointer 0, pointer `0xDEADBEEFDEADBEEF`, disabled=1
    slot=3) each write the same-frame v2 record with `player=0` and no
    `ignore nonroot` line; root lock balanced at begin+finish=2.
  - `state-diff/nonroot-ignored-root-only`: first worker call logs one
    `ignore nonroot`, `armed` count 0, file absent, peak 0, zero locks on
    both root and worker; 64 more worker raw states remain one log and no
    state changes.  Root then arms and drives one event while 32 worker calls
    during hold and one worker call during each after-read gap do not alter
    root shadow/after-count or file; final event has `after_reads=8`,
    `frames_press_to_after=9` and the root's changed word.  The worker context
    uses `process_ctx=&g_ctx`, `vm_extents=NULL`, zeroed own mutex.
  - `state-diff/root-only-concurrency`: four real Windows worker threads
    spin calling the hook with four different raw direction masks while root
    performs one press/release/8-after event.  Each thread executes >0 calls;
    exactly one event/one record is written, `buttons_before=0x10`,
    `player=0`, `after_reads=8`; root lock stays balanced begin+finish=2 and
    worker mutex lock_calls==unlock_calls==0; armed and ignore-nonroot each
    stay at exactly one.  (This host harness is Windows-only; non-Windows
    builds keep a single peak check.)
  - `state-diff/lock-domain-vm-mutex`: root neutral still zero locks; press
    only begin=1; after 8 only finish=1 (total 2); invalid root read zero; a
    valid NULL-context call logs `ignore nonroot` (not armed) and zero locks.
  - Prior sections (W3201 timing/window/consecutive/no-change, format,
    player field 0, budget/truncation/filter, both shims) remain passing.
- **SDK**: real iPhoneOS 27.1 SDK / clang 23.1.4 `-c -O2`:
  `ogmd_touch_state_diff.c.o` **21,520 B** sha256
  `1E882378D1B6651B535C78636AF28562D6297F6090FCD0369EE871BA48442F8B`;
  `ogmd_ios_input.c.o` **24,424 B** unchanged sha256
  `5A4C012665183186E07E876D614CB094A15054805A7E08FCB75D63D7F3C035DB`;
  compiled=2 fails=0, 0 warnings.  No push/dispatch/game start/window/device
  run.
- **Residual risk**: no device run yet.  If the real game polls the pad ONLY
  from a worker (never the root), the safe root-only design will produce no
  event; the new `ignore nonroot` line will prove that case and must be
  reported rather than silently changing the state domain.  NULL/worker calls
  log once per run; root's armed log requires a valid read.  If shims are
  never called or env is not loaded, neither line appears.  W3201's 8-after
  window/new-press cutoff and `player=0` v2 caveats remain.

## W3227 - engine-state map direct touch (normalized, default OFF)

The old single-finger map PASS path is still the pixel classifier + D-pad
steps (`ogmd_touch_target.c`) or the Android `aot_direct_touch.cpp` ray cast
into the GPU-only cursor at `0x1037b320` (which can never be read on iOS:
`prot=0x2`).  W3227 adds a third, PS4-engine-state path that does not depend
on cursor colours or fixed `STEP_X/STEP_Y/DEPTH`.

New file `Core/ogmd_map_grid.c/.h` is pure C11 and host-tested:

- `ogmd_map_geometry_valid` / `cell_in_grid` / `cell_in_view` validate H
  (`width=H+0xE8`, `height=H+0xEC`, visible rectangle `+0x310..+0x31C`,
  origin `+0x320/+0x324`).  The PS3 `.mtd` tables span 24x24 .. 41x50 cells;
  the guard allows 1..256.
- `ogmd_map_cell_centre_xz` mirrors `_fn_0x35c500` (R+0x68 via
  `_fn_0x314ab0`): `wx = origin_x + x + 0.5`,
  `wz = origin_z + y - height + 0.5`.
- `ogmd_map_raw_cell_from_world` / `_view_cell_from_world` mirror
  `_fn_0x35c430` (R+0x60 via `_fn_0x314a60`): `gx = trunc(wx-origin_x)`,
  `gy = trunc(wz-origin_z+height)`, then clamp to the visible rectangle.
  The direct-touch plan uses the raw value and rejects a cell outside
  H's grid or the visible rectangle instead of clamping an outside tap.
- `ogmd_map_raycast_content` is the existing ground-plane ray cast extracted
  into the pure module (content-normalised gx/gy, `plane_y` world elevation,
  column-major VP).  `ogmd_map_view_proj_plausible` rejects zero/NaN and a
  singular x/z block.

`ogmd_direct_touch.c` now has a read-only PS4 state snapshot:

```
P = *(u64*)0xFA4130; B = *(u64*)(P+0x8038); W = *(u64*)(B+0x678)
Q = *(u64*)(W+0x10);  MLR = Q+0x1700; R = *(u64*)MLR
requires R == B+0x5e0, *(u32*)R == 0xE5D690, *(u64*)(R+8) == B
V = *(u64*)(B+0x8b50); H = *(u64*)(V+0x1e0)
view-projection = float[16] at 0x01047090; plane_y = *(float*)(B+0x385c4)
```

Every dereference goes through the existing `guest_range` no-fault-in rule;
any failed check returns a short static `error` string (`p`, `b`, `w`, `q`,
`r`, `r_mismatch`, `r_vtable`, `r_backlink`, `visual`, `h`, `geometry_read`,
`geometry_invalid`, `plane_read`, `plane_invalid`, `vp_read`, `vp_nonfinite`,
`vp_implausible`) and the path fails closed.

Enable with the exact environment value `PS4_GNM_TOUCH_MAP_DIRECT=1`
(default absent/any other value: the old code path, bit-for-bit).  When
enabled, the neutral-map branch of `resolve_tap`:

1. takes the snapshot (caller holds `vm_mutex`, read-only),
2. ray casts the content-normalised tap onto the current cursor elevation
   `plane_y`, converts the world x/z with `_fn_0x35c430`'s formula,
3. requires the cell to be in `[0,width)x[0,height)` and in the visible
   rectangle; otherwise logs `MAP_DIRECT miss ... reason=...` and falls
   through to the legacy path (which still fails closed on retail),
4. stores `(gx,gy)` + MLR and returns `TAP_RESOLVE_MAP_DIRECT`.

`ogmd_direct_touch_consume` unlocks `vm_mutex` before the commit because the
commit runs game code.  On the root guest thread it calls, via the existing
`recomp_shim_call_guest` (the same contract ps4_font/ime/json use):

```
_fun_0x19f970(MapPoint*)                      ; default-constructs type 3
[MapPoint+0x1c] = gx; [MapPoint+0x20] = gy    ; grid pair read by _fn_0x19fa70
_fun_0x19de20(MLR, MapPoint*, 0)              ; SetCursor: grid->world, R+0x98, clear state
```

The 0x30-byte MapPoint lives in the free guest-stack gap below the shim's
`ctx->rsp` (call rsp = `(rsp-0x400)&~15`, scratch = call rsp + 0x10).  The
call is made only when the state snapshot validated the R/MLR chain.  Host
builds compile the commit as a false stub (host tests cannot execute lifted
guest code); integration tests still cover the plan/miss/env/default-off/
read-only-diagnostic branches.

Default-on read-only diagnostic (independent of the feature gate):
`ogmd_direct_touch_observe_scene` logs one `MAP_STATE ok=...` line whenever
the validity of the chain/geometry/vp changes (usually once per map), with
P/B/W/Q/MLR/R/vtable/V/H, `size=WxH`, `view=[minx..maxx,miny..maxy]`,
`origin=(x,z)`, `plane_y`, `cursor=(x,z)` and `vp0=(4 values)`.  It never
writes guest memory.  This is how the next normal run self-collects the
real H dimensions/origin/view-projection without asking the user for a test
session.  Logs are emitted through the existing `host.diag` callback.

Host coverage added in `test_touch_core.c` (Windows host, `run_host_tests.ps1`):
`sections map-grid/geometry-valid`, `map-grid/formulas`, `map-grid/raycast`,
`map-grid/plan-and-gate`, `map-direct/state-snapshot`,
`map-direct/state-fail-closed`, `map-direct/resolve-integration`,
`map-direct/state-observation`.  The pure suite enumerates all 18 distinct
PS3 `.mtd` `(width,height)` pairs (24x24 .. 50x41), round-trips cell centres
through the `_fn_0x35c500`/`_fn_0x35c430` formulas, pins truncation-toward-
zero, the visible clamp, out-of-grid/out-of-view rejection and NaN/singular
failures; the state suite builds a fake P/B/W/Q/R/V/H chain in the guest
arena and certifies every error string, the snapshot fields, a hit
`cell=(1,2)`, the env gate default-off control, and the MAP_STATE log latch.

Verification (local, no game start/window/push/dispatch): host
`PASS: 2442 checks, 0 failures` (W3211 1677 + 765 new); real iPhoneOS 27.1
SDK / clang 23.1.4 `-c -O2` for `ogmd_direct_touch.c`, `ogmd_map_grid.c`,
`ogmd_ios_input.c`: compiled=3 fails=0 warnings=0.
`ogmd_direct_touch.c.o` 28,984 B sha256
`EF76FC7A36177109495325B6B09CC18DE26C33903A761A4EF4D502906C52EBDA`;
`ogmd_map_grid.c.o` 3,464 B sha256
`433C1B3BAAB22BF16D497F0003B3C51F1AFB7BF9EF9D86FA957DC44B8086811D`;
`ogmd_ios_input.c.o` 24,424 B unchanged sha256
`5A4C012665183186E07E876D614CB094A15054805A7E08FCB75D63D7F3C035DB`.

Residual risks (all require a real device run before the flag may be
turned on): (a) `0x01047090` being the real view-projection is inferred
from R4's state-diff float block sitting at `0x10470c4..cc` inside the
object reachable from `*(0xea3a20)=0x1046d18` (`0x1046d18+0x378=0x1047090`);
it is not yet proven by a live read.  (b) `plane_y=B+0x385c4` is the last
cursor world elevation written by R+0x98/+0xa8; it may be stale/zero
before the first SetCursor.  (c) Calling the game's `_fn_0x19de20` from a
pad shim is untested on device and must start with one tap at a time with
the flag off by default.  (d) A cell may be inside the map rectangle but
not walkable; walkability/obstacle legality is not modelled by this
geometry layer.  (e) The legacy path, colour thresholds and fixed steps are
untouched; `-Wpointer-sign` on mincore was fixed with an `__APPLE__` cast
only.

## W3244 - map-direct priority over the colour classifier (default OFF)

W3227 added the engine-state resolver behind the colour classifier's PASS
fallback.  W3244 turns the same exact-`"1"` flag
(`PS4_GNM_TOUCH_MAP_DIRECT=1`) into the map-scene priority: when it is on,
the classifier's map MOVE/CONFIRM, its radar-less/probe-miss PASS, and a
cursor-miss BLOCK must not act first or swallow the tap.  Absent/any other
value keeps the old r014/r015 behaviour unchanged.

### Pure routing decision

`OgmdMapTapRoute ogmd_touch_target_map_route(const OgmdTouchTarget *t, int
action, bool scene_is_map, bool map_direct_enabled)` in
`Core/ogmd_touch_target.c` returns exactly one of
`OGMD_MAP_TAP_ROUTE_CLASSIFIER` / `OGMD_MAP_TAP_ROUTE_DIRECT`:

- flag OFF, NULL target, or `scene_is_map == false` -> CLASSIFIER (old path);
- flag ON + map scene + `map_tap_on_ui == true` -> CLASSIFIER for ordinary
  actions (a genuine card/UI-covered tap never passes through to map direct);
  the W3245 unaccepted-probe card PASS is the one DROP exception (see end);
- otherwise `menu == OGMD_MENU_MAP && on_map` with action MOVE / CONFIRM /
  PASS / BLOCK -> DIRECT;
- otherwise `menu == OGMD_MENU_NONE && !on_map && action == PASS` (no radar,
  probe miss) -> DIRECT;
- everything else (any other menu: action/forecast/weapon/status/unit/
  command/scenario/difficulty/title/intermission/question; bottom-dialogue
  CONFIRM with menu NONE; BACK/DETAILS; inconsistent state) -> CLASSIFIER.

`OgmdTouchTarget` has one new field, `bool map_tap_on_ui` (W3244).  It means
"this sample tap lands inside a genuine card/UI panel", not "a cursor was
found".  `ogmd_touch_target_tap()` resets it; `map_tap()` sets
`card && inside_card(tx, ty)` right after computing the two existing card
rail rows (before its `best < 16` early return, so a cursor miss on a card
is still UI); `probe_clear_pass_state()` resets it; the probe sets
`(ally_card || enemy_card) && inside_card(x, y)` after accepting a cursor.
Probe cards still require the dark panel plus rails, so the phantom
red-ground "card" does not block (and stays eligible for map direct).
`map_tap` keeps its old rail-only card definition, exactly the same inputs
that already decided its card BLOCK; no threshold changed.

`sampleDidCompleteWithRGBA:` in `OGMDTouchOverlayView.m` consults the pure
route after the wheel/handle block and before the BLOCK-retry and
`plan_after_sample` branch.  On DIRECT it logs
`tap map-direct route ...` and calls `deferAction:OGMD_PENDING_MAP_DIRECT`
(the internal sentinel `-3`), then returns, so the classifier's
MOVE/CONFIRM is never handed to `finishAction:`.  The deferral uses the same
first-up + 260 ms tap-sequence deadline as a normal single-tap MOVE;
`commitSingle` handles the sentinel by calling
`callDirectTouchOnTapAtPoint:_upPoint` once, logging
`tap map-direct commit queued=...`, then `forgetTactical`.  If the direct
queue rejects, it logs `tap map-direct queue rejected -> drop (no Circle, no
classifier MOVE/CONFIRM)` and does nothing else.  A double tap still cancels
the pending sentinel through the existing `singleGen`/`forgetTactical`
second-tap CIRCLE path; the first tap does not queue direct before the
double-tap window closes.  `_confirmTile`/recheck is only set by the old
classifier MOVE path and is untouched.

### Resolver priority

`ogmd_direct_touch.c` keeps the W3227 map-direct branch first in the neutral
map path.  With the flag on and the state snapshot/plan failing, it now logs
`MAP_DIRECT miss ...` plus `W3244: no legacy cursor fallback` and returns
`TAP_RESOLVE_REJECT`; it never falls through to the old GPU-only
`0x1037b320` cursor read/CAS-teleport (a second map path) and never sends a
Circle.  Branch A/B/C (intermission/tactical menu jumps), the `gy >= 0.72`
dialogue safe-zone, and all non-map resolver behaviour are unchanged; with
the flag off the legacy path is byte-for-byte the old one.

### Host coverage (W3244)

`test_touch_core.c` new sections (workspace harness, not part of the app
target): `map-route/gate-and-map-actions`, `map-route/ui-card-and-nonmap`,
`map-route/exhaustive-single-result`, `map-route/radar-map-color-results`,
`map-route/radar-card-ui-block`, `map-route/radar-less-attack-probe`,
`map-route/genuine-card-vs-phantom-card`,
`map-route/dialogue-confirm-stays-classifier`, and
`map-direct/flag-on-authoritative`.  They cover: flag OFF/scene gate;
MOVE/CONFIRM/PASS/cursor-miss BLOCK -> DIRECT only when enabled; every other
menu + dialogue CONFIRM + BACK/DETAILS -> CLASSIFIER; exhaustive
13x2x6x2x2x2 combination table with exactly one route each; radar-visible
synthetic cursor MOVE/CONFIRM and cursor-miss BLOCK; radar card occlusion
(with and without a detected cursor) with `map_tap_on_ui`; radar-less
attack-target probe CONFIRM/MOVE/miss; genuine vs phantom card;
dialogue-window confirm stays classifier; and resolver flag-on hit/miss
leaving a nonzero legacy cursor untouched with no Circle on miss.

Host result after the W3245 follow-up: **PASS 3984 checks, 0 failures**
(W3227 2442 baseline + W3244 1502 + W3245 40).  Real iPhoneOS 27.1 SDK /
clang 23.1.4 `-c -O2` at the current tree:
`ogmd_touch_target.c.o` 85,336 B sha256
`04AB5495B0307A9307FA9642DABDC13EA721FE83A3E1BCDB2A701C924931633A`;
`ogmd_direct_touch.c.o` 29,112 B sha256
`7F8BFCE852E8391949C708F8E07207B3EC4AC3D44A2D5B98D0330CF771814D58`;
`OGMDTouchOverlayView.m.o` 269,624 B sha256
`C31CEA0FB911B1F3FF1722D8E76E5ECF3D1F6786D490E6644F88F5889DD77841`;
compiled=3 fails=0 warnings=0.  `go build ./...`, `go vet ./...` and the
pkg/cli source-selection tests pass.  (W3244 commit ce8d95a itself had PASS
3944 and object hashes `56580B3B…/7F8BFCE8…/E06BE64F…`.)

### Residual risk

No device or ObjC runtime run: the priority policy and its pure host coverage
are verified, UIKit call order is SDK-compiled only.  `map_tap_on_ui` reuses
the classifier's existing card evidence: a real card the old detector fails
to see (rails missing) would still be treated as a cursor miss and could go
direct, and map_tap's normal path only has the rail rows (the probe has the
dark-panel check).  Conversely a rail false positive keeps that tap on the
old classifier path (never widens the false-touch surface).  Non-map menus are protected only
when the classifier sets a non-MAP menu; an unrecognized non-map surface that
returns bare PASS is treated as map background, which is the same PASS ->
guest-direct assumption the old code already made (now via engine-state).
Double tap still means "confirm the current cursor" and does not first apply
the first tap's deferred direct movement.  The W3227 risks for view-projection
0x01047090, plane_y, H dimensions and the in-shim `_fn_0x19de20` call remain.

### W3245 follow-up: unaccepted probe on a genuine card must drop

W3244 set `map_tap_on_ui` only after the probe accepted a cursor.  The probe
starts with `probe_clear_pass_state()`, so an unaccepted cursor (`!bc.have` or
rejected: `action == PASS`, `menu == NONE`, `!on_map`) on a real card left
`map_tap_on_ui == false`; the bare PASS then routed DIRECT (or, if kept
CLASSIFIER, the overlay's old `finishAction(PASS)` -> `forwardSinglePassTap`
would still queue the engine-state resolver).  W3245 fixes both halves:

- `map_probe_impl()` now sets
  `t->map_tap_on_ui = (ally_card || enemy_card) && inside_card(x, y)` right
  after `probe_card_flags()`, before the `!bc.have` / `!accepted` returns.
  The same probe dark-panel + rail card gate is used (phantom red-ground card
  still does not count).  Accepted-cursor card taps are unchanged.
- `ogmd_touch_target_map_route()` has a third outcome
  `OGMD_MAP_TAP_ROUTE_DROP = 2`: flag ON + map scene + `map_tap_on_ui` +
  (`menu == NONE`, `!on_map`, action PASS) -> DROP.  All other card/UI
  actions stay CLASSIFIER exactly as W3244; flag OFF or `scene != 1` still
  returns CLASSIFIER so the old PASS path is unchanged when the feature is off.
- `sampleDidCompleteWithRGBA:` handles DROP before DIRECT: it logs
  `tap map-direct UI-blocked PASS -> drop (W3245: no direct, no Circle, no
  finishAction)`, calls `forgetTactical` and returns.  It does not call
  `deferAction`, `forwardSinglePassTap`, `finishAction` or `finishAction(PASS)`;
  there is no direct queue and no Circle.  The old probe return (`PASS`) is
  kept, so with the flag off the probe/PASS behavior is unchanged.

Host tests after W3245: **PASS 3984 checks, 0 failures** (W3244 3944 + 40).
The W3244 exhaustive table now expects DROP for the one `enabled+scene+ui`
bare-PASS combination (`direct=5, drop=1`); new section
`map-route/probe-card-miss-no-leak` covers (a) genuine enemy card with no
candidate at all (`!bc.have`, `pr.best==0`): action stays PASS, `map_tap_on_ui`
true, in-card flag-ON route = DROP, flag-off = CLASSIFIER, same frame outside
the card `map_tap_on_ui=false` route = DIRECT; (b) rejected cursor
(`best>=16`, `second>=16`, margin<5) on a genuine card: in-card DROP,
outside-card DIRECT; (c) accepted cursor + genuine card still BLOCK ->
CLASSIFIER (W3244 path untouched).  W3244's 3944-check baseline stays green.
`go build ./...`, `go vet ./...` and the pkg/cli source-selection tests pass;
real iPhoneOS 27.1 SDK compile of the three changed units reports
compiled=3 fails=0 warnings=0.  Residual risk is unchanged: no device/ObjC
runtime run; a real card that the existing rail/dark-panel detector misses is
not flagged; `DROP` is only reachable with the flag on.

Residual W3245 risk: DROP depends on the probe's card evidence itself, so a
card the existing detector misses still cannot be blocked; accepted-cursor
card taps intentionally remain on the old classifier path (retry/drop), not
DROP; no new UI detector or threshold was added.

## W3251 - map-state diagnostics and colour fallback (r016 source candidate)

The first r015 device log (user-r015-diag-20261228-1010) showed the
`PS4_GNM_TOUCH_MAP_DIRECT=1` resolver queued map taps but every one failed in
`ogmd_map_direct_read_state()` with the old coarse `error="b"`.  The two
`MAP_STATE ok=0 reason=b P=0x0` lines in that log were emitted during startup
before `touch scene=0` / `scene 0 -> 1`; they do not prove the tap-time P.
The old `b` label conflated P==0, a failed read of `*(P+0x8038)`, and a zero
B.  W3251 keeps the map-direct path (still default OFF) and adds:

- **Fine-grained read_state diagnostics** (`ogmd_direct_touch.h/.c`):
  `OgmdMapDirectState` now carries `reason`, `failed_addr`, `p_b_addr`
  (p+0x8038), and a copy of the guest_range text in `range_detail`.  The
  legacy `error` field keeps its old coarse values (`p`, `b`, `w`, ...); the
  new `reason` separates `p_read_fail`, `p_zero`, `b_read_fail`, `b_zero`
  (and analogous `w_*`, `q_*`, `r_*`, `visual_*`, `h_*`, geometry/plane/vp
  reasons).  `p_zero` now reports error=`p`/reason=`p_zero`; it no longer
  looks like a B failure.
- **`MAP_STATE` signature logging**: `observe_scene()` logs whenever the state
  signature changes, not only when valid/invalid flips.  An invalid detail
  change (p_zero -> b_read_fail -> ...) logs a new `MAP_STATE ... error=...
  reason=... P=... p_b_addr=... failed_addr=...` line; for a failed
  guest_range read it also logs `MAP_STATE range: <guest_range text>`.  A
  valid map change with a different geometry logs too (`size=`, `view=`).
  Startup `P=0` remains visible but is labelled `reason=p_zero`.
- **`MAP_DIRECT miss` detail**: logs fine `reason`, coarse `error`, `P`,
  `p_b_addr`, `B`, `failed_addr`, and `range="..."` (140 chars) when
  read_state fails; a state-valid/plan-failed tap logs `reason=plan_failed`
  with P/B/size/view.  No guest write is added.
- **Colour fallback without double action** (overlay + atomics): the root
  pad observe/resolve publishes `ogmd_direct_touch_map_engine_ready()` and
  `..._reason()` (`_Atomic`).  `configure()` resets them to
  `false`/`unobserved`.  In the sample-result routing block, `DROP` (W3245)
  still wins; for `DIRECT` the overlay now suppresses the classifier only
  when `ogmd_direct_touch_map_engine_ready()` is true.  If it is false
  (e.g. r015 `b_read_fail`/`p_zero`), it logs
  `tap map-direct unavailable reason=... -> keep classifier action=...
  (W3251 color fallback; no direct queue)`, does **not** queue/defer a
  direct tap, and falls through to the original classifier branch:
  MOVE/CONFIRM run through the r014 `finishAction` path, a cursor-miss
  BLOCK retries/drops as before, and PASS goes through its existing old
  PASS path.  With ready=true the direct-only W3244 behaviour is unchanged
  (no colour action).  One tap therefore has at most one action; there is
  no Circle on a failed direct attempt.
- **Readiness is refreshed** by `observe_scene()` (about 15 Hz) and by every
  `resolve_tap()` attempt.  A successful direct hit publishes `ok`; a miss
  publishes its fine reason.  A transient true->false flip between sample
  and consume still drops that one tap (as W3244); subsequent taps fall
  back.  A state-valid but plan-failing tap keeps the W3244/W3227 drop path
  (not a colour fallback); the fallback is for explicit state-chain failure
  such as the r015 `b` stage.

### W3251 verification (local)

- Host: **PASS 4060 checks, 0 failures** (W3245 3984 + 76 new).  New section
  `map-direct/w3251-diagnostics` uses a nonresident page to force
  `p_read_fail` and `b_read_fail` (guest_range text contains `nonresident`,
  failed_addr 0xfa4130 / 0x308038), plus `p_zero` and `b_zero`; expanded
  `map-direct/state-observation` covers readiness `unobserved -> ok ->
  vp_implausible -> p_zero -> b_read_fail -> ok`, valid map-geometry
  signature changes, invalid->invalid detail logging, and the `MAP_STATE
  range:` line; `map-direct/flag-on-authoritative` now also checks
  `MAP_DIRECT miss` prints `reason=p_zero` / `reason=b_read_fail` with the
  matching P/p_b_addr/failed_addr/range and readiness reason.  All W3227/
  W3244/W3245 checks remain green.
- Real iPhoneOS 27.1 SDK / clang 23.1.4 `-c -O2`, 3 changed units:
  `ogmd_touch_target.c.o` 85,336 B sha256
  `04AB5495B0307A9307FA9642DABDC13EA721FE83A3E1BCDB2A701C924931633A` (unchanged);
  `ogmd_direct_touch.c.o` 32,816 B sha256
  `A4F4528BEB0D33DEC3194313929C6EAA72CD1D7AAAADB118F6C14A92A6EAF8B3`;
  `OGMDTouchOverlayView.m.o` 269,936 B sha256
  `E6E63C556998908474DFDF43D67441421E315841C428B72A9058744B910D47FF`;
  compiled=3 fails=0 warnings=0.  `go build ./...` / `go vet ./...` pass.
- Not device-run.  Root cause of the r015 `b` failure is NOT yet fixed: the
  existing log cannot tell P==0 vs b_read_fail/b_zero at tap time (the only
  MAP_STATE lines are pre-map).  r016 with this diagnostic should settle it;
  the same build still lets the user play via the colour fallback if the
  chain remains unavailable.  The fallback cannot rescue a read_state-valid
  but plan-failing tap, nor a one-tap gap when readiness flips between sample
  and consume.  W3227's view-projection/plane_y/H/in-shim SetCursor risks
  remain; flag still defaults OFF.

## W3256 - allow map-state reads from the write-only direct_mem Global Heap

The r015 `error=b` is explained by the game's own allocator chain, not by a
bad P address:

- `_fn_0x4d2760` (`code_068.s:53530`, allocation at `:53559`, call at
  `:53567`) allocates `0x3a810` bytes through `_fn_0xb94a90` (operator new,
  NID `fJnpuVVBbKk`, export `0x143c4d0`).  `_new_setup` (`0x143c380`, called
  from `_malloc_init` at `0x14002a0` for the `new_replace=0xe6a5b8` table)
  points the new GOT slot at `new_replace[0x10]=0x233ae0`; that replacement
  calls the game's malloc at `0x2339b0`, installed from
  `malloc_replace[0x20]` into GOT slot `0x14a1988`.
- The malloc replacement initializer at `0x2338d0` allocates
  `0x7fffc000` bytes of direct memory and maps it with `prot=0x2`; it creates
  the arena named `"Global Heap"` (string at `0xbc13d8`) and stores it at
  `0xf9b6d8`.  This is the 2047.98 MiB allocation at runtime.log:265 and the
  extent `[8] addr=0xfa00000 size=0x80000000 prot=0x2 name=direct_mem` at
  runtime.log:4650.  The 100 MiB extent at `0x1600000` is the game's
  `"TLS Heap"` and is not B's pool.
- Therefore B and P (=B+0xb20, stored at `0xfa4130`) live in the write-only
  `direct_mem` extent; W/Q/R/V/H are reached from pointers inside that
  heap-allocated B family.  The strict `guest_range()` rejects the very first
  read of B (`P+0x8038`, or `B+0x8b58`) with `prot ... want=0x1
  ext_prot=0x2 ... name=direct_mem`.  r016's W3251 diagnostics should
  confirm this as `reason=b_read_fail` (not `p_zero` / `b_zero`) and a
  `MAP_STATE range: prot ...` line.

W3256 fixes only that read gate:

- `guest_range_impl()` (`ogmd_direct_touch.c:197`) gains an explicit
  `map_state_read` mode.  It keeps the arena bounds check, the one-extent
  range check, the free/reserved rejection and the `mincore` host residency
  check.  The relaxation is allowed only when the requested access is exactly
  `PROT_READ`, the extent is exactly `PROT_WRITE`, and its name is
  `"direct_mem"` (`writeonly_direct_map_read_allowed`, `:188`).  A different
  name, extra protection bits, a free/reserved extent, a cross-extent range
  or a nonresident page still fails.
- Only `ogmd_map_direct_read_state()` uses the new `guest_read_map_state()`
  (`:311`); every P/B/W/Q/R/V/H/geometry/VP read in that function goes
  through it.  The legacy `guest_read()`, `guest_write()` and the cursor CAS
  keep the old strict `guest_range()` wrapper.  No guest mapping or
  protection is changed, no guest write is added, and no cursor/CAS path is
  relaxed.  All pointer, vtable, backlink, geometry and VP validations of
  W3227/W3251 remain in place.
- `OgmdMapDirectState.writeonly_direct_read` records whether a read crossed
  the write-only direct_mem extent.  `observe_scene()` includes it in the
  state signature and emits `MAP_STATE writeonly_direct_read=1 (W3256:
  read-only map-state path; no guest write)` on a changed state.  A
  successful write-only-heap read publishes `ready=true`; a failure still
  publishes its W3251 reason and keeps the W3251 colour fallback, the W3244
  direct-only priority, and the W3245 card DROP.
- The feature flag is unchanged (default OFF, only `PS4_GNM_TOUCH_MAP_DIRECT=1`).
  With it on, a r016-style chain failure becomes readable and the normal
  W3227 raycast/SetCursor path can run on the next tap.  If r016 instead
  reports `p_zero`, `b_zero`, `nonresident` or a post-read failure, this
  change does not hide it: the same reason is logged and W3251's fallback
  still applies.  No device run has confirmed this yet.

### W3256 verification (local)

- Host: **PASS 4113 checks, 0 failures** (W3251 4060 + 53 new), including
  `map-direct/w3256-writeonly-direct-mem`: a full P/B/W/Q/R/V/H chain inside
  a 0xfa00000-sized `direct_mem` extent with `prot=PROT_WRITE` reads `ok`
  with `writeonly_direct_read=1`, plans and commits `(1,2)` with the flag on;
  the same chain in a readable heap reports the flag false; `anon`,
  `WRITE|EXEC`, free, reserved and nonresident-page variants still fail at
  `b_read_fail` with the original detail; a later `geometry_invalid` keeps the
  flag.  All W3227/W3244/W3245/W3251 sections still pass.
- Real iPhoneOS 27.1 SDK / clang 23.1.4 `-c -O2` on
  `Core/ogmd_direct_touch.c`: compiled=1 fails=0 warnings=0,
  `ogmd_direct_touch.c.o` 33,712 B sha256
  `F798BBA4EE01A70D77FF549312D84CB50440B0BE7C88FAC793EFD48ED308CF13`
  (source sha256 `2E6FEB783C6D60D51528B9155A9CD27BE0FD6EE6D1389535FBC9F7DFF5C0010D`).
  `go build ./...` / `go vet ./...` pass.

## W3260 - ground-height target, lower-map taps, full VP / landed diagnostics

r017 (user-r017-diag-20261228-1337) showed the W3256 chain working:
`MAP_STATE ok=1 ... writeonly_direct_read=1`, 22 `MAP_DIRECT plan`, 22
`MAP_DIRECT commit ... ok=1`, and no read/plan misses.  The user still saw
the cursor landing on the wrong cell.  Two concrete faults remain.

- **Lower-map taps became CIRCLE.**  `resolve_tap()` checked
  `gy >= 0.72 -> PASS_CIRCLE` before the W3227 direct branch, even with the
  feature on.  r017 had 9 `MAP_SAFEZONE` hits after map entry, all logged
  `action=MOVE menu=MAP on_map=1`; they queued direct and then fell through
  to `consume fallback CIRCLE`.  W3260 gates the legacy safe-zone branch on
  `!map_direct_feature_on()`.  With the feature ON the overlay already routes
  only map-shaped results (map MOVE/CONFIRM/PASS/BLOCK or the no-menu PASS)
  here; genuine dialogue `CONFIRM` stays CLASSIFIER and never reaches this
  code.  Flag OFF keeps the old lower-screen dialogue advance exactly.
- **The plan used the current cursor's height as the whole-map plane.**
  `B+0x385c4` is the last cursor's world y (`set_cursor` writes it with
  x/z), not the ground of the tapped cell.  The real source is
  `H+0x300`: `_fn_0x32ef80` indexes it as `(row*width+col)*0x1c0`, and
  `_fn_0x4be980` returns
  `(float[+0x14] + float[+0x24] + float[+0x34] + float[+0x44]) * 0.25f`
  when byte `cell+0xa0` has bit `0x10` (otherwise 0).  This is exactly what
  the game's `R+0x68` / `_fn_0x35c500` grid->world path uses for world y.
  The map MTD files confirm it: the four big-endian floats at record offset
  +6 are the four corner heights.  For m0100, MTD averages match the r017
  `plane_y` of settled cursors exactly: (13,21)=0.38, (13,17)=0.0575,
  (11,21)=0.1125, several flat cells=0.04.  In contrast, the first r017 plan
  used plane_y=0.38 while its planned cell (11,16) has ground 0.04; plan 7
  used 0.04 for cell (11,21) whose ground is 0.1125.  The old single-plane
  solve therefore chases the previous cursor's elevation.
  `ogmd_map_direct_read_state()` now reads `H+0x300` into
  `OgmdMapDirectState.cell_table`.  The new
  `ogmd_map_direct_plan_ground()` scans the visible rectangle, reads each
  cell's 0x1c0 bytes through the same validated map-state read path, gets
  its average corner height, casts the tap ray at that cell's height, keeps
  the hit cell (`raw cell == candidate`), and chooses the smallest positive
  clip-w (nearest surface).  `plane_y` remains only as the legacy fallback
  when the map has no cell array (`cell_table==0`), keeping synthetic/older
  fixtures and the fail-closed behavior intact.  The state also carries the
  selected height as `ground_y` in the plan log.
- **Diagnostics for the remaining ambiguity.**  Per plan attempt the log now
  prints the complete 16-float VP (four rows in memory order), a
  `cursor_proj` line obtained by projecting the current cursor world
  `(B+0x385c0, c4, c8)` through the same VP (sample pixel + clip w), and the
  plan's `ground_y=... hits=...`.  After a successful SetCursor commit the
  consume path re-locks `vm_mutex`, re-reads state, converts
  `B+0x385c0/c8` back with the H formula, and logs
  `MAP_DIRECT landed cell=(..) planned=(..) match=... world=...`.
  This separates a wrong plan from a wrong MapPoint/SetCursor or a stale
  camera.  It is read-only.
- `ogmd_map_grid` gains `ogmd_map_raycast_content_w` (same ray cast plus
  clip-w) and `ogmd_map_project_content` (column-major VP -> content
  normalized screen).  `ogmd_map_raycast_content` remains the old API.

### W3260 verification (local; no device run)

- Host: **PASS 4143 checks, 0 failures** (W3256 4113 + 30 new).  New
  `map-direct/w3260-ground-height` builds a synthetic `H+0x300` cell array
  with four corner heights 0.5, verifies the average/ground-aware plan picks
  `(2,2)` where old `plane_y=0` picks `(2,1)`, verifies `ground_y=0.5`,
  `hits=1`, exact `ogmd_map_project_content`, and the `cell_table==0`
  fallback.  `map-direct/w3260-safezone-map-keeps-direct` verifies a gy=0.80
  map tap commits `(1,2)` with flag ON (no MAP_SAFEZONE, no CIRCLE) and that
  flag OFF still takes the old MAP_SAFEZONE -> CIRCLE path.  All W3227/
  W3244/W3245/W3251/W3256 checks pass.
- Real iPhoneOS 27.1 SDK / clang 23.1.4 `-c -O2`, 2 changed units:
  compiled=2 fails=0 warnings=0.
  `ogmd_direct_touch.c` source sha256
  `75181FC2D05BF4C017CAEE30A7A53DF17AC3E2D2504B389C4BC1FA4B0B321059`;
  `ogmd_map_grid.c` source sha256
  `97B45080AC5F43A912E433BDB0706A0CE12A3F354E7D6A0C5281A4498FC410F9`.
  `go build ./...`, `go vet ./...` and the source-selection tests pass.
- **Open, and not hidden by this patch:** r017 logged only `vp0` (the first
  four floats) at map entry; it did not log the full 16 floats per plan, the
  current cursor's projected screen position, or a post-commit world point.
  W3260 adds those.  If plan cells are still wrong on the next run, compare
  `MAP_DIRECT cursor_proj` sample=(u,v) against the same tap's colour `cand`
  (they must agree for the projection to be the real cursor VP) and check
  `landed` vs `planned`.  Do not treat `0x01047090` as a proven current VP
  yet: the first four floats are compatible with a column-major camera
  basis, but they cannot by themselves prove the matrix layout or the
  address.  The height lookup itself is proven against MTD data and the
  engine's `_fn_0x4be980`.

## W3266 - PS3 alignment and the unresolved projection source

The PS3 W3261 report (`PS3-R门面与屏幕到格静态取证-W3261-20261228.md`)
closes the PS3 R facade:

- `R = *(root)`, `M = *(R+4)`, `H = *(M+0x3970)`, `G = *(H+0x180)`;
  `W=G+0x70`, `Hgt=G+0x74`, visible rect `G+0x298..0x2A4`,
  originX/Z=`G+0x2A8/+0x2AC`, `cells=G+0x290`, stride 0x1c0.
- `R.vt+0x34` (`4EE620` -> `5532A4`) is grid->world:
  `wx=originX+gx+0.5`, `wz=originZ-Hgt+gy+0.5`, `wy` = 0 if
  `(cell+0xa0 & 0x10)==0`, else `0.25*(f32[cell+0x14/24/34/44])`.
- `R.vt+0x30` (`4EAA1C` -> `552EBC`) is the inverse: truncation of
  `wx-originX` and `wz-originZ+Hgt`, then clamp to the rect; it ignores y.
- PS3's `SetCursor`/MapPoint path only consumes an int2.  It does not contain
  any screen-pixel-to-grid or camera code.

W3260's PS4 x/z formulas, half-cell/axis signs and H+0x300 per-cell four-
corner average already match those PS3 formulas line for line (PS3 has a
different H/G/M layout; the formulas and record stride are identical).  The
safe-zone fix and per-cell height lookup stay.  **The missing piece is the
PS3-equivalent current map/cursor view-projection.**  The PS3 report has not
found the PS3 camera/VP function; Android's `pointer(0)` table is a UI
rectangle hit index, not a map-cell projection, so it is not used.

PS4 `0x1047090` is still an unproven candidate.  r017 only logged its first
four floats at map entry; r014 normal-map D-pad movement changed the adjacent
16-float candidate at `0x1046fa0`, while the walk/attack runs changed
`0x1047090` fields.  Without the full matrix at a plan and a projected
current-cursor pixel to compare with `cand`, neither candidate can be
declared the live cursor VP.  W3266 therefore adds read-only comparison
data only:

- `OgmdMapDirectState.alt_view_proj[16]` / `alt_vp_valid` from
  `0x01046fa0`; `read_state()` uses the same guest_range/map-state path.
- Per plan, after the existing `MAP_DIRECT vp16=[...]`, logs
  `MAP_DIRECT vp16_alt=[...]`, and four candidate projections of the current
  cursor world `(B+0x385c0/c4/c8)`: `cursor_proj` (primary column-major),
  `cursor_proj_alt name=primary_transposed`, `name=alt`, and
  `name=alt_transposed`.  Compare their `sample=(u,v)` with the same tap's
  `cand`; they are diagnostics, not a new projector or a fitted camera.
- No functional selection between the matrices is made in W3266.  The
  ground-height plan and safe-zone fix from W3260 remain the only behavior
  changes; the projection question is a declared blocker pending this data.

## W3272 - replace the cache-slot guess with the real camera chain

W3267 proved that `0x01047090` and `0x01046fa0` are per-draw cache slots in
the global object `0x01046eb0` (slot1+0x40 / slot0+0x70, rotated by
`0x86fac0`), not map camera matrices.  W3272 deletes the old
`OGMD_ADDR_VIEW_PROJ` / `OGMD_ADDR_MAP_ALT_MATRIX` constants and every read
of them.  The flag-OFF legacy colour path and the provisional scene hint use
the same new camera reader rather than the removed slots.

The real map camera is read from the W3267 chain with the existing
`GuestAccess` / `guest_read_map_state()` path (no raw dereference, no
permission change):

```
P  = *(u64*)0x00FA4130                 // already validated by the R/B chain
Rm = *(u64*)(P + 0x8030)               // map render object
C  = *(u64*)(Rm + 0x20)                 // camera state object
   vp_source    = C + 0x1d0             // 16 float, row-major, row-vector
   vp_snapshot  = C + 0x2b0             // PCamera copy; W3271 authoritative
   projection   = C + 0x190
   world_matrix = C + 0x100
   near / far   = C + 0x218 / 0x21c
```

- `ogmd_map_direct_read_state()` checks `Rm != 0` / 8-byte aligned and
  `C != 0` / 16-byte aligned, reads both `C+0x1d0` and `C+0x2b0` on every map
  state read.  Per W3271 the renderer receives the snapshot, so the accepted
  `state.view_proj` is **`C+0x2b0`** only after `source == snapshot` within
  `1e-5` relative and **two consecutive reads** are unchanged.  A mismatch or
  instability is retried from the full `P -> Rm -> C` chain (up to five
  attempts) and still failing closes the state with
  `vp_snapshot_mismatch` / `vp_snapshot_unstable`; there is no fallback to an
  old slot or a mix of two frames.
- Reads of `projection`, `world_matrix`, `near` and `far` are mandatory and
  finite; near/far must satisfy finite, near>0, far>near.  All four 16-float
  matrices use the generic finite + 4x4 non-singular check
  (`ogmd_map_view_proj_plausible`, determinant with partial pivoting).  The
  old `vp[0]*vp[9]-vp[1]*vp[8]` 2x2 gate is gone because it belonged to the
  column-major cache-slot guess.  `C+0x190` projection additionally passes
  the W3271 builder shape `[Fx 0 0 0; 0 Fy 0 0; cx cy cz -1; 0 0 cw 0]`
  (`proj_shape` fail-closed); it is a projection, not the combined VP.  The
  ground-plane solve still checks its own determinant and range.
- `state.view_proj` is a direct copy of the verified `C+0x2b0` snapshot
  (equals `C+0x1d0` source); no transpose or unit conversion.  W3271's
  `0x934410` PCameraPerspective builder proves row-major storage and row-
  vector multiplication, `clip.w=-z_view`, NDC x right / y up, OpenGL
  [-1,+1] depth; `gy=(1-ndc.y)/2` is therefore the builder-implied content
  y-down mapping (still to be confirmed against `cand` in r018).
  `ogmd_map_project_content` / `ogmd_map_raycast_content_w` use
  the W3267 row-major/row-vector indexing (`clipX=vp[0]*x+vp[4]*y+vp[8]*z+
  vp[12]`, etc.).  NDC y uses `gy=(1-ndc.y)/2`; this sign is still an
  on-device validation item, not a proven fact.
- W3260's PS3-aligned `cell_centre_xz` / `raw_cell_from_world` / 0x1c0
  four-corner ground height and the W3260 safe-zone gate are unchanged.
- New per-tap logs: `MAP_DIRECT camera P=... Rm=... C=... near=... far=...
  aspect=... fov=... vp_diff=... snapshot_match=... valid=...`, full
  `MAP_DIRECT vp16=[...]` (authoritative snapshot), `vp16_src=[...]`
  (source), `vp16_proj=[...]`, `vp16_world=[...]`, and
  `MAP_DIRECT cursor_proj ... world=...`.  `MAP_STATE` includes Rm/C,
  near/far, vp_diff/snapshot_match.  `ground_y/hits`, `cursor_proj` and
  `MAP_DIRECT landed ...` from W3260 are retained.  These are verification
  logs; the functional change is the new VP source and validation.

## W3284 - automatic Circle after arrival; map direct default ON

R018 showed the normalized direct move itself working (plan -> SetCursor ->
landed) but no follow-up confirm: a tap moved the cursor and stopped there.
W3284 adds the missing second half and makes the feature the default.

### Default-on gate

`ogmd_map_direct_enabled()` is now true for `NULL` (unset) and for every value
other than the exact ASCII string `"0"`.  The overlay's `OGMDMapDirectOn()` no
longer reads the environment itself; it calls that same predicate, so both
layers can never disagree.  Consequences:

- no `diag.env` file is needed (and the r018 `16-...diag.env` with
  `PS4_GNM_TOUCH_MAP_DIRECT=1` stays fully valid);
- `PS4_GNM_TOUCH_MAP_DIRECT=0` is the explicit troubleshooting switch that
  restores the old pixel/D-pad path; `docs`/delivery can ship
  `diag.env.map-direct-off` from this directory as that file;
- the flag-OFF legacy cursor/CAS path, colour classifier, non-map menus and
  the `engine_ready == false` startup fallback are unchanged.  The first map
  entry still lets the W3251 fallback run when readiness has not been observed
  yet: it never queues a direct tap and never adds a second action.

### Automatic confirm state machine

A direct tap still only stages a `SetCursor` move (`TAP_RESOLVE_MAP_DIRECT`).
The confirm is a separate, later step driven by `ogmd_direct_touch_consume()`,
which the root `scePadRead*` shim calls on every pad poll (about 60 Hz), with or
without a new tap.  Timing lives in `ogmd_direct_touch.h`:

| constant | value | meaning |
| --- | --- | --- |
| `OGMD_MAP_CONFIRM_PULSE_MS` | 110 | `ogmd_ios_input_pulse_buttons(CIRCLE, 110)`, same pulse as the legacy map confirm |
| `OGMD_MAP_CONFIRM_SETTLE_MS` | 100 | minimum time from SetCursor to Circle; the same consume call can never pulse |
| `OGMD_MAP_CONFIRM_STABLE_MS` | 50 | the planned cell must stay landed this long after it was first observed |
| `OGMD_MAP_CONFIRM_DEADLINE_MS` | 650 | give up (no Circle, `reason=timeout`) if the cursor never lands/stays |

After a successful commit the state is armed with the planned cell and the map
identity snapshot (`P`, `B`, `MLR`, `H`, geometry) from the plan.  Every later
root pad poll:

1. drops the state without a pulse when a newer tap is queued (last tap wins),
   the touch layer is suppressed, the app is in the background, the surface is
   stale, the host scene is no longer gameplay map, or a command/intermission
   menu is open;
2. calls `ogmd_map_direct_landing()`.  This is a **camera-free** read: it
   validates the same `P -> B -> W -> Q -> R/V/H` chain, geometry and cursor
   through `guest_read_map_state()` but does not read the VP, projection or
   near/far.  r018 contains `MAP_STATE ... vp_snapshot_mismatch` while the
   cursor is already at the planned cell (the camera is still moving); that
   must not cancel the arrival wait.  A read failure is retried until the
   deadline and never pulses;
3. requires the cursor world x/z to be the planned cell's exact centre
   (`origin_x + x + 0.5`, `origin_z + y - height + 0.5`, tolerance 0.05) and
   the map identity/geometry to be unchanged.  "Elsewhere" before first
   arrival keeps waiting for the game to process SetCursor; "elsewhere" after
   arrival cancel matching (`moved_away`); a changed map cancels
   (`map_changed`);
4. once the cell has been observed (`arrival_polls >= 1`) and both
   SETTLE and STABLE have elapsed, emits exactly one 110 ms CIRCLE pulse.  The
   state is deactivated before the pulse is armed (still under the queue
   mutex), so one commit can never emit a second Circle.

A failed SetCursor commit (`commit ok=0`) arm nothing and logs
`MAP_DIRECT confirm not armed ... reason=commit_failed`; a plan miss is still
rejected without a queue.  The initial landed read in the commit call is
diagnostic and may already be `match=1` (W3260); it only seeds the first
arrival observation - the pulse is always a later pad poll.

The state is guarded by `g_taps_mutex` (the same lock as the tap queue, which
also protects the epoch used to detect a cancel racing the guest commit).
`ogmd_direct_touch_cancel_pending()` now drops a pending confirm too and is
called on every new touch-down from `tacticalBeginAtPoint` so a second quick
tap supersedes the first tap's queued move/confirm before its own 260 ms
defer window completes.  `set_suppressed(true)` and `configure()` do the same.
Starting the forwarded multi-touch group (`beginForwarding`, i.e. a second
finger for two-finger cancel/pinch/swipe) also calls it, so a pending confirm
can never fire from the middle of that gesture.
The double-tap pair path and its `OGMD_PAD_CIRCLE` behaviour are untouched:
a pair is decided at the second down before any direct tap reaches the root
queue, and a direct confirm fires after the 260 ms pair window.  The legacy
classifier guard (`_confirmTile` + arrival recheck) is not used by this path.

Logs (all through `host.diag`, default on): `MAP_DIRECT landed ... match=..`
on the commit poll, `MAP_DIRECT confirm armed cell=.. settle_ms=.. stable_ms=..
deadline_ms=.. pulse_ms=.. initial_landed=..`, `MAP_DIRECT arrival ...`
when a cell that was not landed at commit arrives, `MAP_DIRECT confirm cancel
reason=... elapsed_ms=...` on every abort, and `MAP_DIRECT confirm pulse
cell=.. elapsed_ms=.. stable_ms=.. pulse_ms=110 arrival_polls=.. world=(..)`.
The old `MAP_DIRECT plan/commit` and `MAP_DIRECT landed` lines are retained.

Host tests (W3284) add 143 checks: successful order
commit -> landed -> armed -> later pulse, exactly-once and exact 110 ms
duration, commit fail, never-lands timeout at 650 ms, delayed arrival
(stability window), cursor moved away, VP snapshot mismatch survival, scene
leave, suppression/cancel, command menu open, map change, queued A+B where
only B pulses, a second tap replacing an already-armed first confirm, and a
second tap that fails to plan still cancelling the first tap's pending pulse.
The old legacy tests now set `PS4_GNM_TOUCH_MAP_DIRECT=0` explicitly; the
default-on, `=0` and `=1` gate cases are pinned.

Residual on-device questions: the pulse is emitted from the root pad poll
~100-150 ms after the synchronous SetCursor; whether the game has finished
any internal cursor transition by then can only be confirmed in r019 (logs
show whether a command menu opened after the pulse).  A dialogue overlay that
does not change host `scene_state` and is not a resolver menu cannot be seen
by the C core; it would consume the Circle as an ordinary dialogue advance.
The new timing is not yet run on a device.

## W3301 - Android 1.9 touch audit, editable virtual pad and offline manual

W3301 compares the Android 1.9 touch stack with the iOS layer and fills the
two real iOS gaps: an editable/persistent virtual-pad layout and the offline
operation manual.  The normalized map direct-touch path (W3256 state chain ->
W3260 per-cell height + safe-zone -> W3272 real camera VP -> W3284 arrival
Circle + default-on) is untouched and remains the primary map path.

### Android 1.9 semantics kept/ported

| Behaviour | Android 1.9 (CUSA04712) | iOS implementation |
| --- | --- | --- |
| Single tap | contact locked on DOWN; tap requires <500 ms and <=16 dp travel (FloatingStick.java); otherwise drag | `ogmd_gesture.c` + `OGMDTouchOverlayView` use the same 16 dp / 500 ms constants |
| Double tap | TapSequence pairs at the second DOWN: gap <260 ms and within 28 dp of the previous down; emits one immediate CIRCLE without frame sampling; after a real first confirm the next tap is CONSUME; first single action is deferred until first_up+260 ms so the pair cancels it | identical `ogmd_tap_sequence_*` (260 ms / 28 dp, `sent_circle`/CONSUME); host tests pin the boundaries |
| Long press fast-forward | 500 ms hold; battle or detected dialogue frame starts R1+CIRCLE; renew every 100 ms; native touch command expires after 350 ms; release/drag/second finger ends it without a late tap | already present in `checkHold`/`renewHold`/`endHold` and `ogmd_ios_input.c` (`kTouchFastForward`, 350 ms); no change needed |
| Touch targets | 01b512b/99357a4: expanded menu/battle rows, support/counter action layouts, map cursor vs terrain/unit cards, dialogue frame, 1.15x selected-cell confirmation | `ogmd_touch_target.c` already has the same rows/cards/dialogue logic plus the W3108 capture-tuned colour gates and W3164 radar-less probe; kept (do not regress iOS capture tuning) |
| Map tap | classifier/d-pad based (steps the cursor, then an arrival recheck sends Circle) | normalized direct touch is the default and first-path on iOS; a move commits SetCursor and W3284 sends one Circle only after the landed cell stays stable; double-tap never moves |
| Two-finger | Android 1.9 `TwoFinger` for non-battle: cancel tap >10 dp, pinch lock 12 dp, horizontal lock 38 dp, 115 ms cadence, 165 ms zoom hold, two-finger tap <350 ms -> CROSS; battle forwards raw touches | iOS keeps its existing forward group: two-finger tap -> CROSS, pinch steps -> L2/R2, horizontal pan -> L1/R1, one-finger drag -> D-pad; tuned to 250 ms tap / 46 px pinch / 60 px pan.  Semantics match; this iOS engine is the validated one and is not replaced by Android thresholds |
| Virtual pad | Android 1.6 PadEditor: drag, pick from hidden list, +-10%, hide/show, reset/default, save to prefs; 60..160%; transparency slider | W3301 adds the same model/editor and persistence (below); transparency already existed |
| Command wheel | Android 1.9 has 13 wings incl. quick-load, pad layout, manual, return to launcher | iOS had 10; W3301 adds `10 = 按鍵佈局`, `11 = 操作指南` -> 12 wings (FPS wing 7 already iOS-specific).  Quick-load is a save shortcut with a discard-progress confirmation (out of this touch/manual scope) and return-to-launcher has no iOS equivalent |

### Editable virtual pad

`Core/ogmd_virtual_pad.h/.c` now carries the Android 1.6 `VirtualPad` editable
fields after the original layout: `pos_x[12]`, `pos_y[12]`, `sizes[12]`,
`hidden[12]`, plus `dp` and `revision`.  Defaults are `pos = -1`, `size = 1`,
`visible = true`; when a control is untouched the old exact geometry is
returned without the edited-layout edge clamp.  New C API (all host-tested):

- `ogmd_vpad_control_at(index)`: Android `CONTROLS` order
  `PAD, LS, RS, TRIANGLE, CIRCLE, CROSS, SQUARE, L2, L1, R1, R2, OPTIONS`.
- `ogmd_vpad_place(pad, control, px, py)`: store normalised position.
- `ogmd_vpad_set_scale` / `ogmd_vpad_scale`: clamp **0.6..1.6** (steps are
  done by the UI as +-10%, the percentage button resets exactly to 1.0).
- `ogmd_vpad_set_visible` / `ogmd_vpad_visible`.
- `ogmd_vpad_hit(pad, px, py)`: nearest visible control at the edited
  position/scale (same containment radii as Android: pad 82, sticks 64,
  shoulders/OPTIONS 50x28, face 36).  `ogmd_vpad_down` uses it too.
- `x()`/`y()`: edited positions are clamped with Android's `extent` values
  (pad 82, sticks 66, face 36; shoulders/OPTIONS 50 horizontal / 28 vertical)
  to the safe rectangle (`width - 72dp`, `52dp .. height - 54dp`).  A resize
  or orientation change calls `ogmd_vpad_layout` again; the normalised edits
  survive (clear() only resets finger state).
- `ogmd_vpad_reset_layout`: all defaults.
- `ogmd_vpad_encode` / `ogmd_vpad_restore`: Android-compatible layout string
  syntax `1;x,y,size,hidden;...` (12 fields; `-1,-1` = default).  Invalid
  strings, extra fields, out-of-range sizes/positions or hidden flags are
  rejected and reset to defaults, exactly like Android's `restore` catch.

The overlay stores the string in `NSUserDefaults` under
`moon_touch_guide_v1.pad_layout` (no new files); `commonInit` restores it and
`ogmd_vpad_layout` applies geometry later.  The editor is reached from the
wheel's `按鍵佈局` wing (index 10): it is a modal overlay mode
(`OGMDRoutePadEditor`) that dims the game and draws the real pad through the
normal `drawVpadControl` (now applying per-control scale and skipping hidden
controls; scale is also applied for normal play).  Top bar: selector cycles
all 12 controls (including hidden ones), `−` / percentage (reset 100%) / `＋`,
`隐藏`/`显示`.  Bottom bar: `取消` restores the saved copy, `恢复默认` clears
the working layout, `保存布局` persists it.  Dragging uses `ogmd_vpad_hit` +
`ogmd_vpad_place`.  Opening the editor cancels tactical input, blocks the
gamepad/picker bridge, suppresses map direct touch; closing restores the
previous virtual-pad enabled flag and input state.  If the game save picker
opens while the editor is active it closes the editor without saving.

### Offline seven-chapter manual

`Core/ogmd_manual.h/.c` compiles the Chinese manual into the binary (no
network, no resource file): `ogmd_manual_chapter(i)` returns one of seven
chapters, each an alternating heading/body UTF-8 pair list.  The iOS-specific
content covers: 触摸操作, 指令轮盘, 虚拟按键与手柄, 存档与读档, 画面与帧率,
后台与恢复, 常见问题.  It describes the actual iOS controls (normalized map
direct tap with auto-Circle, double tap, 500 ms hold fast-forward, two-finger
gestures, editable virtual pad, GameController, wheel FPS cap 30/60, display
scale, save picker); it contains no Android-only steps, launcher, APK/Download
or diagnostics, and no internal addresses.

`UI/OGMDTouchManualView.h/.m` is an opaque UIKit subview above the overlay:
header `操作指南` + chapter title + `关闭`; seven chapter buttons in a left
column; a `UIScrollView` with attributed headings (gold) and body (light
blue) built from the C table; chapter selection resets the scroll to top.
It autoresizes with the overlay and is opened from wheel wing index 11
(`操作指南`): the wheel closes, tactical/direct input is cancelled and
suppressed, gamepad bridge input is held; closing removes the subview and
restores normal touch.  The game keeps running while it is open; only
gameplay input is paused (same as the save picker).

The wheel now has **12** wings / `OGMD_WHEEL_MAX_SCROLL 7.0`:
0 speed, 1 skip, 2 command, 3 details, 4 cycle unit, 5 auto-skip, 6 display
scale, 7 FPS cap (iOS-only), 8 workshop, 9 virtual pad, 10 pad layout,
11 manual.  Labels and `drawWingSymbol` icons were added for 10/11.

### Tests

Host (Windows C11, `iOS-touch\TouchLayer\Tests\run_host_tests.ps1`; runner
compiles the new `ogmd_manual.c`): **5206 checks, 0 failures** (W3284 4327 +
879 new).  New sections: `virtual-pad/editable-layout` (default encode/restore,
move+hit, layout survives relayout, 0.6/1.6 clamps, hide/show hit, full
round-trip, small buffer, invalid-string rejection, reset), and
`manual/seven-chapters-offline` (exactly 7 chapters, alternating heading/body,
size limits, all chapters contain the expected iOS topics, forbidden
Android/launcher/network strings absent, full text >3000 bytes); wheel tests
updated for 12 wings / scroll 7 and both new wings; and
`touch-target/w3301-action-popup` + `touch-target/w3301-action-layouts`
(Android 1.9 01b512b support/counter rows, hidden-boundary BLOCK, footer,
ambiguous-pulse retry, ported from TouchTargetTest).  Existing gesture,
touch-target, direct-touch (W3256/W3260/W3272/W3284), save, vpad and state
diff tests all remain green.

Real iPhoneOS 27.1 SDK / clang 23.1.4 (`-target arm64-apple-ios27.0 -O2`,
worktree sources): **compiled=7 fails=0 warnings=0** - direct touch, map grid,
manual, virtual pad, iOS input, overlay, manual view.  Object hashes are in
`_i1_selftest\w3301_touch_manual\sdk_compile.log`.

Not yet run on a device: the new overlay editor/manual views and persistence
were compile-checked against the real SDK and their C logic is host-tested,
but touch ergonomics/visual acceptance (tap targets in landscape, manual
scrolling, iPhone notch margins) need a real-device pass.
## Scenario-save funds modifier (W3300)

Open the command wheel, choose `整備操作`, then tap the `资金修改器` chip
above the dock.  The panel lists the complete CUSA04712 scenario saves under
`PS4_SAVEDATA_DIR`, else `PS4RECOMP_DATA_DIR/saves`, else
`<Documents>/PS4Recomp/saves` (W3303 adds the last fallback through
`ogmd_funds_saves_root`) with their current funds.
Pick a slot, enter `0`..`99999999`, confirm, then return to the game and load
that slot from LOAD.  The modifier writes files; it does not change the value
already held in the running game.

The edit matches Android 1.9 `SaveFunds.java`: `SYSDATA.SAV` must be 26164
bytes with magic `0x40900000`, equal big-endian funds ints at 640 and 644,
and the eight-field CUSA04712 `sce_sys/param.sfo` must validate, with the
same `資金：N` text in `param.sfo` and `param.bin`.  It updates the two
ints and both DETAIL copies.  Before writing, the three changed files are
saved as a one-level backup under the user directory's
`.moon-funds-backup/<slot>/`; the amount prompt can later restore only the
funds fields from that backup (W3310) while keeping newer progress.

Host tests: `go test ./pkg/hosttest -run TestSaveFunds`.  They cover a valid
1234->99,999,999 write, shorter replacement, wrong expected amount, unchanged
amount, out-of-range/negative values, bad magic/equal-field mismatch, bad
detail text (missing/duplicated/9-digit), slot-name validation, null
arguments, an unwritable slot and backup/restore.

## W3303 - r021 integration of W3301 + W3300

The integration branch `w3303-r021-integration` merges W3300 onto W3301.
The only textual conflict was this README (both added a section at the same
place); both sections are kept.  `OGMDTouchOverlayView.m` auto-merged: W3300
adds the funds chip (`fundsChipRect`, dock hit index 7, `workshopFireCell:7`
-> `OGMDFundsUI presentFromView:`) and W3301 keeps the 12-wing wheel, text
pad editor, offline manual, editable virtual pad and all existing gesture
code.  `pkg/cli/ios_test.go` auto-merged with both sets of iOS source entries.

Integration changes on top of the two branches:

- The funds UI (`OGMDFundsUI.m/.h` plus the overlay chip label) is now natural
  Simplified Chinese, matching the user's zh-Hans-CN environment and the
  W3301 manual/editor strings: e.g. `资金修改器`, `备份并修改资金？`,
  and the W3303-era restore label (renamed to `恢复备份资金` by W3310).  At
  W3303 no function or workflow changed; only display strings.
- `ogmd_funds_saves_root(savedata_dir, data_dir, documents_dir, ...)` is a new
  pure C helper in `ogmd_save_funds.c/.h`; the UI calls it after reading
  `PS4_SAVEDATA_DIR` and `PS4RECOMP_DATA_DIR` and the app's Documents path.
  Priority: explicit `PS4_SAVEDATA_DIR` -> `PS4RECOMP_DATA_DIR/saves` ->
  `<Documents>/PS4Recomp/saves`.  This is the same directory the iOS runtime
  uses (`Documents/PS4Recomp/saves/<title> [CUSA04712]/user_10000000/...`),
  so a Home-screen launch with no environment variables still finds saves.
  The Go save-funds fixture asserts all three branches plus empty/short/null
  buffers.
- The W3301 manual's chapter 4 (`存档与读档`) gains two paragraphs for the
  funds modifier: entry `轮盘 → 整備操作 → 资金修改器`, only validated
  scenario saves (`SAVEDATA-OMI-SCN` + 14 digits), 0..99999999, backup first,
  fail-closed on backup/change/format errors, LOAD after editing, and the
  restore entry.  The manual remains seven chapters and still contains no
  Android-only or internal-address content.

Integration verification: full external host suite **5222 checks, 0 failures**
(W3301 5206 + manual/funds assertions); `go test ./pkg/hosttest -run
'^TestSaveFunds$'` PASS including the new root-resolver cases; targeted
`pkg/cli` source-selection tests PASS; `go build ./...` and `go vet ./...`
exit 0; iPhoneOS 27.1 SDK compile of every changed unit is in the W3303
report/evidence.  The normalized map files (`ogmd_direct_touch.*`,
`ogmd_map_grid.*`, `ogmd_touch_target.*`) remain byte-identical to
`06c21c0`.

## W3310 - acceptance blockers (UI presenter, funds-only restore)

W3304's independent review found two blockers in the W3303 candidate: the
alert helper could present a new alert on an old controller that was still
dismissing, and "restore backup" overwrote the whole SYSDATA.SAV/PSF snapshot
instead of only restoring funds.  Both are fixed on the W3303 integration
branch without touching the normalized-input core or the touch gestures.

### Serialized funds UI

- `OGMDFundsPresenter` in `UI/OGMDFundsUI.m` owns one weak root controller,
  one queue (bounded at 16), `currentAlert`, and a main-thread-only state
  machine.  The root is always `host.window.rootViewController`; the code no
  longer descends through `presentedViewController` to present on a
  dismissing alert.
- Every `UIAlertAction` goes through `-finishAlert:continuation:`.  The action
  marks the state DISMISSING, waits (waking every 20 ms) until the shared root
  reports `presentedViewController == nil`, then runs the next step on the
  main thread.  Nothing is presented on a fixed 0.15 s guess.  Presentation at
  flow start also refuses if any controller is already presented; it never
  stacks the sheet on top of another controller.
- A root change (scene switch) or presentation failure aborts the flow,
  clears the queue, bumps a generation, and invalidates every pending
  continuation.  Stale action blocks are ignored because they no longer match
  `currentAlert`; duplicate selections are rejected by the state phase.
  Flow steps run synchronously in the post-dismissal continuation, so a
  second tap cannot open another flow between an edit and its result alert.
- The pure policy lives in `ogmd_funds_ui_state_*` (`Core/ogmd_save_funds.c`,
  declared in `ogmd_save_funds.h`) and is covered by
  `funds/ui-presentation-state` in the external host suite: queue ordering,
  16-item bound, duplicate begin-dismiss, enqueue during dismissal, root
  changes/generation, abort and detach.
- Not verified here: UIKit on a real device (ActionSheet on iPhone landscape,
  number pad, sheet/alert transitions, scene switching) still needs r021
  device acceptance.  No private UIKit API is used.

### Funds-only restore (not a snapshot rollback)

- `ogmd_funds_restore()` now loads and validates the backup and the current
  slot, starts from the **current** bytes, and calls the same `apply_funds()`
  helper as the editor.  That changes only SYSDATA offsets 640/644 and the two
  DETAIL copies (plus the SFO DETAIL length).  Progress written after the
  edit is kept.  If current funds already equal the backup value, it returns
  `OGMD_FUNDS_OK` without writing.
- The UI no longer says "restore SYSDATA/PSF snapshot".  Buttons are
  `恢复备份资金`; the confirmation says only the funds fields and both PSF
  displays are restored and newer progress stays.  Manual chapter 4 was
  updated to the same wording (`恢复备份资金`).
- A valid backup whose funds fields are used as the target is still fully
  validated by `load_slot` (format, slot name, PSF, 0..99999999, DETAIL
  consistency) before any write.  A corrupt or missing backup never changes
  the current slot.

### Transaction and backup hardening

- `begin_backup()` stages the three files and the two 1-byte markers under
  `.moon-funds-backup/.staging/<slot>/`, reads all three back byte-for-byte,
  and runs the normal slot loader before touching the published backup.
  Only then is the old current backup moved to `.previous/<slot>/` and the
  verified stage renamed to `<slot>/`.  A failed stage/verification leaves
  both the original save and the old backup untouched.
- `finalize_backup()` removes `.previous` only after the edit itself was
  written and re-read.  If the edit fails and rollback succeeds,
  `abort_backup()` removes the aborted pre-edit copy and puts the prior backup
  back.  If rollback itself fails, the verified pre-edit snapshot remains as
  `<slot>/` and `.previous` remains as a fallback; the operation returns
  `OGMD_FUNDS_ERR_IO`, never success.  `load_backup()` validates `<slot>/`
  first and falls back to `.previous/<slot>/` when an interrupted rotation
  left the current path missing.
- Every original write is compared byte-for-byte with the intended buffer and
  re-read through `load_slot`; failures roll back all three files.  Restore
  has the same read-back and rollback path.  Rollback results are checked
  before choosing the backup abort/retain branch (no ignored rollback).
- Host-only `OGMD_FUNDS_TEST_FAILPOINTS` (compiled only by the Go fixture)
  injects deterministic failures after the first rename at backup, edit and
  restore stages, plus before backup verification and before rollback
  writes.  Production and iOS SDK objects do not define the macro.
- Remaining risk: the atomic flag only serializes this module, not the game's
  own save writes.  Do not edit while the game is writing/loading the slot;
  the UI error text asks the user to return to the game and verify.  A
  two-fault scenario (write fails and rollback also fails) can leave a mixed
  save; it returns an error and keeps the pre-edit backup for recovery.

### Verification (W3310)

- Full external host suite (including the new
  `funds/ui-presentation-state` section): **5282 checks, 0 failures**
  (`_i1_selftest\w3310_fix\host_run.txt`).
- Expanded `TestSaveFunds` fixture: **PASS**, now covering funds-only restore
  preserving a newer title/DETAIL/SYSDATA byte, idempotent restore, backup
  rotation recovery from `.previous`, failed backup before/after verification
  leaving the original and old backup unchanged, staging obstruction,
  edit/restore partial-write rollback, two-fault IO paths, and corrupt backup
  rejection (`_i1_selftest\w3310_fix\go_savefunds.txt`).
- Real iPhoneOS 27.1 SDK / clang 23.1.4 compile of the changed units:
  **compiled=3 fails=0 warnings=0** (funds C, manual C, funds UI).
- Go `build ./...`/`vet ./...`, the targeted `TestSaveFunds`, CLI
  source-selection tests and `gofmt` checks are recorded in the W3310 report
  and evidence directory.
