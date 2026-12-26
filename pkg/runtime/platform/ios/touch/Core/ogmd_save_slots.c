// SPDX-License-Identifier: GPL-2.0-or-later
#include "ogmd_save_slots.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

// ---------------------------------------------------------------------------
// Small text helpers (UTF-8 literal handling; replacements operate on ASCII
// delimiters only, so multi-byte sequences pass through untouched).
// ---------------------------------------------------------------------------

static bool is_ascii_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static void copy_bounded(char *out, size_t out_size, const char *src) {
    if (out_size == 0) return;
    if (!src) {
        out[0] = 0;
        return;
    }
    size_t i = 0;
    for (; src[i] && i + 1 < out_size; ++i) out[i] = src[i];
    out[i] = 0;
}

// Android: title.replaceAll("\\s+", " ").  Unlike trim(), a leading or
// trailing whitespace run is replaced by one space and kept.
static void normalize_title(char *out, size_t out_size, const char *src) {
    if (out_size == 0) return;
    size_t n = 0;
    bool in_space = false;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p; ++p) {
            if (is_ascii_space(*p)) {
                if (in_space) continue;
                in_space = true;
                if (n + 1 >= out_size) break;
                out[n++] = ' ';
                continue;
            }
            in_space = false;
            if (n + 1 >= out_size) break;
            out[n++] = (char)*p;
        }
    }
    out[n] = 0;
}

// Replace Java regex \R (CRLF | CR | LF | VT | FF | NEL | LS | PS) with '\n' so
// the detail can be split without allocating.
static size_t normalize_line_breaks(char *out, size_t out_size, const char *src) {
    if (out_size == 0) return 0;
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)src;
    if (p) {
        while (*p && n + 1 < out_size) {
            bool br = false;
            size_t skip = 0;
            if (*p == '\r') {
                br = true;
                skip = (p[1] == '\n') ? 2 : 1;
            } else if (*p == '\n' || *p == '\v' || *p == '\f') {
                br = true;
                skip = 1;
            } else if (p[0] == 0xC2 && p[1] == 0x85) { // NEL U+0085
                br = true;
                skip = 2;
            } else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
                br = true;
                skip = 3; // LS U+2028 / PS U+2029
            }
            if (br) {
                out[n++] = '\n';
                p += skip;
            } else {
                out[n++] = (char)*p++;
            }
        }
    }
    out[n] = 0;
    return n;
}

static size_t remove_bullets_and_trim(const char *src, size_t len, char *out, size_t out_size) {
    // Strip U+25CF (E2 97 8F) everywhere, then Java String.trim() (<= U+0020).
    char tmp[OGMD_SAVE_DETAIL_MAX * 2];
    size_t n = 0;
    for (size_t i = 0; i < len && n + 1 < sizeof(tmp);) {
        if ((unsigned char)src[i] == 0xE2 && i + 2 < len && (unsigned char)src[i + 1] == 0x97 &&
            (unsigned char)src[i + 2] == 0x8F) {
            i += 3;
            continue;
        }
        tmp[n++] = src[i++];
    }
    tmp[n] = 0;
    size_t b = 0, e = n;
    while (b < e && (unsigned char)tmp[b] <= 0x20) b++;
    while (e > b && (unsigned char)tmp[e - 1] <= 0x20) e--;
    size_t m = 0;
    for (; b < e && m + 1 < out_size; ++b) out[m++] = tmp[b];
    out[m] = 0;
    return m;
}

