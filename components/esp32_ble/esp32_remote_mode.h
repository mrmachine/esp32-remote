#pragma once

#include <cstdint>
#include <nvs.h>
#include <esp_ota_ops.h>
#include "esphome/core/log.h"

namespace esphome::esp32_remote_mode {

enum class FirmwareMode : uint8_t { BRIDGE = 0, LEARNER = 1 };

static constexpr const char *NVS_NAMESPACE = "esp32_remote";
static constexpr const char *BLUETOOTH_RESET_KEY = "reset_bt";
static constexpr const char *BLUEDROID_NVS_NAMESPACE = "bt_config.conf";

// Only probe the installed bundle here. The runtime loader still validates its
// complete contents before applying it. Do not allocate a second full bundle
// during the Bluetooth components' boot-time mode selection.
inline bool has_saved_runtime_bundle_() {
  const char *names[] = {NVS_NAMESPACE, "esp32rc"};
  for (const char *name : names) {
    nvs_handle_t handle;
    const esp_err_t open_result = nvs_open(name, NVS_READONLY, &handle);
    if (open_result == ESP_ERR_NVS_NOT_FOUND)
      continue;
    if (open_result != ESP_OK)
      return false;
    size_t length = 0;
    const esp_err_t result = nvs_get_blob(handle, "runtime_cfg", nullptr, &length);
    nvs_close(handle);
    if (result == ESP_ERR_NVS_NOT_FOUND)
      continue;
    return result == ESP_OK && length >= 16 && length <= 24576;
  }
  return false;
}

inline bool disarm_configure_boot_() {
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  esp_err_t result = nvs_set_u8(handle, "fw_mode", static_cast<uint8_t>(FirmwareMode::BRIDGE));
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
  return result == ESP_OK;
}

inline FirmwareMode load_for_boot_() {
  const bool installed = has_saved_runtime_bundle_();
  const FirmwareMode fallback = installed ? FirmwareMode::BRIDGE : FirmwareMode::LEARNER;
  nvs_handle_t handle;
  const esp_err_t open_result = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (open_result != ESP_OK) {
    ESP_LOGW("esp32_remote.mode", "Opening saved mode failed: %s; using %s",
             esp_err_to_name(open_result), installed ? "Web Remote" : "Configure");
    return fallback;
  }
  uint8_t value = 0;
  const esp_err_t result = nvs_get_u8(handle, "fw_mode", &value);
  nvs_close(handle);
  if (result != ESP_OK || value > static_cast<uint8_t>(FirmwareMode::LEARNER)) {
    ESP_LOGW("esp32_remote.mode", "Saved mode unavailable or invalid (%s, value %u); using %s",
             esp_err_to_name(result), value, installed ? "Web Remote" : "Configure");
    return fallback;
  }
  ESP_LOGI("esp32_remote.mode", "Loaded saved mode %u (%s)", value,
           value == 0 ? "Web Remote" : "Configure");
  if (value == static_cast<uint8_t>(FirmwareMode::BRIDGE))
    return FirmwareMode::BRIDGE;
  if (installed) {
    // Consume the explicit request before starting either Bluetooth stack.
    // A crash, power interruption or update during setup then restores normal
    // household operation on the next boot, without discarding installed data.
    if (!disarm_configure_boot_()) {
      ESP_LOGW("esp32_remote.mode", "Could not make Configure temporary; retaining Web Remote");
      return FirmwareMode::BRIDGE;
    }
    ESP_LOGI("esp32_remote.mode", "Configure applies to this boot only; next boot will use Web Remote");
  }
  return FirmwareMode::LEARNER;
}

inline FirmwareMode load() {
  // Several components select their personality independently. Cache the
  // result so consuming a Configure request cannot split one boot's modes.
  static const FirmwareMode mode = load_for_boot_();
  return mode;
}

inline bool save(FirmwareMode mode) {
  // A mode change intentionally restarts a working web session. Confirm the
  // running OTA image first so that restart cannot roll back the update.
  esp_ota_img_states_t image_state;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &image_state) == ESP_OK &&
      image_state == ESP_OTA_IMG_PENDING_VERIFY &&
      esp_ota_mark_app_valid_cancel_rollback() != ESP_OK)
    return false;
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  esp_err_t result = nvs_set_u8(handle, "fw_mode", static_cast<uint8_t>(mode));
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
  ESP_LOGI("esp32_remote.mode", "Save mode %u (%s): %s",
           static_cast<unsigned>(mode), mode == FirmwareMode::BRIDGE ? "Web Remote" : "Configure",
           esp_err_to_name(result));
  return result == ESP_OK;
}

inline esp_err_t request_bluetooth_reset() {
  nvs_handle_t handle;
  esp_err_t result = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
  if (result != ESP_OK)
    return result;
  result = nvs_set_u8(handle, BLUETOOTH_RESET_KEY, 1);
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
  return result;
}

// Bluedroid reads its bonds from bt_config.conf during initialisation. Erasing
// that namespace while the host is active races its asynchronous HID teardown
// and can trip the watchdog. Apply a durable reset request only after NVS is
// ready and before the Bluetooth controller or host starts.
inline esp_err_t apply_pending_bluetooth_reset(bool *applied) {
  if (applied != nullptr)
    *applied = false;

  nvs_handle_t marker_handle;
  esp_err_t result = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &marker_handle);
  if (result != ESP_OK)
    return result;

  uint8_t pending = 0;
  result = nvs_get_u8(marker_handle, BLUETOOTH_RESET_KEY, &pending);
  if (result == ESP_ERR_NVS_NOT_FOUND || (result == ESP_OK && pending == 0)) {
    nvs_close(marker_handle);
    return ESP_OK;
  }
  if (result != ESP_OK) {
    nvs_close(marker_handle);
    return result;
  }

  nvs_handle_t bluetooth_handle;
  result = nvs_open(BLUEDROID_NVS_NAMESPACE, NVS_READWRITE, &bluetooth_handle);
  if (result == ESP_OK) {
    result = nvs_erase_all(bluetooth_handle);
    if (result == ESP_OK)
      result = nvs_commit(bluetooth_handle);
    nvs_close(bluetooth_handle);
  }

  if (result == ESP_OK) {
    result = nvs_erase_key(marker_handle, BLUETOOTH_RESET_KEY);
    if (result == ESP_ERR_NVS_NOT_FOUND)
      result = ESP_OK;
    if (result == ESP_OK)
      result = nvs_commit(marker_handle);
  }
  nvs_close(marker_handle);

  if (result == ESP_OK && applied != nullptr)
    *applied = true;
  return result;
}

}  // namespace esphome::esp32_remote_mode
