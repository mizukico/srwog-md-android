// SPDX-License-Identifier: GPL-2.0-or-later
//
// Pure environment policy for the optional pass-lookahead encoder optimization.
// Kept separate from draw.mm so the default/opt-in/disable precedence can be host-tested.
#pragma once

namespace ps4gnm {

// W3117 mitigation: pass lookahead is disabled unless explicitly opted in.
//
//   PS4_GNM_PASS_LOOKAHEAD=1   enable pass lookahead for diagnostics (any non-empty value
//                              other than exactly "0" counts as true)
//   PS4_GNM_NO_PASS_LOOKAHEAD  disable; presence wins even when PASS_LOOKAHEAD is also set
//
// The 2605 A/B showed lookahead calls ~22-32/frame with hazard splits ~22/frame normally,
// versus calls=0 and hazard=0 with NO_PASS_LOOKAHEAD=1; the user reported reduced VFX block
// corruption in that run. The root cause is not proven, so this is a default mitigation, not
// a final rendering fix; PASS_LOOKAHEAD remains available for later diagnosis.
inline bool PassLookaheadEnabledByEnv(const char* opt_in, const char* opt_out) noexcept {
    if (opt_out != nullptr) return false;          // kill switch: any value, including "0"
    if (opt_in == nullptr || opt_in[0] == '\0') return false;
    return !(opt_in[0] == '0' && opt_in[1] == '\0'); // exactly "0" is off; e.g. "1" is on
}

} // namespace ps4gnm
