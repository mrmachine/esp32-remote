#pragma once

#include "esphome/components/esp32_ble/ble.h"
#include "esphome/components/esp32_ble_server/ble_characteristic.h"
#include "esphome/components/esp32_ble_server/ble_server.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

#include <esp_gap_ble_api.h>
#include <esp_gattc_api.h>
#include <esp_gatts_api.h>
#include <string>
#include <vector>

namespace esphome::target_remote {

class TargetRemote : public Component {
 public:
  void set_ble(esp32_ble::ESP32BLE *ble) { this->ble_ = ble; }
  void set_server(esp32_ble_server::BLEServer *server) { this->server_ = server; }
  void set_keyboard_report(esp32_ble_server::BLECharacteristic *report) { this->keyboard_report_ = report; }
  void set_consumer_report(esp32_ble_server::BLECharacteristic *report) { this->consumer_report_ = report; }
  void set_remote_name(const std::string &name) { this->remote_name_ = name; }
  void set_target_appearance(uint16_t appearance) { this->target_appearance_ = appearance; }
  void set_tap_duration_ms(uint16_t duration_ms) { this->tap_duration_ms_ = duration_ms; }
  void set_wake_token(const std::vector<uint8_t> &token) { this->wake_token_ = token; }
  void set_pairing_peer_address(uint8_t a, uint8_t b, uint8_t c, uint8_t d,
                                uint8_t e, uint8_t f);
  void set_prefer_configured_wake_token(bool prefer) {
    this->prefer_configured_wake_token_ = prefer;
  }
  void configure_wake_program(uint8_t strategy, const std::string &advertised_name,
                              uint16_t company_id, const std::vector<uint8_t> &payload_template,
                              uint8_t counter_offset, uint8_t counter_width,
                              bool counter_little_endian, uint32_t counter_step,
                              uint32_t last_counter, uint16_t dwell_ms, uint16_t gap_ms);

  void setup() override;
  void loop() override;
  void dump_config() override;

  void start_wake_counter(uint32_t counter);
  void set_wake_counter_dwell_ms(uint16_t dwell_ms) {
    this->wake_counter_dwell_ms_ = dwell_ms < 1500 ? 1500 : dwell_ms;
  }
  void set_wake_advertisement_gap_ms(uint16_t gap_ms) {
    this->wake_advertisement_gap_ms_ = gap_ms < 500 ? 500 : gap_ms;
  }
  void set_single_wake_duration_ms(uint16_t duration_ms) {
    this->single_wake_duration_ms_ = duration_ms < 20 ? 20 : duration_ms;
  }
  void request_power_on();
  void request_immediate_power_off();
  void start_pairing_mode();
  void suspend_target_ble_for_classic_pairing();
  void resume_target_ble_after_classic_pairing();
  bool target_ble_suspended() const { return this->target_ble_suspended_; }
  void press_keyboard(uint8_t usage);
  void hold_keyboard(uint8_t usage);
  void press_consumer(uint16_t usage);
  void clear_bonds();

  bool is_connected() const { return this->connected_; }
  bool is_authenticated() const { return this->authenticated_; }
  bool is_hid_ready() const {
    return this->connected_ && this->authenticated_ && this->is_keyboard_subscribed() &&
           this->is_consumer_subscribed();
  }
  bool is_keyboard_subscribed() const {
    return this->keyboard_report_ != nullptr && this->keyboard_report_->get_notify_client_count() > 0;
  }
  bool is_consumer_subscribed() const {
    return this->consumer_report_ != nullptr && this->consumer_report_->get_notify_client_count() > 0;
  }
  bool has_target_pairing() const {
    return this->keyboard_subscription_observed_ && this->consumer_subscription_observed_;
  }
  const std::string &target_device_name() const { return this->target_device_name_; }
  bool is_waking() const { return this->wake_active_; }
  bool desired_power_state() const { return this->desired_power_on_; }
  bool desired_power_known() const { return this->desired_power_initialised_; }
  bool actual_power_state() const {
    return (this->target_ble_suspended_ || this->target_ble_resume_pending_)
               ? this->processed_actual_power_on_
               : this->connected_;
  }
  bool actual_power_known() const { return this->actual_power_known_; }
  bool has_last_wake_counter() const { return this->last_wake_counter_valid_; }
  uint32_t last_wake_counter() const { return this->last_wake_counter_; }
  uint32_t wake_values_sent() const { return this->wake_values_sent_; }
  uint32_t wake_cycles_completed() const { return this->wake_cycles_completed_; }
  uint8_t wake_strategy() const { return this->wake_strategy_; }
  uint16_t wake_counter_dwell_ms() const { return this->wake_counter_dwell_ms_; }
  uint16_t wake_advertisement_gap_ms() const { return this->wake_advertisement_gap_ms_; }

