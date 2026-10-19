#pragma once

#include "esphome/components/esp32_ble/ble.h"
#include "esphome/components/esp32_ble_tracker/esp32_ble_tracker.h"
#include "esphome/core/component.h"
#include "esphome/core/gpio.h"

#include <esp_hidh.h>
#include <esp_gap_bt_api.h>
#include <esp_http_server.h>
#include <atomic>
#include <mutex>
#include <ostream>
#include <string>
#include <vector>

namespace esphome::esp32_remote_config {

struct AdvertisementCapture {
  uint32_t at_ms;
  uint16_t press_id;
  int8_t rssi;
  uint8_t address_type;
  std::string address;
  std::string name;
  std::string payload;
  uint16_t duplicate_count;
};

struct DeviceCandidate {
  esp_hid_transport_t transport;
  uint8_t address_type;
  int8_t rssi;
  std::string address;
  std::string name;
  uint16_t background_advertisements;
  uint16_t foreground_advertisements;
  uint16_t foreground_presses;
  uint16_t last_foreground_press;
  uint32_t last_seen_ms;
  uint32_t last_foreground_advertisement_ms{0};
  uint32_t last_foreground_burst_ms{0};
  uint16_t regular_foreground_intervals{0};
};

struct WakeCandidateOption {
  std::string address;
  std::string name;
  uint16_t score;
  uint16_t advertisements;
  uint16_t bursts;
};

struct ReportCapture {
  uint32_t at_ms;
  uint16_t report_id;
  uint8_t map_index;
  esp_hid_usage_t usage;
  std::string data;
  bool inferred{false};
};

struct InputObservation {
  uint32_t sequence;
  uint16_t report_id;
  uint8_t map_index;
  esp_hid_usage_t usage;
  std::string data;
};

struct ActionTrial {
  uint32_t duration_ms;
  std::string label;
  // The physical gesture observed on the remote being captured.
  std::string variant;
  // For a control remote this is the independent target command selected by
  // the mapping wizard (for example "game_menu:short" or "@power_on").
  // Original-device-remote trials leave it empty because only universal-remote
  // trials map to a target action.
  std::string target_action;
  std::vector<ReportCapture> events;
};

struct KnownActionDefinition {
  const char *id;
  esp_hid_usage_t short_usage;
  uint16_t short_report_id;
  const char *short_data;
};

struct KnownProfileDefinition {
  const char *profile_json;
  const char *id;
  const char *name;
  const char *captured_name;
  const char *hid_descriptor;
  const char *manufacturer;
  const char *model;
  const char *serial_number;
  const char *firmware_revision;
  uint16_t appearance;
  uint8_t vendor_id_source;
  uint16_t vendor_id;
  uint16_t product_id;
  uint16_t product_version;
  const char *wake_advertised_name;
  uint16_t wake_company_id;
  const char *wake_template;
  uint8_t wake_counter_offset;
  uint8_t wake_counter_width;
  bool wake_counter_little_endian;
  uint32_t wake_counter_step;
  uint32_t wake_counter_last;
  uint16_t wake_dwell_ms;
  uint16_t wake_gap_ms;
  const char *prepared_trials_json;
  uint16_t prepared_trial_count;
  std::vector<KnownActionDefinition> actions;
};

class ESP32RemoteConfig final : public Component,
                             public esp32_ble_tracker::ESPBTDeviceListener {
 public:
  void set_ble(esp32_ble::ESP32BLE *ble) { this->ble_ = ble; }
  void set_tracker(esp32_ble_tracker::ESP32BLETracker *tracker) { this->tracker_ = tracker; }
  void set_http_port(uint16_t port) { this->http_port_ = port; }
  void set_http_credentials(const std::string &username, const std::string &password) {
    this->http_username_ = username;
    this->http_password_ = password;
  }
  void set_confirmation_button_pin(GPIOPin *pin) { this->confirmation_button_pin_ = pin; }
  void set_known_xgimi_wake_token(const std::vector<uint8_t> &token) {
    this->known_xgimi_wake_token_ = token;
  }
  void set_target_device_address(uint8_t a, uint8_t b, uint8_t c,
                                 uint8_t d, uint8_t e, uint8_t f) {
    this->target_device_address_[0] = a;
    this->target_device_address_[1] = b;
    this->target_device_address_[2] = c;
    this->target_device_address_[3] = d;
    this->target_device_address_[4] = e;
    this->target_device_address_[5] = f;
    this->target_device_address_configured_ = true;
    this->target_device_bond_refresh_pending_ = true;
  }
  void add_known_profile(const char *profile_json, const char *id, const char *name, const char *captured_name,
                         const char *hid_descriptor, const char *manufacturer,
                         const char *model, const char *serial_number,
                         const char *firmware_revision, uint16_t appearance,
                         uint8_t vendor_id_source, uint16_t vendor_id,
                         uint16_t product_id, uint16_t product_version,
                         const char *wake_advertised_name, uint16_t wake_company_id,
                         const char *wake_template, uint8_t wake_counter_offset,
                         uint8_t wake_counter_width, bool wake_counter_little_endian,
                         uint32_t wake_counter_step, uint32_t wake_counter_last,
                         uint16_t wake_dwell_ms, uint16_t wake_gap_ms,
                         const char *prepared_trials_json, uint16_t prepared_trial_count);
  void add_known_action(const char *profile_id, const char *action_id,
                        const char *short_report_type, uint16_t short_report_id,
                        const char *short_data);

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override;
  bool parse_device(const esp32_ble_tracker::ESPBTDevice &device) override;
  void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param);
  void bt_gap_event_handler(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
    this->handle_bt_gap_event_(event, param);
  }
  void begin_press() { this->start_press_(); }
  void end_press() { this->stop_press_(); }

