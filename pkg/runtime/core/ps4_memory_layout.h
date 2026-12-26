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
// iOS apps get a much smaller user VA than a desktop macOS process: without the extended-
// virtual-addressing entitlement an iOS 27 process has only about 7.375 GiB usable above the
// shared region [0x180000000, 0x280000000), so a single 8 GiB mmap fails with ENOMEM. The iOS
// default is therefore 7 GiB and recomp_init_runtime tries a descending list from there down
// to 4.5 GiB (see the iOS mmap chain). The PRTA aperture sits in the upper part of the chosen
// arena; at runtime its size is arena - PS4_GUEST_PRTA_BASE (and a 8 GiB Android arena still
// yields the old 4 GiB aperture).
// Guest code sees whatever address the HLE returns; the only requirement is that every guest
// address stays inside the chosen arena.

#if defined(__ANDROID__)
#define PS4_GUEST_ARENA_SIZE (8ULL * 1024 * 1024 * 1024) // 8 GiB, the PS4's GDDR5 size
#define PS4_GUEST_PRTA_BASE 0x100000000ULL               // 4 GiB
#define PS4_GUEST_PRTA_SIZE 0x100000000ULL               // 4 GiB, ends at 8 GiB
#elif defined(__APPLE__) && TARGET_OS_IPHONE
#define PS4_GUEST_ARENA_SIZE (7ULL * 1024 * 1024 * 1024) // iOS 27 default, before the fallback chain
#define PS4_GUEST_PRTA_BASE 0x100000000ULL               // 4 GiB
#define PS4_GUEST_PRTA_SIZE (PS4_GUEST_ARENA_SIZE - PS4_GUEST_PRTA_BASE) // 3 GiB at the default
#else
#define PS4_GUEST_ARENA_SIZE 0x20000000000ULL // 2 TB virtual reservation
#define PS4_GUEST_PRTA_BASE 0x1000000000ULL   // 64 GiB
#define PS4_GUEST_PRTA_SIZE 0xec00000000ULL   // 944 GiB, ends at 0x8600000000
#endif

#endif
