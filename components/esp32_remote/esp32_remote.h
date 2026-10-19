#pragma once

#include "esphome/components/target_remote/target_remote.h"
#include "esphome/core/preferences.h"

#include <esp_gap_bt_api.h>
#include <esp_hidh.h>
#include <nvs.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace esphome::esp32_remote {

enum ReportType : uint8_t {
  KEYBOARD = 1,
  CONSUMER = 2,
  RAW = 3,
};

struct ActionEvent {
  uint32_t at_ms;
  ReportType report_type;
  uint8_t report_id;
  std::vector<uint8_t> data;
};

struct ActionProgram {
  std::string id;
  std::string name;
  uint32_t replay_duration_ms;
  std::vector<ActionEvent> events;
};

struct InputBinding {
  std::string source_profile;
  std::string action;
  std::string variant;
  ReportType report_type;
  uint8_t report_id;
  std::vector<uint8_t> first_data;
  std::vector<uint8_t> alternate_data;
  std::vector<uint8_t> release_data;
  std::string target_action;
};

struct QueuedAction {
  std::string action_id;
  std::string source;
};

class ESP32Remote final : public target_remote::TargetRemote {
 public:
  void set_profile_id(const std::string &profile_id) { this->profile_id_ = profile_id; }
  void set_profile_name(const std::string &profile_name) { this->profile_name_ = profile_name; }
  void set_identity_characteristics(esp32_ble_server::BLECharacteristic *manufacturer,
                                    esp32_ble_server::BLECharacteristic *model,
                                    esp32_ble_server::BLECharacteristic *serial_number,
                                    esp32_ble_server::BLECharacteristic *firmware_revision,
                                    esp32_ble_server::BLECharacteristic *pnp_id,
                                    esp32_ble_server::BLECharacteristic *hid_descriptor) {
    this->manufacturer_characteristic_ = manufacturer;
    this->model_characteristic_ = model;
    this->serial_number_characteristic_ = serial_number;
    this->firmware_revision_characteristic_ = firmware_revision;
    this->pnp_id_characteristic_ = pnp_id;
    this->hid_descriptor_characteristic_ = hid_descriptor;
  }
  void add_action_event(const std::string &action_id, const std::string &action_name,
                        uint32_t replay_duration_ms,
                        uint32_t at_ms, ReportType report_type, uint8_t report_id,
                        const std::vector<uint8_t> &data);
  void set_classic_input_name(const std::string &name) { this->classic_input_name_ = name; }
  void add_input_binding(const std::string &source_profile, const std::string &action,
                         const std::string &variant, ReportType report_type,
                         uint8_t report_id, const std::vector<uint8_t> &first_data,
                         const std::vector<uint8_t> &alternate_data,
                         const std::vector<uint8_t> &release_data,
                         const std::string &target_action);
  void bt_gap_event_handler(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);
  void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);
  void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param);
  void gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                           esp_ble_gatts_cb_param_t *param);
  bool play_action(const std::string &action_id, const char *source = "automation");
  void request_power_on();
  void request_immediate_power_off();
  void set_power_on_command_delay_ms(uint32_t delay_ms) {
    std::lock_guard<std::mutex> lock(this->power_queue_mutex_);
    this->power_on_command_delay_ms_ = delay_ms;
  }
  bool is_action_playing() const { return this->playing_ != nullptr; }
  bool install_runtime_config(const uint8_t *data, size_t length, std::string &error);
  bool has_uploaded_config() const { return this->uploaded_config_active_; }
  bool classic_input_connected() const { return this->classic_input_connected_; }
  bool classic_input_host_ready() const { return this->hidh_initialised_; }
  bool classic_input_ready_for_audio() const {
    return this->hidh_initialised_ && !this->classic_input_connecting_ &&
           !this->classic_input_discovering() &&
           static_cast<int32_t>(millis() - this->classic_input_audio_safe_after_ms_.load()) >= 0;
  }
  bool classic_input_connecting() const { return this->classic_input_connecting_; }
  bool classic_input_discovering() const {
    return this->classic_input_discovering_ || this->classic_input_discovery_requested_;
  }
  bool classic_input_known() const { return this->classic_input_bda_known_; }
  bool classic_input_checking_bonds() const {
    return this->classic_input_reset_bond_pending_ ||
           this->classic_input_bond_lookup_pending_ ||
           this->classic_input_bond_lookup_active_;
  }
  uint32_t classic_input_scan_result_count() const {
    return this->classic_input_scan_result_count_;
  }
  const std::string &classic_input_name() const { return this->classic_input_name_; }
  std::string classic_input_address() const;
  std::string target_peer_address() const;
  std::string classic_input_error() const {
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    return this->classic_input_error_;
  }
  std::string classic_input_pairing_code() const {
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    return this->classic_input_pairing_code_;
  }
  bool request_classic_input_pairing();
  bool forget_classic_input();
  bool exclusive_controller_pairing() const { return this->exclusive_controller_pairing_; }
  bool controller_pairing_reboot_pending() const {
    return this->controller_pairing_reboot_pending_;
  }
  const std::string &last_action_id() const { return this->last_action_id_; }
  const std::string &last_action_source() const { return this->last_action_source_; }
  uint32_t last_action_sequence() const { return this->last_action_sequence_; }
  const std::string &profile_id() const { return this->profile_id_; }
  const std::string &profile_name() const { return this->profile_name_; }
  const std::string &original_remote_name() const { return this->original_remote_name_; }
  std::vector<std::string> action_ids() const;
  std::vector<std::string> action_names() const;
  const std::vector<ActionProgram> &action_programs() const { return this->actions_; }
  const std::vector<InputBinding> &input_bindings() const { return this->input_bindings_; }
  const std::vector<uint8_t> &classic_input_descriptor() const {
    return this->classic_input_descriptor_;
  }
  bool request_pairing_confirmation();
  bool request_bond_deletion_confirmation();
  bool request_controller_bond_deletion_confirmation();
  bool confirm_pending_operation();
  const char *pending_operation_name() const;
  uint32_t pending_seconds_remaining() const;

  void setup() override;
  void loop() override;
  void dump_config() override;

 protected:
  enum class PendingOperation : uint8_t {
    NONE,
    PAIRING,
    DELETE_BONDS,
    DELETE_CONTROLLER_BOND,
  };
  ActionProgram *find_action_(const std::string &action_id);
  bool report_ready_(const ActionEvent &event) const;
  void send_event_(const ActionEvent &event);
  void release_program_();
  void service_classic_input_();
  bool classic_input_address_is_bonded_(const uint8_t *address) const;
  void initialise_hidh_();
  void handle_classic_input_open_failure_(esp_hidh_event_data_t *param);
  void handle_hidh_event_(esp_hidh_event_t event, esp_hidh_event_data_t *param);
  bool input_data_matches_(uint8_t report_id, const std::vector<uint8_t> &expected,
                           const std::vector<uint8_t> &actual) const;
  void enqueue_input_action_(const std::string &action);
  std::string take_input_action_();
  void dispatch_input_release_();
  bool start_action_(ActionProgram *action, const char *source);
  // Queue helpers require power_queue_mutex_; public entry points hold it.
  void start_power_on_command_queue_();
  void clear_power_on_command_queue_();
  void service_power_on_command_queue_();
  bool apply_runtime_config_(const uint8_t *data, size_t length, std::string &error, bool persist);
  void load_runtime_config_();
  static void hidh_callback_(void *arg, esp_event_base_t base, int32_t id,
                             void *event_data);
  static void hidh_init_task_(void *arg);
  bool seed_classic_input_descriptor_();
  bool set_exclusive_controller_pairing_(bool enabled);
  void load_controller_pairing_state_();
  void persist_classic_input_address_();

  std::string profile_id_{"bundled_target"};
  std::string profile_name_{"Bundled target"};
  std::string original_remote_name_{"Original remote"};
  esp32_ble_server::BLECharacteristic *manufacturer_characteristic_{nullptr};
  esp32_ble_server::BLECharacteristic *model_characteristic_{nullptr};
  esp32_ble_server::BLECharacteristic *serial_number_characteristic_{nullptr};
  esp32_ble_server::BLECharacteristic *firmware_revision_characteristic_{nullptr};
  esp32_ble_server::BLECharacteristic *pnp_id_characteristic_{nullptr};
  esp32_ble_server::BLECharacteristic *hid_descriptor_characteristic_{nullptr};
  std::vector<ActionProgram> actions_{};
  ActionProgram *playing_{nullptr};
  size_t next_event_{0};
  uint32_t action_started_ms_{0};
  PendingOperation pending_operation_{PendingOperation::NONE};
  uint32_t pending_until_ms_{0};
  std::vector<InputBinding> input_bindings_{};
  std::string classic_input_name_{};
  esp_gatt_if_t hidh_gattc_if_{ESP_GATT_IF_NONE};
  std::atomic<bool> hidh_initialised_{false};
  std::atomic<bool> hidh_initialising_{false};
  std::atomic<bool> classic_input_connected_{false};
  std::atomic<bool> classic_input_connecting_{false};
  std::atomic<bool> classic_input_discovering_{false};
  std::atomic<bool> classic_input_discovery_requested_{false};
  std::atomic<uint32_t> classic_input_discovery_until_ms_{0};
  std::atomic<bool> classic_input_match_pending_{false};
  std::atomic<bool> classic_input_bda_known_{false};
  std::atomic<bool> classic_input_reset_bond_pending_{false};
  std::atomic<uint32_t> classic_input_reset_bond_deadline_ms_{0};
  std::atomic<bool> classic_input_recovered_bond_{false};
  std::atomic<bool> classic_input_retrying_after_bond_failure_{false};
  std::atomic<bool> classic_input_bond_lookup_pending_{false};
  std::atomic<bool> classic_input_bond_lookup_active_{false};
  std::atomic<bool> classic_input_bond_lookup_in_flight_{false};
  std::atomic<uint8_t> classic_input_bond_lookup_count_{0};
  std::atomic<uint8_t> classic_input_bond_lookup_index_{0};
  std::atomic<uint32_t> classic_input_bond_lookup_deadline_ms_{0};
  uint8_t classic_input_bond_candidates_[8][6]{};
  std::atomic<uint32_t> classic_input_scan_result_count_{0};
  std::atomic<uint16_t> classic_input_scan_attempt_count_{0};
  std::atomic<uint16_t> classic_input_scan_started_count_{0};
  std::atomic<int> classic_input_scan_last_error_{ESP_OK};
  uint8_t classic_input_bda_[6]{};
  uint32_t next_classic_discovery_ms_{0};
  std::atomic<uint32_t> classic_input_open_started_ms_{0};
  std::atomic<uint32_t> classic_input_audio_safe_after_ms_{0};
  std::vector<uint8_t> classic_input_descriptor_{};
  std::atomic<bool> classic_input_descriptor_seeded_{false};
  std::atomic<bool> classic_input_descriptor_seed_pending_{false};
  std::atomic<uint32_t> classic_input_descriptor_seed_deadline_ms_{0};
  bool exclusive_controller_pairing_{false};
  bool exclusive_controller_pairing_started_{false};
  std::atomic<bool> controller_pairing_reboot_pending_{false};
  uint32_t controller_pairing_reboot_at_ms_{0};
  bool normal_controller_reconnect_started_{false};
  esp_hidh_dev_t *classic_input_device_{nullptr};
  mutable std::mutex classic_input_status_mutex_{};
  std::string classic_input_error_{};
  std::string classic_input_pairing_code_{};
  bool input_active_{false};
  ReportType input_report_type_{RAW};
  uint8_t input_report_id_{0};
  uint32_t input_started_ms_{0};
  std::vector<uint8_t> input_first_data_{};
  std::vector<uint8_t> input_last_data_{};
  std::array<std::string, 8> pending_input_actions_{};
  size_t pending_input_head_{0};
  size_t pending_input_count_{0};
  std::mutex input_mutex_{};
  // HTTP requests and the main loop share the startup queue.
  std::mutex power_queue_mutex_{};
  uint32_t power_on_command_delay_ms_{10000};
  bool power_on_command_queue_active_{false};
  bool power_on_command_queue_draining_{false};
  bool power_on_command_queue_wait_for_off_{false};
  bool power_on_command_queue_actual_on_{false};
  uint32_t power_on_command_queue_release_at_ms_{0};
  std::vector<QueuedAction> queued_actions_{};
  bool uploaded_config_active_{false};
  bool learner_mode_{false};
  std::string last_action_id_{};
  std::string last_action_source_{};
  uint32_t last_action_sequence_{0};
};

}  // namespace esphome::esp32_remote
