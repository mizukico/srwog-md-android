// SPDX-License-Identifier: GPL-2.0-or-later
//
// First-launch GameData.zip extraction for iOS.
//
// The iOS build does not put the 7.35 GB app0 data in the app bundle. The user drops
// GameData.zip into Documents/ or Documents/app0/; when the expected app0 files are missing,
// the boot gate in ps4_ios_app.m calls these functions on a background queue. The archive is
// a stored (method 0) Zip64 file: every app0/ entry is copied to Documents/app0/<path>, checked
// for uncompressed size + CRC32, and only then the zip is removed by the caller.

#ifndef PS4_IOS_GAMEDATA_UNPACK_H
#define PS4_IOS_GAMEDATA_UNPACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS4_IOS_GAMEDATA_FILE_COUNT 17

// Free space required beyond the extracted bytes (the device also needs room for saves).
#ifndef PS4_IOS_UNPACK_SPACE_MARGIN
#define PS4_IOS_UNPACK_SPACE_MARGIN (1024ULL * 1024 * 1024) // 1 GiB
#endif

#if defined(_WIN32) && defined(PS4_IOS_UNPACK_TEST_DLL)
#define PS4_IOS_UNPACK_API __declspec(dllexport)
#else
#define PS4_IOS_UNPACK_API
#endif

// relative_path is relative to Documents/app0 (without the zip's "app0/" prefix).
typedef struct {
    const char *relative_path;
    uint64_t size;
} Ps4IosGameDataFile;

// The 17 files of GameData.zip/app0, with their uncompressed sizes (CUSA04712 01.01).
PS4_IOS_UNPACK_API extern const Ps4IosGameDataFile
    ps4_ios_gamedata_files[PS4_IOS_GAMEDATA_FILE_COUNT];

// Checks app0_dir against the global table (exists, regular file, exact size).
// Returns 0 if complete, 1 otherwise; *present / *missing may be NULL.
PS4_IOS_UNPACK_API int ps4_ios_gamedata_check(const char *app0_dir, int *present, int *missing);

// Same check for a caller-supplied file table (used by the host unit test).
PS4_IOS_UNPACK_API int ps4_ios_gamedata_check_files(const char *app0_dir,
                                                     const Ps4IosGameDataFile *files, int file_count,
                                                     int *present, int *missing);

// Validates the zip's central directory (Zip64 end records + 0x0001 extra fields) against
// `files`: all expected app0/ entries must be present exactly once, stored (method 0),
// unencrypted, with matching uncompressed/compressed sizes; unknown app0/ entries, traversal
// names, multi-disk archives and unresolved Zip64 sentinels are rejected. detail gets a
// human-readable reason on failure. Returns 1 valid, 0 invalid.
PS4_IOS_UNPACK_API int ps4_ios_gamedata_zip_validate(const char *zip_path,
                                                      const Ps4IosGameDataFile *files, int file_count,
                                                      char *detail, size_t detail_cap);

// Called from the unpack worker thread. done_bytes/total_bytes are cumulative across all
// entries; entries_done counts fully verified files. Do not block here; the app dispatches UI
// updates to the main queue.
typedef void (*ps4_ios_gamedata_progress_fn)(void *ctx, uint64_t done_bytes, uint64_t total_bytes,
                                              int entries_done, int entry_count);

// Extracts all expected files from zip_path into app0_dir. Stored entries only, 4 MiB streaming
// buffer, per-file CRC32 (zlib crc32), temp file + rename, fsync before rename. Requires free
// space >= sum(size) + PS4_IOS_UNPACK_SPACE_MARGIN bytes on app0_dir's filesystem.
// On failure the current .part file is removed and the zip is untouched; already verified
// final files (if any from this attempt) stay valid for the next launch's check.
// Returns 1 on success, 0 on failure (detail filled).
PS4_IOS_UNPACK_API int ps4_ios_gamedata_unpack_zip(const char *zip_path, const char *app0_dir,
                                                    const Ps4IosGameDataFile *files, int file_count,
                                                    ps4_ios_gamedata_progress_fn progress,
                                                    void *progress_ctx,
                                                    char *detail, size_t detail_cap);

#ifdef __cplusplus
}
#endif

#endif
