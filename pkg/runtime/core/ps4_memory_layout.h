#ifndef PS4_MEMORY_LAYOUT_H
#define PS4_MEMORY_LAYOUT_H

#include <stdint.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

// Guest virtual layout for the recompiled process.
//
// Desktop hosts reserve the full PS4 address space: user pools from 0x1000000000 and the
// PRT aperture over [0x1000000000, 0x8600000000), so one 2 TB contiguous arena covers every
// address the guest can name and keeps host pointers above the guest range.
//
// Android 4 KB-page arm64 kernels use a 39-bit user VA (512 GB), which cannot hold that arena.
// iOS apps also get a much smaller user VA than the desktop macOS process, and the first iOS
// target is validated with the same compact layout as Android. For both, the guest arena is
// the PS4's 8 GiB GDDR5 and the PRTA aperture is relocated into the upper half of it.
// Guest code sees whatever address the HLE returns; the only requirement is that every guest
// address stays inside the arena.

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define PS4_GUEST_ARENA_SIZE (8ULL * 1024 * 1024 * 1024) // 8 GiB, the PS4's GDDR5 size
#define PS4_GUEST_PRTA_BASE 0x100000000ULL               // 4 GiB
#define PS4_GUEST_PRTA_SIZE 0x100000000ULL               // 4 GiB, ends at 8 GiB
#else
#define PS4_GUEST_ARENA_SIZE 0x20000000000ULL // 2 TB virtual reservation
#define PS4_GUEST_PRTA_BASE 0x1000000000ULL   // 64 GiB
#define PS4_GUEST_PRTA_SIZE 0xec00000000ULL   // 944 GiB, ends at 0x8600000000
#endif

#endif