  void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);
  void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param);
  void gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                           esp_ble_gatts_cb_param_t *param);

 protected:
  enum class PowerCommand : uint8_t {
    NONE,
    POWER_ON,
    POWER_OFF,
  };

  void set_advertised_name_(const char *name);
  void bind_target_address_(const uint8_t address[ESP_BD_ADDR_LEN]);
  bool matches_peer_(const esp_bd_addr_t address) const;
  bool peer_is_bonded_(const esp_bd_addr_t address) const;
  void set_desired_power_(bool on);
  void adopt_actual_power_as_desired_();
  void process_actual_power_state_(bool on);
  void reconcile_power_state_();
  void queue_power_command_(PowerCommand command);
  void clear_power_command_();
  void start_wake_sweep_();
  void clear_wake_advertising_state_();
  void stop_wake_advertising_();
  void configure_wake_advertising_layout_();
  void configure_xgimi_advertising_layout_(bool pairing);
  void restore_pairing_advertisement_();
  void start_native_pairing_advertisement_();
  void start_xgimi_pairing_advertisement_();
  void start_diagnostic_pairing_advertisement_();
  void prepare_directed_pairing_attempt_();
  void begin_wake_advertising_gap_();
  void advertise_next_wake_counter_();
  void invalidate_hid_subscription_proof_();
  void restore_bonded_hid_subscriptions_();
  void release_keyboard_tap_();
  void release_consumer_tap_();
  void release_held_keyboard_();
  void notify_keyboard_(const uint8_t data[8]);
  void notify_consumer_(const uint8_t data[6]);
  std::vector<uint8_t> make_wake_packet_(uint32_t counter) const;
  void record_last_wake_counter_(uint32_t counter, bool persist);
  void persist_last_wake_counter_();
  void persist_hid_subscription_state_();
  void register_target_name_client_();
  void begin_target_name_read_();
  void use_target_name_(const uint8_t *value, size_t length);
  void persist_target_name_();
  void clear_target_name_();

  struct SavedWakeCounter {
    uint8_t magic;
    uint32_t counter;
  };
  struct SavedWakeTokenFingerprint {
    uint8_t magic;
    uint32_t fingerprint;
  };
  struct SavedHidSubscriptions {
    uint8_t magic;
    uint8_t flags;
  };
  struct SavedTargetName {
    uint8_t magic;
    uint8_t address[ESP_BD_ADDR_LEN];
    uint8_t length;
    char name[64];
  };

  esp32_ble::ESP32BLE *ble_{nullptr};
  esp32_ble_server::BLEServer *server_{nullptr};
  esp32_ble_server::BLECharacteristic *keyboard_report_{nullptr};
  esp32_ble_server::BLECharacteristic *consumer_report_{nullptr};
  std::string remote_name_{"ESP32 REMOTE"};
  uint16_t target_appearance_{0x0180};

  bool ble_ready_{false};
  bool automatic_pairing_started_{false};
  uint32_t automatic_pairing_at_ms_{0};
  esp_bd_addr_t pairing_peer_address_{};
  bool pairing_peer_configured_{false};
  bool directed_pairing_armed_{false};
  bool directed_pairing_active_{false};
  bool directed_pairing_start_requested_{false};
  bool directed_pairing_stop_pending_{false};
  bool pairing_advertising_restart_pending_{false};
  uint32_t directed_pairing_fallback_at_ms_{0};
  bool fresh_pair_retry_pending_{false};
  uint32_t fresh_pair_retry_at_ms_{0};
  bool target_ble_suspended_{false};
  bool target_ble_resume_pending_{false};
  uint32_t target_ble_resume_deadline_ms_{0};
  uint32_t next_target_advertising_stop_ms_{0};
  bool connected_{false};
  bool authenticated_{false};
  bool peer_known_{false};
  bool peer_was_bonded_on_connect_{false};
  bool fresh_key_exchange_observed_{false};
  bool keyboard_subscription_observed_{false};
  bool consumer_subscription_observed_{false};
  ESPPreferenceObject hid_subscription_pref_{};
  esp_bd_addr_t peer_address_{};
  uint16_t peer_conn_id_{0};
  std::string target_device_name_{};
  esp_bd_addr_t target_name_address_{};
  ESPPreferenceObject target_name_pref_{};
  bool target_name_registration_requested_{false};
  uint32_t target_name_registration_retry_at_ms_{0};
  esp_gatt_if_t target_name_gattc_if_{ESP_GATT_IF_NONE};
  bool target_name_gattc_connected_{false};
  uint16_t target_name_conn_id_{0};
  uint16_t target_name_service_start_{0};
  uint16_t target_name_service_end_{0};
  uint16_t target_name_value_handle_{0};

  bool wake_active_{false};
  bool single_wake_active_{false};
  bool single_wake_gap_active_{false};
  bool wake_advertising_gap_active_{false};
  uint32_t single_wake_counter_{0};
  uint32_t single_wake_until_ms_{0};
  uint32_t next_wake_counter_at_ms_{0};
  uint16_t wake_counter_dwell_ms_{1500};
  uint16_t wake_advertisement_gap_ms_{500};
  uint16_t single_wake_duration_ms_{4000};
  uint32_t wake_values_sent_{0};
  uint32_t wake_cycles_completed_{0};
  std::vector<uint8_t> wake_token_{};
  bool prefer_configured_wake_token_{true};
  uint8_t wake_strategy_{2};  // 1 = static, 2 = linear counter
  std::string wake_advertised_name_{};
  uint16_t wake_company_id_{0x0046};
  std::vector<uint8_t> wake_payload_template_{};
  std::vector<uint8_t> pairing_manufacturer_data_{};
  uint8_t wake_counter_offset_{0};
  uint8_t wake_counter_width_{1};
  bool wake_counter_little_endian_{false};
  uint32_t wake_counter_step_{1};
  bool last_wake_counter_valid_{false};
  uint32_t last_wake_counter_{0};
  bool persisted_wake_counter_valid_{false};
  uint32_t persisted_wake_counter_{0};
  ESPPreferenceObject wake_counter_pref_{};
  bool persisted_wake_token_fingerprint_valid_{false};
  uint32_t persisted_wake_token_fingerprint_{0};
  ESPPreferenceObject wake_token_fingerprint_pref_{};
  bool preferences_ready_{false};

  bool held_keyboard_active_{false};
  uint8_t held_keyboard_usage_{0};
  uint32_t held_release_ms_{0};
  uint16_t tap_duration_ms_{100};
  bool keyboard_tap_active_{false};
  uint32_t keyboard_tap_release_ms_{0};
  bool consumer_tap_active_{false};
  uint32_t consumer_tap_release_ms_{0};

  bool desired_power_on_{false};
  bool desired_power_initialised_{false};
  bool deferred_desired_request_{false};
  bool actual_power_known_{false};
  bool processed_actual_power_on_{false};
  bool actual_off_since_valid_{false};
  uint32_t actual_off_since_ms_{0};
  bool startup_observation_pending_{false};
  uint32_t startup_observation_at_ms_{0};
  bool actual_off_debounce_pending_{false};
  uint32_t actual_off_debounce_at_ms_{0};
  PowerCommand power_command_{PowerCommand::NONE};
  bool power_command_sent_{false};
  uint32_t power_command_not_before_ms_{0};
  bool power_off_retry_pending_{false};
  uint32_t power_off_retry_at_ms_{0};
  uint32_t power_off_attempts_{0};
};

}  // namespace esphome::target_remote
