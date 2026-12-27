#ifndef PS4_METAL_SCREEN_H
#define PS4_METAL_SCREEN_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int ps4_metal_screen_init(int width, int height, const char *title);
int ps4_metal_screen_present_frame(const void *pixels, size_t pitch, int width, int height);
// Present a BGRA8Unorm MTLTexture (id<MTLTexture> bridged to void*) whose GPU work has completed.
int ps4_metal_screen_present_texture(void *texture);
// GPU presentation goes through the presenter thread (see docs/present-pacing.md):
// 1. ps4_metal_screen_try_acquire_frame returns a present slot texture (id<MTLTexture>, BGRA8Unorm,
//    render target) of the given size to render the frame into, or NULL without waiting while
//    every slot is queued or being shown (back-pressure from the display).
// 2. ps4_metal_screen_encode_present queues `texture` for the presenter behind the work already
//    in `command_buffer` (id<MTLCommandBuffer>, not yet committed): the presenter's copy to the
//    window waits on the GPU for that work. No CPU wait. A texture that is not an acquired slot
//    is copied into a free slot in `command_buffer`, or dropped when none is free.
// 3. Held frames, when no slot is free: ps4_metal_screen_hold_texture returns a texture of the
//    given size (NULL if none is available), the renderer renders the frame into it and calls
//    ps4_metal_screen_queue_held with the (uncommitted) command buffer. The frame is handed to the
//    presenter, which presents it straight from that texture where it would take a slot;
//    `done(arg, shown)` then runs (on a Metal or dispatch thread) once its image is in the drawable
//    (shown = 1), or when it was dropped (shown = 0): at once after a 1 s timeout, else once the
//    renderer has written it (more frames held than ps4_metal_screen_set_hold_depth allows). While
//    any frame is held (ps4_metal_screen_frames_held), later frames must be held too (or dropped
//    with ps4_metal_screen_note_held_drop), to keep their order.
//    ps4_metal_screen_release_held: the renderer's GPU work was given up (watchdog); every held
//    frame's flip completes without waiting for it.
void *ps4_metal_screen_try_acquire_frame(int width, int height);
int ps4_metal_screen_encode_present(void *command_buffer, void *texture);
typedef void (*ps4_metal_screen_held_done_fn)(void *arg, int shown);
bool ps4_metal_screen_frames_held(void);
void *ps4_metal_screen_hold_texture(int width, int height);
int ps4_metal_screen_queue_held(void *command_buffer, void *texture, ps4_metal_screen_held_done_fn done, void *arg);
// The producer side of a present, split from the command buffer so any renderer backend encodes
// it (docs/present-pacing.md): ps4_metal_screen_present_begin takes a slot for `texture` (the
// texture itself when it is an acquired slot) and fills `op`; the renderer then encodes, behind
// the frame's work, the copy of `texture` into op->copy_dst when that is not NULL and a signal of
// op->event with op->value; ps4_metal_screen_present_commit queues the slot for the presenter.
// If the command buffer fails, ps4_metal_screen_present_failed raises the event so the presenter
// never waits for it forever. Returns 0 with op filled, 1 when the frame is not shown (no free
// slot: nothing to encode, no commit call), -1 on error.
// ps4_metal_screen_encode_present and ps4_metal_screen_queue_held are these on a Metal 3 command
// buffer.
typedef struct ps4_metal_screen_present_op {
    void *event;    // id<MTLSharedEvent>
    uint64_t value;
    void *copy_dst; // id<MTLTexture> or NULL
    int slot;
} ps4_metal_screen_present_op;
int ps4_metal_screen_present_begin(void *texture, ps4_metal_screen_present_op *op);
void ps4_metal_screen_present_commit(const ps4_metal_screen_present_op *op);
void ps4_metal_screen_present_failed(const ps4_metal_screen_present_op *op);
// The same for a held frame: fills op (copy_dst is always NULL: the frame was rendered into the
// held texture) and queues it with done/arg; -1 if `texture` is not a held texture being rendered.
int ps4_metal_screen_held_begin(void *texture, ps4_metal_screen_held_done_fn done, void *arg,
                                ps4_metal_screen_present_op *op);