 protected:
  enum class ClassicRefreshState : uint8_t {
    IDLE,
    WAITING_TO_START,
    SCANNING,
  };

  void start_http_server_();
  void start_press_();
  void stop_press_();
  void start_power_sequence_(const std::string &address);
  void finish_power_sequence_();
  void cancel_power_sequence_();
  void evaluate_wake_candidate_();
  bool select_wake_candidate_(const std::string &address);
  void infer_wake_program_();
  bool pair_(const std::string &address, const std::string &transport,
             const std::string &selected_name, bool fresh_pairing);
  void service_pending_pair_();
  void service_failed_pair_cleanup_();
  bool seed_known_classic_descriptor_(uint8_t address[6]);
  void service_pending_bond_removal_();
  void load_persisted_controller_();
  void clear_persisted_controller_();
  void load_persisted_target_remote_();
  void clear_persisted_target_remote_();
  bool forget_pairing_(const std::string &address,
                       const std::string &transport_name,
                       const std::string &selected_name);
  bool reset_configuration_();
  void refresh_devices_();
  void stop_device_refresh_();
  void service_classic_discovery_();
  void handle_bt_gap_event_(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);
  void schedule_scan_restart_();
  void start_trial_(const std::string &label, const std::string &variant);
  void start_guided_trial_(const std::string &label, const std::string &variant,
                           const std::string &target_action);
  void stop_trial_();
  void cancel_trial_();
  void finish_trial_locked_();
  void compact_controller_reports_locked_();
  bool guided_report_differs_from_short_locked_(const ReportCapture &report) const;
  bool set_capture_name_(const std::string &name);
  bool set_capture_role_(const std::string &role);
  bool select_known_profile_(const std::string &id);
  bool set_capture_order_(const std::string &order);
  bool set_mapping_target_(const std::string &id, const std::string &name,
                           const std::string &order);
  bool capture_export_ready_locked_() const;
  void infer_guided_release_locked_();
  void reset_capture_();
  void refresh_target_device_bond_state_();
  void identify_known_profile_locked_();
  void adopt_known_wake_profile_locked_();
  void observe_input_(uint16_t report_id, uint8_t map_index, esp_hid_usage_t usage,
                      const uint8_t *data, size_t length);
  void write_input_observations_(std::ostream &out) const;
  std::string pairing_state_json_(bool target_bonded) const;
  std::string state_json_();
  std::string guided_state_json_(bool include_devices = false,
                                 bool include_advertisements = false);
  esp_err_t send_capture_json_(httpd_req_t *req);
  bool authenticated_(httpd_req_t *req) const;
  bool csrf_valid_(httpd_req_t *req) const;
  bool rate_limit_ok_();
  esp_err_t send_unauthorised_(httpd_req_t *req) const;

  static void hidh_callback_(void *arg, esp_event_base_t base, int32_t id,
                             void *event_data);
  static void hidh_init_task_(void *arg);
  static void pair_open_task_(void *arg);
  void initialise_hidh_();
  void open_pending_pair_();
  void handle_hidh_event_(esp_hidh_event_t event, esp_hidh_event_data_t *param);