// Android Slot: first four lines of detail, bullets removed and trimmed,
// joined with five spaces.  Fresh rows use the fixed description.
static void build_details(char *out, size_t out_size, const char *detail) {
    if (out_size == 0) return;
    out[0] = 0;
    char norm[OGMD_SAVE_DETAIL_MAX * 2];
    const size_t n = normalize_line_breaks(norm, sizeof(norm), detail ? detail : "");
    size_t pos = 0, written = 0;
    for (int field = 0; field < 4; ++field) {
        size_t start = pos;
        while (pos < n && norm[pos] != '\n') pos++;
        const size_t len = pos - start;
        char clean[OGMD_SAVE_DETAIL_MAX];
        remove_bullets_and_trim(norm + start, len, clean, sizeof(clean));
        if (field != 0 && written + 5 < out_size) {
            memcpy(out + written, "     ", 5);
            written += 5;
        }
        size_t c = strlen(clean);
        if (written + c >= out_size) c = out_size - written - 1;
        memcpy(out + written, clean, c);
        written += c;
        out[written] = 0;
        if (pos >= n) {
            // Empty detail has one field; other input without trailing break:
            // stop once every line was consumed.
            if (field == 0 && n == 0) break;
            break;
        }
        pos++; // skip '\n'
        if (pos >= n) break; // trailing break does not create a fifth empty field
    }
    out[written] = 0;
}

// ---------------------------------------------------------------------------
// Snapshot and sorting
// ---------------------------------------------------------------------------

static bool slot_before(const OgmdSaveSlot *a, const OgmdSaveSlot *b) {
    if (a->fresh != b->fresh) return a->fresh;
    if (a->fresh) return false; // stable among fresh rows
    return a->time > b->time;   // newest first
}

int ogmd_save_snapshot_build(OgmdSaveSnapshot *out, bool saving, uint8_t focus,
                             const OgmdSaveRow *rows, int raw_count) {
    memset(out, 0, sizeof(*out));
    out->saving = saving;
    out->focus = focus;
    if (!rows || raw_count <= 0) return 0;
    if (raw_count > OGMD_SAVE_MAX_SLOTS) raw_count = OGMD_SAVE_MAX_SLOTS;
    int count = 0;
    for (int i = 0; i < raw_count; ++i) {
        OgmdSaveSlot s;
        memset(&s, 0, sizeof(s));
        s.index = i;
        if (!rows[i].has_time) {
            s.fresh = true;
            s.time = 0;
            copy_bounded(s.title, sizeof(s.title), "新建存档");
            copy_bounded(s.details, sizeof(s.details), "保留现有记录");
        } else {
            s.fresh = false;
            s.time = rows[i].time;
            normalize_title(s.title, sizeof(s.title), rows[i].title ? rows[i].title : "");
            build_details(s.details, sizeof(s.details), rows[i].detail);
        }
        // Stable insertion sort: at most 64 entries, avoids qsort stability worries.
        int j = count;
        while (j > 0 && slot_before(&s, &out->slots[j - 1])) {
            out->slots[j] = out->slots[j - 1];
            --j;
        }
        out->slots[j] = s;
        ++count;
    }
    out->count = count;
    return count;
}

void ogmd_save_format_time(int64_t time, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (time <= 0) return;
    const time_t t = (time_t)time;
    struct tm tm_value;
    memset(&tm_value, 0, sizeof(tm_value));
#if defined(_WIN32)
    if (localtime_s(&tm_value, &t) != 0) return;
#else
    if (!localtime_r(&t, &tm_value)) return;
#endif
    const int n = snprintf(out, out_size, "%04d-%02d-%02d  %02d:%02d:%02d",
                           tm_value.tm_year + 1900, tm_value.tm_mon + 1, tm_value.tm_mday,
                           tm_value.tm_hour, tm_value.tm_min, tm_value.tm_sec);
    if (n <= 0 || (size_t)n >= out_size) out[0] = 0;
}

// ---------------------------------------------------------------------------
// Confirmation state machine (SavePicker.java lines 161-322)
// ---------------------------------------------------------------------------

void ogmd_save_model_begin(OgmdSavePickerModel *m, const OgmdSaveSnapshot *snapshot) {
    memset(m, 0, sizeof(*m));
    m->snapshot = *snapshot;
    m->active = true;
    m->selected = 0;
    m->confirming = false;
    m->overwrite = false;
    if (!m->snapshot.saving) {
        for (int i = 0; i < m->snapshot.count; ++i) {
            if (m->snapshot.slots[i].index == (int)m->snapshot.focus) m->selected = i;
        }
    }
}

