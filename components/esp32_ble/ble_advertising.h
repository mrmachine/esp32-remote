#pragma once

#include "esphome/core/defines.h"

#include <array>
#include <cstring>
#include <functional>
#include <span>
#include <vector>

#ifdef USE_ESP32
#ifdef USE_ESP32_BLE_ADVERTISING

#include <esp_gap_ble_api.h>
#include <esp_gatts_api.h>

namespace esphome::esp32_ble {

class ESPBTUUID;

class BLEAdvertising {
 public:
  BLEAdvertising(uint32_t advertising_cycle_time);

  void loop();

  void add_service_uuid(ESPBTUUID uuid);
  void remove_service_uuid(ESPBTUUID uuid);
  void set_scan_response(bool scan_response) { this->scan_response_ = scan_response; }
  void set_min_preferred_interval(uint16_t interval) { this->advertising_data_.min_interval = interval; }
  void set_advertising_interval(uint16_t minimum, uint16_t maximum) {
    this->undirected_adv_int_min_ = minimum;
    this->undirected_adv_int_max_ = maximum;
    this->advertising_params_.adv_int_min = minimum;
    this->advertising_params_.adv_int_max = maximum;
  }
  void set_directed_peer(const esp_bd_addr_t peer_address,
                         esp_ble_addr_type_t peer_address_type,
                         bool high_duty = false) {
    memcpy(this->advertising_params_.peer_addr, peer_address, sizeof(esp_bd_addr_t));
    this->advertising_params_.peer_addr_type = peer_address_type;
    if (high_duty) {
      // The controller fixes the over-the-air interval and limits this mode to
      // 1.28 s, but Bluedroid still validates these fields against 0x20..0x4000.
      this->advertising_params_.adv_int_min = 0x0020;
      this->advertising_params_.adv_int_max = 0x0020;
      this->advertising_params_.adv_type = ADV_TYPE_DIRECT_IND_HIGH;
    } else {
      this->advertising_params_.adv_int_min = 0x4000;
      this->advertising_params_.adv_int_max = 0x4000;
      this->advertising_params_.adv_type = ADV_TYPE_DIRECT_IND_LOW;
    }
  }
  void set_undirected() {
    this->advertising_params_.adv_int_min = this->undirected_adv_int_min_;
    this->advertising_params_.adv_int_max = this->undirected_adv_int_max_;
    this->advertising_params_.adv_type = ADV_TYPE_IND;
  }
  void set_manufacturer_data(const std::vector<uint8_t> &data);
  void set_appearance(uint16_t appearance) { this->advertising_data_.appearance = appearance; }
  void set_flags(uint8_t flags) { this->advertising_data_.flag = flags; }
  void set_scan_response_appearance(uint16_t appearance) { this->scan_response_appearance_ = appearance; }
  void set_scan_response_manufacturer_data(const std::vector<uint8_t> &data) {
    this->scan_response_manufacturer_data_ = data;
  }
  void set_include_txpower(bool include) { this->include_txpower_ = include; }
  void set_service_data(const std::vector<uint8_t> &data);
  void set_service_data(std::span<const uint8_t> data);
  void set_include_name(bool include_name) { this->include_name_in_adv_ = include_name; }
  void register_raw_advertisement_callback(std::function<void(bool)> &&callback);

  void start();
  void stop();

 protected:
  esp_err_t services_advertisement_();

  bool scan_response_;
  bool include_name_in_adv_{false};
  bool include_txpower_{true};
  uint16_t scan_response_appearance_{0};
  std::vector<uint8_t> scan_response_manufacturer_data_{};
  esp_ble_adv_data_t advertising_data_;
  esp_ble_adv_data_t scan_response_data_;
  esp_ble_adv_params_t advertising_params_;
  uint16_t undirected_adv_int_min_{0x20};
  uint16_t undirected_adv_int_max_{0x40};
  std::vector<ESPBTUUID> advertising_uuids_;

  std::vector<std::function<void(bool)>> raw_advertisements_callbacks_;

  const uint32_t advertising_cycle_time_;
  uint32_t last_advertisement_time_{0};
  int8_t current_adv_index_{-1};  // -1 means standard scan response
};

}  // namespace esphome::esp32_ble

#endif  // USE_ESP32_BLE_ADVERTISING
#endif  // USE_ESP32
