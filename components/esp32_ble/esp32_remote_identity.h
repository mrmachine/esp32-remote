#pragma once

#include "esphome/core/preferences.h"
#include <cstdint>
#include <cstring>

namespace esphome::esp32_remote_identity {

static constexpr uint32_t TARGET_NAME_PREF_KEY = 0x58474E31;
static constexpr uint8_t TARGET_NAME_PREF_MAGIC = 0x4E;

// Keep this layout compatible with the target transport's saved name record.
// Its address is useful even when the peer does not supply a device name.
struct SavedTargetName {
  uint8_t magic;
  uint8_t address[6];
  uint8_t length;
  char name[64];
};

inline bool load_target_address(uint8_t address[6]) {
  SavedTargetName saved{};
  auto preference = global_preferences->make_preference<SavedTargetName>(TARGET_NAME_PREF_KEY, true);
  static constexpr uint8_t EMPTY_ADDRESS[6]{};
  if (!preference.load(&saved) || saved.magic != TARGET_NAME_PREF_MAGIC ||
      saved.length > sizeof(saved.name) ||
      std::memcmp(saved.address, EMPTY_ADDRESS, sizeof(saved.address)) == 0)
    return false;
  std::memcpy(address, saved.address, sizeof(saved.address));
  return true;
}

}  // namespace esphome::esp32_remote_identity