void ps4_metal_screen_release_held(void);
// Hold depth from the buffer count of the flipped buffer's set (one sceVideoOutRegisterBuffers
// call; set by sceVideoOutSubmitFlip): min(3, buffers - 1), at least 1, so the guest cannot run
// further ahead of the display than the buffers it flips between allow.
void ps4_metal_screen_set_hold_depth(int display_buffers);
// A frame that had to be dropped because it could not be held behind held frames.
void ps4_metal_screen_note_held_drop(void);
// Statistics: the time a frame waited for a slot (0 when it got one at once); frames put on a
// drawable so far (by the presenter or the CPU present paths), and held frames dropped.
void ps4_metal_screen_note_backpressure(double wait_ms);
uint64_t ps4_metal_screen_presented_count(void);
// No frame is queued for the presenter or being presented (slot or held): every command buffer
// the presenter encoded has completed and given its drawable back.
bool ps4_metal_screen_presenter_idle(void);
// A frame flipped now would get a present slot at once (FIFO: the presenter holds a drawable it
// has not given to a frame yet, and a slot is free); false while the display is behind, i.e. the
// frame would be held. Only reads the state.
bool ps4_metal_screen_slot_ready(void);
uint64_t ps4_metal_screen_held_drop_count(void);
uint64_t ps4_metal_screen_held_count(void);
// Guest flip parameters for the vsync pacing mode: sceVideoOutSetFlipRate (0 = 60 Hz, 1 = 30 Hz,
// 2 = 20 Hz) and the flip mode of the last sceVideoOutSubmitFlip.
void ps4_metal_screen_set_guest_flip_rate(int flip_rate);
void ps4_metal_screen_set_guest_flip_mode(int flip_mode);
// Runtime frame-rate limit (W3203; replaces the old presentation-only cap): 0 = original /
// no override, 60 = force guest flip-rate override 0 (60 Hz), 30 = force override 1 (30 Hz).
// It changes the presenter's pacing of guest flips (the same atomic consumed by
// effective_guest_flip_rate); it never drops presented frames behind the game's back, never
// touches guest vblank timing, render content or resolution. Values take effect on the next
// pacing cycle without restart/reload.
//
// Startup loads NSUserDefaults "moon_present_limit_fps" once (0/30/60; missing/invalid maps
// to original and logs). A valid diagnostic PS4_GNM_FORCE_FLIP_RATE=0|1|2 overrides that
// persisted/default choice for this launch; it is not persisted. Any later setter call (the
// user wheel) supersedes the env/default override for the rest of the process and does not
// re-apply env. The legacy PS4_PRESENT_LIMIT / PS4_GNM_PRESENT_LIMIT env vars are retired and
// never affect pacing (a non-empty one only logs a warning). Invalid sets return -1 and keep
// the previous override. The getter returns the wheel state 0/30/60; diagnostic override 2
// (20 Hz) has no UI state and degrades to 0 ("original"), while pacing still uses 20 Hz until
// the user changes the wing. Safe from any thread.
//
// W3213 speed awareness: an active runtime limit is a wall-clock target. Under the guest-time
// warp ps4_vblank_speed() the presenter multiplies the guest vblank divider by speed, so 60,
// 30 and 20 remain the real wall rate at 1x/2x/3x (e.g. 30 at 2x -> 4 guest ticks = 33.3 ms
// wall). "Original" (no override) does not introduce a wall cap: the guest's own divider is
// kept and its wall rate naturally scales with speed. The vblank timeline itself is unchanged;
// speed changes and wheel changes are read on the next pacing decision.
int ps4_metal_screen_set_runtime_limit_fps(int fps);
int ps4_metal_screen_runtime_limit_fps(void);
// PS4_PRESENT_PACE (ps4_pace_spec in ps4_present_queue.h): what late frames are paced by.
// ps4_metal_screen_pace_word reads the title's step count for the flip being submitted
// (PS4_PACE_NO_WORD without "ticks:..." or when the address cannot be read); the renderer hands it
// on, with the flip's number, by ps4_metal_screen_next_frame before it takes the flip's slot or
// held texture.
#define PS4_PACE_NO_WORD UINT64_MAX
uint64_t ps4_metal_screen_pace_word(const uint8_t *guest_mem, uint64_t guest_size);
void ps4_metal_screen_next_frame(uint64_t seq, uint64_t pace_word);
void ps4_metal_screen_pump_events(void);
// Output gamma from sceVideoOutAdjustColor (1.0 = plain sRGB).
void ps4_metal_screen_set_gamma(float gamma);
// The renderer backend shown in the performance overlay ("Metal 3" / "Metal 4"). `label` must be a
// string with static storage; the renderer sets it once its backend has started. NULL = not shown.
void ps4_metal_screen_set_backend_label(const char *label);
const char *ps4_metal_screen_backend_label(void);
void *ps4_metal_screen_get_device(void);
// The presenter's slot and held textures, for the renderer's Metal 4 residency sets: created for
// each one made, released for each one replaced. Set once, before the first present.
void ps4_metal_screen_set_texture_hooks(void (*created)(void *ctx, void *tex), void (*released)(void *ctx, void *tex),
                                        void *ctx);
void *ps4_metal_screen_get_command_queue(void);
void *ps4_metal_screen_get_layer(void);
void *ps4_metal_screen_get_texture(void);
// The game window (NSWindow *), or NULL before the screen exists. Main thread only; does not
// create the screen.
void *ps4_metal_screen_get_window(void);
void ps4_metal_screen_destroy(void);
// Debug hooks for exit tests: same paths as the window close button and Cmd+Q.
void ps4_metal_screen_request_close(void);
void ps4_metal_screen_request_terminate(void);

// iOS display scale of the presented picture (ogmd_viewport.h values):
// 0 = Stretch, 1 = SmartStretch (at most 12% aspect distortion), 2 = Fit16x9.
// Android's default is Stretch; a guest frame that is not 16:9 (title/movie
// frames keeping their own raster aspect) is always fitted.  Hot: the next
// presented frame uses the new rectangle and publishes it for touch.
void ps4_metal_screen_set_display_scale(int mode);
int ps4_metal_screen_display_scale(void);

#ifdef __OBJC__
#include "ogmd_viewport.h"

typedef void (^Ps4MetalFrameSampleCompletion)(const uint8_t *rgba, int width, int height,
                                              OgmdPresentedViewport viewport,
                                              uint64_t viewport_revision);

// iOS only: on-demand sample of the picture the game last presented, for the
// touch pixel classifier.  W3102: 384x216 RGBA8, row-major, top-left first,
// the complete GAME PICTURE alone, mapped linearly once from the presented
// source frame onto the complete sample (no letterbox bars, no second resample).
// Output gamma applied, no HUD and no UIKit overlay.  viewport is the presented
// rectangle of the exact frame that was sampled (drawable pixels) and
// viewport_revision is the revision its geometry was/will be published with;
// the touch layer maps taps into the sample with that viewport.
// `completion` runs on the main thread exactly once per call, with a pointer
// valid only during the call; rgba is NULL when no frame could be sampled
// within the request's budget.  Nothing is sampled without a request and no
// bytes are written to disk.
void ps4_metal_screen_sample_frame(Ps4MetalFrameSampleCompletion completion);
#endif

#ifdef __cplusplus
}
#endif

#endif // PS4_METAL_SCREEN_H
