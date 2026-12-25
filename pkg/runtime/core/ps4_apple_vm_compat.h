// SPDX-License-Identifier: GPL-2.0-or-later
//
// Mach VM helpers for Apple targets.
//
// macOS exposes mach_vm_read_overwrite / mach_vm_region in <mach/mach_vm.h>. The iPhoneOS SDK
// ships that header as an unconditional #error ("mach_vm.h unsupported"), but the same 64-bit
// MIG calls exist in <mach/vm_map.h> as vm_read_overwrite / vm_region_64. On arm64 iOS
// vm_address_t and vm_size_t are uintptr_t (64-bit), so the vm_* calls cover the full address
// space. This header keeps the mach_vm_* names the runtime uses: on macOS it only includes
// <mach/mach_vm.h>; on iOS it provides thin static inline wrappers around the vm_* calls.

#ifndef PS4_APPLE_VM_COMPAT_H
#define PS4_APPLE_VM_COMPAT_H

#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach/mach.h>
#if TARGET_OS_OSX
#include <mach/mach_vm.h>
#else
#include <mach/vm_map.h>
#include <mach/vm_region.h>

static inline kern_return_t ps4_apple_vm_read_overwrite(mach_port_t task, mach_vm_address_t address,
                                                         mach_vm_size_t size, mach_vm_address_t data,
                                                         mach_vm_size_t *outsize) {
    vm_size_t got = 0;
    kern_return_t kr = vm_read_overwrite(task, (vm_address_t)address, (vm_size_t)size,
                                        (vm_address_t)data, &got);
    if (outsize) *outsize = (mach_vm_size_t)got;
    return kr;
}

static inline kern_return_t ps4_apple_vm_region(mach_port_t task, mach_vm_address_t *address,
                                               mach_vm_size_t *size, vm_region_flavor_t flavor,
                                               vm_region_info_t info, mach_msg_type_number_t *count,
                                               mach_port_t *object_name) {
    vm_address_t addr = (vm_address_t)*address;
    vm_size_t sz = (vm_size_t)*size;
    kern_return_t kr = vm_region_64(task, &addr, &sz, flavor, info, count, object_name);
    *address = (mach_vm_address_t)addr;
    *size = (mach_vm_size_t)sz;
    return kr;
}

#define mach_vm_read_overwrite ps4_apple_vm_read_overwrite
#define mach_vm_region ps4_apple_vm_region
#endif
#endif
#endif
