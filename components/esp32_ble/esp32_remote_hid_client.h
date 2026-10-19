#pragma once

#include <esp_gattc_api.h>

namespace esphome::esp32_remote_hid_client {

// App 0 belongs to IDF's HID client. Other clients must never release its
// initialisation semaphore or receive callbacks through the HID interface.
inline bool owns_event(bool initialised, bool initialising, esp_gatt_if_t &interface,
                       esp_gattc_cb_event_t event, esp_gatt_if_t event_interface,
                       const esp_ble_gattc_cb_param_t *param) {
  if (!initialised && !initialising)
    return false;
  if (event == ESP_GATTC_REG_EVT) {
    if (param->reg.app_id != 0)
      return false;
    if (param->reg.status == ESP_GATT_OK)
      interface = event_interface;
    return true;
  }
  return interface != ESP_GATT_IF_NONE &&
         (event_interface == ESP_GATT_IF_NONE || event_interface == interface);
}

}  // namespace esphome::esp32_remote_hid_client