void ogmd_save_model_close(OgmdSavePickerModel *m) {
    m->active = false;
    m->confirming = false;
    m->overwrite = false;
    m->selected = 0;
}

bool ogmd_save_choice_allowed(const OgmdSaveSnapshot *snapshot, int native_index, bool confirmed) {
    for (int i = 0; i < snapshot->count; ++i) {
        const OgmdSaveSlot *slot = &snapshot->slots[i];
        if (slot->index != native_index) continue;
        if (snapshot->saving) return slot->fresh || confirmed;
        return !slot->fresh;
    }
    return false;
}

int ogmd_save_model_activate(OgmdSavePickerModel *m, bool tapped_button) {
    if (!m->active) return OGMD_SAVE_ACTION_NONE;
    if (m->snapshot.count == 0 || (m->confirming && !m->overwrite && !tapped_button))
        return ogmd_save_model_back(m);
    const OgmdSaveSlot *slot = &m->snapshot.slots[m->selected];
    if (m->snapshot.saving && !slot->fresh && !m->confirming) {
        m->confirming = true;
        m->overwrite = false;
        return OGMD_SAVE_ACTION_REFRESH;
    }
    return OGMD_SAVE_ACTION_CHOOSE;
}

int ogmd_save_model_back(OgmdSavePickerModel *m) {
    if (!m->active) return OGMD_SAVE_ACTION_NONE;
    if (m->confirming) {
        m->confirming = false;
        m->overwrite = false;
        return OGMD_SAVE_ACTION_REFRESH;
    }
    return OGMD_SAVE_ACTION_CANCEL;
}

int ogmd_save_model_tap_slot(OgmdSavePickerModel *m, int i) {
    if (!m->active || m->confirming || i < 0 || i >= m->snapshot.count)
        return OGMD_SAVE_ACTION_NONE;
    if (m->selected == i) return ogmd_save_model_activate(m, false);
    m->selected = i;
    return OGMD_SAVE_ACTION_SELECTED;
}

void ogmd_save_model_move(OgmdSavePickerModel *m, int delta) {
    if (!m->active) return;
    if (m->confirming) {
        m->overwrite = delta > 0;
    } else if (m->snapshot.count > 0) {
        int next = m->selected + delta;
        if (next < 0) next = 0;
        if (next >= m->snapshot.count) next = m->snapshot.count - 1;
        m->selected = next;
    }
}

const char *ogmd_save_model_heading(const OgmdSavePickerModel *m) {
    if (m->confirming) return "覆盖存档";
    return m->snapshot.saving ? "保存游戏" : "读取存档";
}

void ogmd_save_model_counter(const OgmdSavePickerModel *m, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (m->confirming) return;
    int count = m->snapshot.count;
    if (count > 0 && m->snapshot.slots[0].fresh) count--;
    snprintf(out, out_size, "%d 条存档", count);
}

void ogmd_save_model_accept_label(const OgmdSavePickerModel *m, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (m->snapshot.count == 0) return; // accept button hidden
    const char *label;
    if (!m->snapshot.saving) label = "读取";
    else if (m->confirming) label = "确认覆盖";
    else if (m->snapshot.slots[m->selected].fresh) label = "新建存档";
    else label = "覆盖…";
    copy_bounded(out, out_size, label);
}

const char *ogmd_save_model_cancel_label(const OgmdSavePickerModel *m) {
    return m->confirming ? "取消" : "返回";
}

void ogmd_save_model_warning(const OgmdSavePickerModel *m, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (m->confirming) {
        const OgmdSaveSlot *slot = &m->snapshot.slots[m->selected];
        char stamp[40];
        ogmd_save_format_time(slot->time, stamp, sizeof(stamp));
        snprintf(out, out_size, "%s     %s\n\n确定覆盖这条存档？原来的进度将无法恢复。", slot->title,
                 stamp);
    } else if (m->snapshot.count == 0) {
        copy_bounded(out, out_size, m->snapshot.saving ? "没有可用的保存位置" : "暂无可读取的存档");
    }
}
