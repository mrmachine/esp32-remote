#pragma once

#include <cstdint>
#include <nvs.h>

namespace esphome::esp32_remote_mode {

enum class FirmwareMode : uint8_t { BRIDGE = 0, LEARNER = 1 };

static constexpr const char *NVS_NAMESPACE = "esp32_remote";
static constexpr const char *BLUETOOTH_RESET_KEY = "reset_bt";
static constexpr const char *BLUEDROID_NVS_NAMESPACE = "bt_config.conf";

inline FirmwareMode load() {
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    return FirmwareMode::LEARNER;
  uint8_t value = 0;
  const esp_err_t result = nvs_get_u8(handle, "fw_mode", &value);
  nvs_close(handle);
  if (result != ESP_OK)
    return FirmwareMode::LEARNER;
  return value == static_cast<uint8_t>(FirmwareMode::BRIDGE)
             ? FirmwareMode::BRIDGE
             : FirmwareMode::LEARNER;
}

inline bool save(FirmwareMode mode) {
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  esp_err_t result = nvs_set_u8(handle, "fw_mode", static_cast<uint8_t>(mode));
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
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