  static esp_err_t root_handler_(httpd_req_t *req);
  static esp_err_t state_handler_(httpd_req_t *req);
  static esp_err_t guided_state_handler_(httpd_req_t *req);
  static esp_err_t command_handler_(httpd_req_t *req);
  static esp_err_t export_handler_(httpd_req_t *req);
  esp_err_t handle_command_(httpd_req_t *req);

  esp32_ble::ESP32BLE *ble_{nullptr};
  esp32_ble_tracker::ESP32BLETracker *tracker_{nullptr};
  GPIOPin *confirmation_button_pin_{nullptr};
  uint16_t http_port_{80};
  httpd_handle_t http_server_{nullptr};
  uint32_t next_http_attempt_ms_{0};
  std::atomic<uint32_t> next_hidh_attempt_ms_{0};
  bool front_button_pressed_{false};
  bool learner_mode_{false};
  esp_gatt_if_t hidh_gattc_if_{ESP_GATT_IF_NONE};
  std::atomic<bool> hidh_initialised_{false};
  std::atomic<bool> hidh_initialising_{false};
  bool press_active_{false};
  bool power_sequence_active_{false};
  bool pairing_signal_capture_active_{false};
  bool trial_active_{false};
  bool guided_trial_active_{false};
  bool guided_trial_complete_{false};
  bool guided_press_seen_{false};
  bool guided_intermediate_release_seen_{false};
  bool guided_nonrelease_pending_{false};
  bool guided_long_signal_seen_{false};
  bool guided_release_requested_{false};
  bool hid_connected_{false};
  bool hid_pair_complete_{false};
  bool hid_pairing_{false};
  bool hid_report_ready_{false};
  std::atomic<bool> scan_restart_pending_{false};
  std::atomic<bool> hid_reconnect_pending_{false};
  bool persisted_controller_reconnect_pending_{false};
  bool persisted_target_reconnect_pending_{false};
  std::atomic<uint32_t> bluetooth_reset_at_ms_{0};
  bool pairing_gatt_opened_{false};
  bool pairing_hid_service_seen_{false};
  uint16_t current_press_id_{0};
  uint16_t completed_press_count_{0};
  uint32_t foreground_advertisement_count_{0};
  uint32_t last_xgimi_pairing_packet_log_ms_{0};
  uint32_t directed_advertisement_count_{0};
  uint32_t directed_advertisement_first_ms_{0};
  uint32_t directed_advertisement_last_ms_{0};
  bool directed_advertisement_summary_reported_{true};
  uint32_t power_capture_started_ms_{0};
  uint32_t trial_started_ms_{0};
  uint32_t guided_press_started_ms_{0};
  uint32_t guided_last_report_ms_{0};
  uint32_t guided_deferred_complete_ms_{0};
  uint32_t pairing_started_ms_{0};
  uint32_t input_observation_sequence_{0};
  std::vector<InputObservation> input_observations_{};
  uint32_t hid_input_count_{0};
  uint32_t last_hid_input_ms_{0};
  uint32_t next_hid_reconnect_ms_{0};
  uint32_t next_classic_discovery_ms_{0};
  uint32_t classic_refresh_started_ms_{0};
  uint16_t pairing_gatt_status_{0xFFFF};
  std::string current_label_{};
  std::string current_variant_{};
  std::string current_target_action_{};
  std::string guided_error_{};
  std::string wake_address_{};
  std::string wake_capture_address_{};
  std::string wake_candidate_address_{};
  std::string wake_candidate_name_{};
  uint16_t wake_candidate_presses_{0};
  uint16_t wake_candidate_advertisements_{0};
  uint8_t wake_candidate_confidence_{0};
  std::string wake_strategy_{};
  std::string wake_payload_{};
  uint16_t wake_company_id_{0};
  bool wake_has_company_id_{false};
  uint8_t wake_counter_offset_{0};
  uint8_t wake_counter_width_{0};
  bool wake_counter_little_endian_{false};
  uint32_t wake_counter_step_{0};
  uint32_t wake_counter_last_{0};
  bool wake_uses_configured_token_{false};
  bool wake_backup_valid_{false};
  std::string wake_backup_address_{};
  std::string wake_backup_candidate_address_{};
  std::string wake_backup_candidate_name_{};
  uint16_t wake_backup_candidate_presses_{0};
  uint16_t wake_backup_candidate_advertisements_{0};
  uint8_t wake_backup_candidate_confidence_{0};
  std::string wake_backup_strategy_{};
  std::string wake_backup_payload_{};
  uint16_t wake_backup_company_id_{0};
  bool wake_backup_has_company_id_{false};
  uint8_t wake_backup_counter_offset_{0};
  uint8_t wake_backup_counter_width_{0};
  bool wake_backup_counter_little_endian_{false};
  uint32_t wake_backup_counter_step_{0};
  uint32_t wake_backup_counter_last_{0};
  bool wake_backup_uses_configured_token_{false};
  bool known_profile_adopted_without_pair_{false};
  esp_bd_addr_t target_device_address_{};
  bool target_device_address_configured_{false};
  std::atomic<bool> target_device_bond_refresh_pending_{true};
  std::atomic<bool> target_device_bonded_{false};
  std::vector<uint8_t> known_xgimi_wake_token_{};
  std::string hid_name_{};
  esp_hid_transport_t hid_transport_{ESP_HID_TRANSPORT_BLE};
  std::string capture_name_{"Remote"};
  std::string capture_role_{"target"};
  bool capture_name_custom_{false};
  std::string hid_descriptor_{};
  std::string identity_manufacturer_{};
  std::string identity_model_{};
  std::string identity_serial_number_{};
  std::string identity_firmware_revision_{};
  uint16_t identity_appearance_{0};
  uint8_t identity_vendor_id_source_{2};
  uint16_t identity_vendor_id_{0};
  uint16_t identity_product_id_{0};
  uint16_t identity_product_version_{0};
  esp_hidh_dev_t *hid_device_{nullptr};
  esp_hidh_dev_t *pairing_device_{nullptr};
  esp_hidh_dev_t *failed_pairing_device_{nullptr};
  uint32_t failed_pairing_cleanup_not_before_ms_{0};
  bool pair_open_pending_{false};
  bool pair_bond_cleanup_pending_{false};
  std::atomic<bool> pair_open_task_running_{false};
  bool pair_forget_pending_{false};
  bool bond_close_pending_{false};
  std::string pending_bond_address_{};
  esp_hid_transport_t pending_bond_transport_{ESP_HID_TRANSPORT_BLE};
  uint32_t pending_bond_not_before_ms_{0};
  uint32_t pair_open_not_before_ms_{0};
  uint8_t pairing_address_type_{BLE_ADDR_TYPE_PUBLIC};
  esp_hid_transport_t pairing_transport_{ESP_HID_TRANSPORT_BLE};
  bool pairing_cancelled_{false};
  bool pairing_fresh_{false};
  ClassicRefreshState classic_refresh_state_{ClassicRefreshState::IDLE};
  bool classic_discovery_active_{false};
  bool classic_descriptor_seed_attempted_{false};
  bool classic_descriptor_seed_waiting_{false};
  uint32_t classic_descriptor_seed_deadline_ms_{0};
  std::vector<KnownProfileDefinition> known_profiles_{};
  const KnownProfileDefinition *active_known_profile_{nullptr};
  std::string known_profile_id_{};
  std::string known_profile_name_{};
  std::string mapping_target_id_{};
  std::string mapping_target_name_{};
  std::vector<std::string> mapping_target_actions_{};
  std::vector<std::string> capture_action_order_{};
  std::string pairing_address_{};
  std::string pairing_name_{};
  std::string persisted_controller_address_{};
  std::string persisted_controller_name_{};
  esp_hid_transport_t persisted_controller_transport_{ESP_HID_TRANSPORT_BT};
  std::string persisted_target_address_{};
  std::string persisted_target_name_{};
  esp_hid_transport_t persisted_target_transport_{ESP_HID_TRANSPORT_BLE};
  std::string classic_pairing_passkey_{};
  std::string pair_error_{};
  std::string hidh_error_{};
  std::string hid_report_error_{};
  std::string http_username_{"esp32_remote"};
  std::string http_password_{};
  std::string basic_authorisation_{};
  std::string csrf_token_{};
  std::string boot_id_{};
  std::string reset_reason_{};
  uint32_t last_mutation_ms_{0};
  std::vector<AdvertisementCapture> advertisements_{};
  std::vector<WakeCandidateOption> wake_candidate_options_{};
  std::vector<AdvertisementCapture> pairing_advertisements_{};
  std::vector<DeviceCandidate> devices_{};
  size_t compact_device_cursor_{0};
  std::vector<ReportCapture> current_reports_{};
  std::vector<ActionTrial> trials_{};
  std::mutex mutex_{};
};

}  // namespace esphome::esp32_remote_config
