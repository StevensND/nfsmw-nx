// Port 808 (tekken6-nx 24031519, 2026-11-27, xam_all_users_signed_in): which XAM user indices answer as the console's one
// signed-in profile. Index 0 always; 1-3 too when the key is on (any controller can start a game that watches the sign-in
// state of the user whose controller pressed START). Indices of 4 and up (and the invalid ones) never.
#pragma once

#include <cstdint>

namespace rex::system::xam {

constexpr uint32_t kMaxLocalUsers = 4;

constexpr bool IsSignedInUserIndex(uint32_t user_index, bool all_users_signed_in) {
  return user_index == 0 || (all_users_signed_in && user_index < kMaxLocalUsers);
}

// With the key on there are no guests: users 1-3 are user 0 (a guest's own XUID would be the same sign-in loop).
constexpr bool GuestsAllowed(bool all_users_signed_in) { return !all_users_signed_in; }

}  // namespace rex::system::xam
