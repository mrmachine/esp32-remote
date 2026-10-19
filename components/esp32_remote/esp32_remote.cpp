#include "esp32_remote.h"
#include "esphome/components/esp32_ble/esp32_remote_mode.h"
#include "esphome/components/esp32_ble/esp32_remote_hid_client.h"
#include "esphome/components/esp32_ble/esp32_remote_input.h"

#include "esphome/core/log.h"

#include <esp_hidh_bluedroid.h>
#include <esp_hidh_api.h>
#include <esp_hidh_gattc.h>
#include <esp_heap_caps.h>
#include <esp_private/esp_hidh_private.h>
#include <esp_system.h>
#include <algorithm>
#include <cctype>
#include <cstring>

namespace esphome::esp32_remote {

static const char *const TAG = "esp32_remote";

// Live SDP adds this internal Bluedroid flag whenever the HID host requests
// authenticated and encrypted channels. A descriptor supplied through
// esp_bt_hid_host_set_info() bypasses SDP, so it must carry the equivalent
// flag itself or Harmony is opened on the unsecured HID service and rejects
// the L2CAP connection with a generic error.
static constexpr uint16_t CLASSIC_HID_SECURITY_REQUIRED = 0x8000;
static constexpr const char *CONTROLLER_PAIRING_MODE_KEY = "ctrl_pair";
static constexpr const char *CONTROLLER_ADDRESS_KEY = "ctrl_bda";

static const char *classic_hidh_status_name(int status) {
  static const char *const names[] = {
      "OK", "HID_NOT_READY", "INVALID_REPORT_ID", "TRANSACTION_NOT_SUPPORTED",
      "INVALID_PARAMETER", "HANDSHAKE_ERROR", "GENERAL_ERROR", "SDP_ERROR",
      "PROTOCOL_ERROR", "DEVICE_DATABASE_FULL", "DEVICE_TYPE_UNSUPPORTED",
      "OUT_OF_RESOURCES", "AUTHENTICATION_FAILED", "CONNECTION_HANDLE_ERROR",
      "ENCRYPTION_ERROR", "BUSY", "NO_DATA", "NEEDS_INITIALISATION",
      "NEEDS_DEINITIALISATION", "NO_CONNECTION"};
  return status >= 0 && static_cast<size_t>(status) < sizeof(names) / sizeof(names[0])
             ? names[status]
             : "UNKNOWN";
}

static bool all_zero(const uint8_t *data, size_t length) {
  return data != nullptr && length != 0 &&
         std::all_of(data, data + length, [](uint8_t value) { return value == 0; });
}

static std::string bluetooth_address(const uint8_t *address) {
  if (address == nullptr || all_zero(address, ESP_BD_ADDR_LEN))
    return {};
  char text[18];
  std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X",
                address[0], address[1], address[2], address[3], address[4], address[5]);
  return text;
}

std::string ESP32Remote::classic_input_address() const {
  return this->classic_input_bda_known_ ? bluetooth_address(this->classic_input_bda_) : std::string{};
}

std::string ESP32Remote::target_peer_address() const {
  if (!all_zero(this->peer_address_, ESP_BD_ADDR_LEN))
    return bluetooth_address(this->peer_address_);
  return this->pairing_peer_configured_ ? bluetooth_address(this->pairing_peer_address_) : std::string{};
}

// Return the standard logical action implied by a boot-keyboard or Consumer
// Control report. This is used only to resolve duplicate learned bindings. A
// user mapping still wins whenever its report is unique.
static const char *canonical_input_action(ReportType type,
                                          const std::vector<uint8_t> &data) {
  if (type == KEYBOARD && data.size() >= 3) {
    switch (data[2]) {
      case 0x28:
      case 0x58: return "cursor_enter";
      case 0x29: return "back";
      case 0x4A: return "home";
      case 0x4F: return "cursor_right";
      case 0x50: return "cursor_left";
      case 0x51: return "cursor_down";
      case 0x52: return "cursor_up";
      default: break;
    }
  }
  if (type == CONSUMER && data.size() >= 2) {
    const uint16_t usage = static_cast<uint16_t>(data[0]) |
                           (static_cast<uint16_t>(data[1]) << 8);
    switch (usage) {
      case 0x00E2: return "mute";
      case 0x00E9: return "volume_up";
      case 0x00EA: return "volume_down";
      case 0x0223: return "home";
      case 0x0224: return "back";
      default: break;
    }
  }
  return nullptr;
}

static bool contains_case_insensitive(const std::string &value, const std::string &needle) {
  if (needle.empty())
    return false;
  std::string folded_value(value);
  std::string folded_needle(needle);
  std::transform(folded_value.begin(), folded_value.end(), folded_value.begin(),
                 [](unsigned char value) { return std::tolower(value); });
  std::transform(folded_needle.begin(), folded_needle.end(), folded_needle.begin(),
                 [](unsigned char value) { return std::tolower(value); });
  return folded_value.find(folded_needle) != std::string::npos;
}


static bool runtime_text_safe(const std::string &value) {
  return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char character) {
    return character >= 0x20 && character <= 0x7E && character != '"' && character != '\\';
  });
}

static bool runtime_display_text_safe(const std::string &value) {
  return !value.empty() && std::none_of(value.begin(), value.end(), [](unsigned char character) {
    return character < 0x20 || character == 0x7F;
  });
}

class RuntimeConfigReader {
 public:
  RuntimeConfigReader(const uint8_t *data, size_t length) : data_(data), length_(length) {}

  bool bytes(uint8_t *destination, size_t length) {
    if (length > this->remaining())
      return false;
    if (destination != nullptr)
      std::memcpy(destination, this->data_ + this->offset_, length);
    this->offset_ += length;
    return true;
  }
  bool u8(uint8_t &value) { return this->bytes(&value, 1); }
  bool u16(uint16_t &value) {
    uint8_t raw[2];
    if (!this->bytes(raw, sizeof(raw)))
      return false;
    value = static_cast<uint16_t>(raw[0]) | (static_cast<uint16_t>(raw[1]) << 8);
    return true;
  }
  bool u32(uint32_t &value) {
    uint8_t raw[4];
    if (!this->bytes(raw, sizeof(raw)))
      return false;
    value = static_cast<uint32_t>(raw[0]) | (static_cast<uint32_t>(raw[1]) << 8) |
            (static_cast<uint32_t>(raw[2]) << 16) | (static_cast<uint32_t>(raw[3]) << 24);
    return true;
  }
  bool string(std::string &value, size_t maximum = 96) {
    uint8_t length;
    if (!this->u8(length) || length == 0 || length > maximum || length > this->remaining())
      return false;
    value.assign(reinterpret_cast<const char *>(this->data_ + this->offset_), length);
    this->offset_ += length;
    return value.find_first_of("\r\n\0", 0, 3) == std::string::npos;
  }
  bool optional_string(std::string &value, size_t maximum = 96) {
    uint8_t length;
    if (!this->u8(length) || length > maximum || length > this->remaining())
      return false;
    value.assign(reinterpret_cast<const char *>(this->data_ + this->offset_), length);
    this->offset_ += length;
    return value.find_first_of("\r\n\0", 0, 3) == std::string::npos;
  }
  bool vector(std::vector<uint8_t> &value, size_t maximum = 16) {
    uint8_t length;
    if (!this->u8(length) || length > maximum || length > this->remaining())
      return false;
    value.assign(this->data_ + this->offset_, this->data_ + this->offset_ + length);
    this->offset_ += length;
    return true;
  }
  bool vector16(std::vector<uint8_t> &value, size_t maximum = 884) {
    uint16_t length;
    if (!this->u16(length) || length > maximum || length > this->remaining())
      return false;
    value.assign(this->data_ + this->offset_, this->data_ + this->offset_ + length);
    this->offset_ += length;
    return true;
  }
  size_t remaining() const { return this->length_ - this->offset_; }

 protected:
  const uint8_t *data_;
  size_t length_;
  size_t offset_{0};
};

void ESP32Remote::setup() {
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  this->learner_mode_ = false;
  ESP_LOGW(TAG, "Diagnostic XGIMI pairing personality forced bridge mode");
#else
  this->learner_mode_ = esp32_remote_mode::load() == esp32_remote_mode::FirmwareMode::LEARNER;
#endif
  if (this->learner_mode_) {
    if (this->server_ != nullptr)
      this->server_->set_runtime_enabled(false);
    // Keep the bridge personality truly dormant. Loading the uploaded target
    // programmes and controller descriptor here consumed the heap which the
    // HID host needs while pairing in learner mode.
    ESP_LOGI(TAG, "Bluetooth bridge is dormant while the combined firmware is in learner mode");
    return;
  }
  target_remote::TargetRemote::setup();
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  if (this->manufacturer_characteristic_ != nullptr)
    this->manufacturer_characteristic_->set_value("Seneasy");
  if (this->model_characteristic_ != nullptr)
    this->model_characteristic_->set_value("XGIMI RC");
  if (this->serial_number_characteristic_ != nullptr)
    this->serial_number_characteristic_->set_value("20260205");
  if (this->firmware_revision_characteristic_ != nullptr)
    this->firmware_revision_characteristic_->set_value("V1.0.0");
  ESP_LOGW(TAG, "Diagnostic build applied the captured XGIMI Device Information strings");
#endif
  for (auto &action : this->actions_) {
    std::stable_sort(action.events.begin(), action.events.end(),
                     [](const ActionEvent &left, const ActionEvent &right) {
                       return left.at_ms < right.at_ms;
                     });
  }
  this->load_runtime_config_();
  this->load_controller_pairing_state_();
  if (this->exclusive_controller_pairing_ && this->server_ != nullptr)
    this->server_->set_runtime_enabled(false);
}

void ESP32Remote::loop() {
  if (this->learner_mode_)
    return;
  // A fresh Harmony pairing gets the same radio lifecycle as the learner:
  // HID host only. The target BLE personality and A2DP source are never
  // registered during this boot, rather than being torn down after use.
  if (!this->exclusive_controller_pairing_)
    target_remote::TargetRemote::loop();
  this->service_power_on_command_queue_();
  this->service_classic_input_();
  if (this->input_active_ && millis() - this->input_started_ms_ >= 5000) {
    ESP_LOGW(TAG, "Universal-remote report had no recognised release; completing it after 5 seconds");
    this->dispatch_input_release_();
  }
  if (this->controller_pairing_reboot_pending_ &&
      static_cast<int32_t>(millis() - this->controller_pairing_reboot_at_ms_) >= 0)
    esp_restart();
  {
    const std::string pending = this->take_input_action_();
    if (pending == "@power_on") {
      this->request_power_on();
      this->last_action_id_ = "power_on";
      this->last_action_source_ = "controller";
      this->last_action_sequence_++;
    } else if (pending == "@power_off") {
      this->request_immediate_power_off();
      this->last_action_id_ = "power_off";
      this->last_action_source_ = "controller";
      this->last_action_sequence_++;
    } else if (!pending.empty()) {
      this->play_action(pending, "controller");
    }
  }
  if (this->pending_operation_ != PendingOperation::NONE &&
      static_cast<int32_t>(millis() - this->pending_until_ms_) >= 0) {
    ESP_LOGW(TAG, "Physical confirmation window expired for %s", this->pending_operation_name());
    this->pending_operation_ = PendingOperation::NONE;
  }
  if (this->playing_ == nullptr)
    return;

  const uint32_t elapsed = millis() - this->action_started_ms_;
  while (this->playing_ != nullptr && this->next_event_ < this->playing_->events.size() &&
         this->playing_->events[this->next_event_].at_ms <= elapsed) {
    this->send_event_(this->playing_->events[this->next_event_]);
    this->next_event_++;
  }
  if (this->playing_ != nullptr && elapsed >= this->playing_->replay_duration_ms)
    this->release_program_();
}

void ESP32Remote::gap_event_handler(esp_gap_ble_cb_event_t event,
                                esp_ble_gap_cb_param_t *param) {
  if (!this->learner_mode_)
    target_remote::TargetRemote::gap_event_handler(event, param);
}

void ESP32Remote::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                    esp_ble_gattc_cb_param_t *param) {
  if (this->learner_mode_)
    return;
  target_remote::TargetRemote::gattc_event_handler(event, gattc_if, param);
  // esp_hidh_init also registers a BLE HID client, even for a Classic remote.
  // Its registration callback releases the initialisation task's semaphore.
  if (!esp32_remote_hid_client::owns_event(this->hidh_initialised_, this->hidh_initialising_,
                                           this->hidh_gattc_if_, event, gattc_if, param))
    return;
  esp_hidh_gattc_event_handler(event, gattc_if, param);
}

void ESP32Remote::gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                                  esp_ble_gatts_cb_param_t *param) {
  if (!this->learner_mode_)
    target_remote::TargetRemote::gatts_event_handler(event, gatts_if, param);
}

bool ESP32Remote::set_exclusive_controller_pairing_(bool enabled) {
  nvs_handle_t handle;
  if (nvs_open("esp32_remote", NVS_READWRITE, &handle) != ESP_OK)
    return false;
  esp_err_t result = nvs_set_u8(handle, CONTROLLER_PAIRING_MODE_KEY, enabled ? 1 : 0);
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK)
    this->exclusive_controller_pairing_ = enabled;
  return result == ESP_OK;
}

void ESP32Remote::load_controller_pairing_state_() {
  nvs_handle_t handle;
  if (nvs_open("esp32_remote", NVS_READONLY, &handle) != ESP_OK)
    return;
  uint8_t pairing_mode = 0;
  this->exclusive_controller_pairing_ =
      nvs_get_u8(handle, CONTROLLER_PAIRING_MODE_KEY, &pairing_mode) == ESP_OK &&
      pairing_mode != 0;
  size_t address_length = ESP_BD_ADDR_LEN;
  if (nvs_get_blob(handle, CONTROLLER_ADDRESS_KEY, this->classic_input_bda_,
                   &address_length) == ESP_OK &&
      address_length == ESP_BD_ADDR_LEN)
    this->classic_input_bda_known_ = true;
  nvs_close(handle);
  if (this->exclusive_controller_pairing_)
    ESP_LOGI(TAG, "Booted into exclusive controller-pairing mode");
}

void ESP32Remote::persist_classic_input_address_() {
  nvs_handle_t handle;
  if (nvs_open("esp32_remote", NVS_READWRITE, &handle) != ESP_OK)
    return;
  esp_err_t result = nvs_set_blob(handle, CONTROLLER_ADDRESS_KEY,
                                  this->classic_input_bda_, ESP_BD_ADDR_LEN);
  if (result == ESP_OK)
    result = nvs_set_u8(handle, CONTROLLER_PAIRING_MODE_KEY, 0);
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
  if (result != ESP_OK)
    ESP_LOGE(TAG, "Could not persist the paired universal-remote address: %s",
             esp_err_to_name(result));
}

bool ESP32Remote::install_runtime_config(const uint8_t *data, size_t length, std::string &error) {
  return this->apply_runtime_config_(data, length, error, true);
}

void ESP32Remote::load_runtime_config_() {
  // Earlier releases stored the installed bundle in esp32rc. Read it only
  // when the current namespace has no bundle, then move it after validation.
  for (const char *name : {"esp32_remote", "esp32rc"}) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open(name, NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND)
      continue;
    if (result != ESP_OK) {
      ESP_LOGE(TAG, "Could not open saved runtime configuration: %s", esp_err_to_name(result));
      return;
    }
    size_t length = 0;
    result = nvs_get_blob(handle, "runtime_cfg", nullptr, &length);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
      nvs_close(handle);
      continue;
    }
    if (result != ESP_OK || length < 16 || length > 24576) {
      nvs_close(handle);
      ESP_LOGE(TAG, "Stored runtime configuration has an invalid size or could not be read");
      return;
    }
    std::vector<uint8_t> data(length);
    result = nvs_get_blob(handle, "runtime_cfg", data.data(), &length);
    nvs_close(handle);
    if (result != ESP_OK)
      return;
    const bool migrate = std::strcmp(name, "esp32rc") == 0;
    std::string error;
    if (!this->apply_runtime_config_(data.data(), length, error, migrate)) {
      ESP_LOGE(TAG, "Stored runtime remote configuration rejected: %s", error.c_str());
      return;
    }
    if (migrate) {
      // Keep the legacy copy if saving failed; never remove the only bundle.
      if (nvs_open(name, NVS_READWRITE, &handle) == ESP_OK) {
        result = nvs_erase_key(handle, "runtime_cfg");
        if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
          result = nvs_commit(handle);
        nvs_close(handle);
        if (result != ESP_OK)
          ESP_LOGW(TAG, "Could not remove migrated legacy configuration: %s", esp_err_to_name(result));
      }
      ESP_LOGI(TAG, "Migrated installed remote configuration from esp32rc");
    }
    return;
  }
}

bool ESP32Remote::apply_runtime_config_(const uint8_t *data, size_t length, std::string &error, bool persist) {
  if (data == nullptr || length < 16 || length > 24576) {
    error = "Profile bundle must be between 16 bytes and 24 KiB";
    return false;
  }
  static const uint8_t magic_v4[8] = {'E', '3', '2', 'R', 'C', '0', '4', 0};
  static const uint8_t magic_v5[8] = {'E', '3', '2', 'R', 'C', '0', '5', 0};
  RuntimeConfigReader reader(data, length);
  uint8_t supplied_magic[8];
  if (!reader.bytes(supplied_magic, sizeof(supplied_magic))) {
    error = "Unsupported runtime profile bundle";
    return false;
  }
  const bool runtime_v5 = std::memcmp(magic_v5, supplied_magic, sizeof(magic_v5)) == 0;
  if (!runtime_v5 && std::memcmp(magic_v4, supplied_magic, sizeof(magic_v4)) != 0) {
    error = "Unsupported runtime profile bundle";
    return false;
  }
  std::string target_id;
  if (!reader.string(target_id, 64) || !runtime_text_safe(target_id)) {
    error = "Target remote ID is invalid";
    return false;
  }

  std::string identity_name;
  std::string identity_manufacturer;
  std::string identity_model;
  std::string identity_serial;
  std::string identity_firmware;
  std::vector<uint8_t> target_hid_descriptor;
  uint16_t identity_appearance = 0;
  uint8_t pnp_source = 2;
  uint16_t pnp_vendor = 0;
  uint16_t pnp_product = 0;
  uint16_t pnp_version = 0;
  uint8_t wake_strategy = 0;
  std::string wake_name;
  uint16_t wake_company_id = 0;
  std::vector<uint8_t> wake_template;
  uint8_t wake_counter_offset = 0;
  uint8_t wake_counter_width = 0;
  uint8_t wake_counter_little = 0;
  uint32_t wake_counter_step = 1;
  uint32_t wake_counter_last = 0;
  uint16_t wake_dwell_ms = 1500;
  uint16_t wake_gap_ms = 500;
  uint16_t power_on_command_delay_ms = 10000;
  this->profile_id_ = target_id;
  if (!reader.string(identity_name, 24) || !runtime_text_safe(identity_name) ||
      !reader.optional_string(identity_manufacturer, 64) ||
      !reader.optional_string(identity_model, 64) ||
      !reader.optional_string(identity_serial, 64) ||
      !reader.optional_string(identity_firmware, 64) ||
      !reader.u16(identity_appearance) || !reader.u8(pnp_source) ||
      !reader.u16(pnp_vendor) || !reader.u16(pnp_product) ||
      !reader.u16(pnp_version) || !reader.vector16(target_hid_descriptor) ||
      target_hid_descriptor.empty() || !reader.u8(wake_strategy) ||
      !reader.optional_string(wake_name, 24) || !reader.u16(wake_company_id) ||
      !reader.vector(wake_template, 29) || !reader.u8(wake_counter_offset) ||
      !reader.u8(wake_counter_width) || !reader.u8(wake_counter_little) ||
      !reader.u32(wake_counter_step) || !reader.u32(wake_counter_last) ||
      !reader.u16(wake_dwell_ms) || !reader.u16(wake_gap_ms) ||
      (runtime_v5 && !reader.u16(power_on_command_delay_ms)) ||
      power_on_command_delay_ms > 60000 ||
      (wake_strategy != 1 && wake_strategy != 2) || wake_template.empty() ||
      (wake_strategy == 2 &&
       (wake_counter_width == 0 || wake_counter_width > 4 ||
        wake_counter_offset + wake_counter_width > wake_template.size()))) {
    error = "Target remote identity or wake programme is invalid";
    return false;
  }

  uint8_t action_count;
  if (!reader.u8(action_count) || action_count == 0 || action_count > 64) {
    error = "Target remote has an invalid action count";
    return false;
  }
  if (this->playing_ != nullptr)
    this->release_program_();
  {
    std::lock_guard<std::mutex> lock(this->power_queue_mutex_);
    this->clear_power_on_command_queue_();
  }
  if (this->classic_input_device_ != nullptr)
    esp_hidh_dev_close(this->classic_input_device_);
  this->classic_input_connected_ = false;
  this->classic_input_connecting_ = false;
  this->input_active_ = false;
  this->actions_.clear();
  this->input_bindings_.clear();
  std::vector<ActionProgram> &actions = this->actions_;
  actions.reserve(action_count);
  for (uint8_t index = 0; index < action_count; index++) {
    ActionProgram action;
    uint8_t event_count;
    if (!reader.string(action.id, 80) || !runtime_text_safe(action.id) ||
        !reader.string(action.name, 80) || !runtime_display_text_safe(action.name) ||
        !reader.u32(action.replay_duration_ms) ||
        action.replay_duration_ms > 15000 || !reader.u8(event_count) ||
        event_count == 0 || event_count > 32) {
      error = "Target remote contains an invalid action program";
      return false;
    }
    if (std::any_of(actions.begin(), actions.end(), [&](const ActionProgram &item) { return item.id == action.id; })) {
      error = "Target remote contains duplicate action variants";
      return false;
    }
    action.events.reserve(event_count);
    for (uint8_t event_index = 0; event_index < event_count; event_index++) {
      ActionEvent event;
      uint8_t type;
      if (!reader.u32(event.at_ms) || event.at_ms > action.replay_duration_ms ||
          !reader.u8(type) || (type != KEYBOARD && type != CONSUMER) ||
          !reader.u8(event.report_id) || !reader.vector(event.data) ||
          (type == KEYBOARD && event.data.size() != 8) ||
          (type == CONSUMER && event.data.size() != 6)) {
        error = "Target remote contains an invalid HID report";
        return false;
      }
      event.report_type = static_cast<ReportType>(type);
      action.events.push_back(std::move(event));
    }
    std::stable_sort(action.events.begin(), action.events.end(),
                     [](const ActionEvent &left, const ActionEvent &right) { return left.at_ms < right.at_ms; });
    actions.push_back(std::move(action));
  }

  std::string controller_name;
  if (!reader.string(controller_name, 80) || !runtime_text_safe(controller_name)) {
    error = "Universal remote identity is invalid";
    return false;
  }
  std::vector<uint8_t> controller_descriptor;
  uint16_t descriptor_length;
  if (!reader.u16(descriptor_length) || descriptor_length == 0 ||
      descriptor_length > BTHH_MAX_DSC_LEN || descriptor_length > reader.remaining()) {
    error = "Universal remote HID descriptor is invalid";
    return false;
  }
  controller_descriptor.resize(descriptor_length);
  if (!reader.bytes(controller_descriptor.data(), descriptor_length)) {
    error = "Universal remote HID descriptor is truncated";
    return false;
  }
  uint8_t binding_count;
  if (!reader.u8(binding_count) || binding_count > 128) {
    error = "Universal remote binding count is invalid";
    return false;
  }
  std::vector<InputBinding> &bindings = this->input_bindings_;
  bindings.reserve(binding_count);
  for (uint8_t index = 0; index < binding_count; index++) {
    InputBinding binding;
    uint8_t type;
    if (!reader.string(binding.action, 64) || !runtime_text_safe(binding.action) ||
        !reader.string(binding.variant, 16) || !runtime_text_safe(binding.variant) ||
        !reader.u8(type) || type < KEYBOARD || type > RAW || !reader.u8(binding.report_id) ||
        !reader.vector(binding.first_data) || binding.first_data.empty() ||
        !reader.vector(binding.alternate_data) || !reader.vector(binding.release_data) ||
        !reader.string(binding.target_action, 80) ||
        !runtime_text_safe(binding.target_action)) {
      error = "Universal remote contains an invalid binding";
      return false;
    }
    binding.report_type = static_cast<ReportType>(type);
    binding.source_profile = controller_name;
    const bool power_command = binding.target_action == "@power_on" ||
                               binding.target_action == "@power_off";
    if (!power_command &&
        std::none_of(actions.begin(), actions.end(),
                     [&](const ActionProgram &action) { return action.id == binding.target_action; })) {
      error = "Universal-remote mapping refers to a missing target action";
      return false;
    }
    bindings.push_back(std::move(binding));
  }
  if (reader.remaining() != 0) {
    error = "Runtime profile bundle contains trailing data";
    return false;
  }

  this->original_remote_name_ = identity_name;
  this->set_target_appearance(identity_appearance);

  // A runtime bundle generated by the combined learner contains the token
  // captured while the original remote was still paired to the target. It
  // supersedes the optional build-time migration token.
  this->set_prefer_configured_wake_token(false);
  // Keep the compiled ESP32 REMOTE address, advertised name and Device
  // Information strings. Publish only the target PnP tuple so Android can
  // select the target-specific key layout for the captured HID reports.
  if (this->pnp_id_characteristic_ != nullptr) {
    this->pnp_id_characteristic_->set_value(
        {pnp_source, static_cast<uint8_t>(pnp_vendor & 0xFF),
         static_cast<uint8_t>(pnp_vendor >> 8),
         static_cast<uint8_t>(pnp_product & 0xFF),
         static_cast<uint8_t>(pnp_product >> 8),
         static_cast<uint8_t>(pnp_version & 0xFF),
         static_cast<uint8_t>(pnp_version >> 8)});
  }
  if (this->hid_descriptor_characteristic_ != nullptr)
    this->hid_descriptor_characteristic_->set_value(std::move(target_hid_descriptor));
  this->configure_wake_program(wake_strategy, wake_name, wake_company_id,
                               wake_template, wake_counter_offset,
                               wake_counter_width, wake_counter_little != 0,
                               wake_counter_step, wake_counter_last,
                               wake_dwell_ms, wake_gap_ms);
  this->set_power_on_command_delay_ms(power_on_command_delay_ms);
  this->restore_pairing_advertisement_();
  ESP_LOGI(TAG,
           "Applied target reports, wake programme and PnP %04X:%04X:%04X for '%s'; retained native ESP32 REMOTE address and name",
           pnp_vendor, pnp_product, pnp_version, identity_name.c_str());

  if (persist) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open("esp32_remote", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
      result = nvs_set_blob(handle, "runtime_cfg", data, length);
      if (result == ESP_OK)
        result = nvs_commit(handle);
      nvs_close(handle);
    }
    if (result != ESP_OK) {
      error = "Could not save the remote configuration";
      return false;
    }
  }

  this->classic_input_name_ = std::move(controller_name);
  this->classic_input_descriptor_ = std::move(controller_descriptor);
  this->classic_input_descriptor_seeded_ = false;
  this->classic_input_descriptor_seed_pending_ = false;
  this->classic_input_descriptor_seed_deadline_ms_ = 0;
  this->next_classic_discovery_ms_ = millis() + 250;
  this->uploaded_config_active_ = true;
  ESP_LOGI(TAG, "Installed runtime remotes: %u actions, %u universal-remote bindings",
           static_cast<unsigned>(this->actions_.size()), static_cast<unsigned>(this->input_bindings_.size()));
  return true;
}

std::vector<std::string> ESP32Remote::action_ids() const {
  std::vector<std::string> result;
  result.reserve(this->actions_.size());
  for (const auto &action : this->actions_)
    result.push_back(action.id);
  return result;
}

std::vector<std::string> ESP32Remote::action_names() const {
  std::vector<std::string> result;
  result.reserve(this->actions_.size());
  for (const auto &action : this->actions_)
    result.push_back(action.name.empty() ? action.id : action.name);
  return result;
}

bool ESP32Remote::request_pairing_confirmation() {
  if (this->pending_operation_ != PendingOperation::NONE)
    return this->pending_operation_ == PendingOperation::PAIRING;
  if (this->classic_input_connecting_ && !this->classic_input_known())
    return false;
  this->pending_operation_ = PendingOperation::PAIRING;
  this->pending_until_ms_ = millis() + 30000;
  ESP_LOGW(TAG, "Pairing requested; press the ESP32 confirmation button within 30 seconds to confirm");
  return true;
}

bool ESP32Remote::request_bond_deletion_confirmation() {
  if (this->pending_operation_ != PendingOperation::NONE)
    return this->pending_operation_ == PendingOperation::DELETE_BONDS;
  if (this->classic_input_connecting_ && !this->classic_input_known())
    return false;
  this->pending_operation_ = PendingOperation::DELETE_BONDS;
  this->pending_until_ms_ = millis() + 30000;
  ESP_LOGW(TAG, "Bond deletion requested; press the ESP32 confirmation button within 30 seconds to confirm");
  return true;
}

bool ESP32Remote::request_controller_bond_deletion_confirmation() {
  if (this->pending_operation_ != PendingOperation::NONE)
    return this->pending_operation_ == PendingOperation::DELETE_CONTROLLER_BOND;
  if (this->classic_input_connecting_ && !this->classic_input_known())
    return false;
  if (!this->classic_input_bda_known_ && this->classic_input_device_ == nullptr)
    return false;
  this->pending_operation_ = PendingOperation::DELETE_CONTROLLER_BOND;
  this->pending_until_ms_ = millis() + 30000;
  ESP_LOGW(TAG, "Universal-remote unpair requested; press the ESP32 confirmation button within 30 seconds to confirm");
  return true;
}

bool ESP32Remote::confirm_pending_operation() {
  if (this->pending_operation_ == PendingOperation::NONE ||
      static_cast<int32_t>(millis() - this->pending_until_ms_) >= 0) {
    this->pending_operation_ = PendingOperation::NONE;
    return false;
  }
  const PendingOperation operation = this->pending_operation_;
  this->pending_operation_ = PendingOperation::NONE;
  if (operation == PendingOperation::PAIRING)
    this->start_pairing_mode();
  else if (operation == PendingOperation::DELETE_BONDS)
    this->clear_bonds();
  else if (operation == PendingOperation::DELETE_CONTROLLER_BOND)
    this->forget_classic_input();
  return true;
}

const char *ESP32Remote::pending_operation_name() const {
  if (this->pending_operation_ == PendingOperation::PAIRING)
    return "pairing";
  if (this->pending_operation_ == PendingOperation::DELETE_BONDS)
    return "bond deletion";
  if (this->pending_operation_ == PendingOperation::DELETE_CONTROLLER_BOND)
    return "universal-remote unpair";
  return "none";
}

uint32_t ESP32Remote::pending_seconds_remaining() const {
  if (this->pending_operation_ == PendingOperation::NONE ||
      static_cast<int32_t>(millis() - this->pending_until_ms_) >= 0)
    return 0;
  return (this->pending_until_ms_ - millis() + 999) / 1000;
}

void ESP32Remote::dump_config() {
  target_remote::TargetRemote::dump_config();
  ESP_LOGCONFIG(TAG,
                "ESP32 REMOTE runtime:\n"
                "  Profile: %s (%s)\n"
                "  Compiled action variants: %u\n"
                "  Classic HID input bindings: %u\n"
                "  Classic HID universal remote: %s",
                this->profile_name_.c_str(), this->profile_id_.c_str(),
                static_cast<unsigned>(this->actions_.size()),
                static_cast<unsigned>(this->input_bindings_.size()),
                this->classic_input_name_.empty() ? "disabled" : this->classic_input_name_.c_str());
}

void ESP32Remote::add_action_event(const std::string &action_id,
                               const std::string &action_name,
                               uint32_t replay_duration_ms, uint32_t at_ms,
                               ReportType report_type, uint8_t report_id,
                               const std::vector<uint8_t> &data) {
  ActionProgram *action = this->find_action_(action_id);
  if (action == nullptr) {
    this->actions_.push_back({action_id, action_name, replay_duration_ms, {}});
    action = &this->actions_.back();
  }
  action->name = action_name;
  action->replay_duration_ms = std::max(action->replay_duration_ms, replay_duration_ms);
  action->events.push_back({at_ms, report_type, report_id, data});
}

void ESP32Remote::add_input_binding(const std::string &source_profile,
                                const std::string &action, const std::string &variant,
                                ReportType report_type, uint8_t report_id,
                                const std::vector<uint8_t> &first_data,
                                const std::vector<uint8_t> &alternate_data,
                                const std::vector<uint8_t> &release_data,
                                const std::string &target_action) {
  this->input_bindings_.push_back({source_profile, action, variant, report_type, report_id,
                                   first_data, alternate_data, release_data, target_action});
}

void ESP32Remote::hidh_callback_(void *arg, esp_event_base_t, int32_t id, void *event_data) {
  auto *self = static_cast<ESP32Remote *>(arg);
  if (self != nullptr)
    self->handle_hidh_event_(static_cast<esp_hidh_event_t>(id),
                             static_cast<esp_hidh_event_data_t *>(event_data));
}

void ESP32Remote::hidh_init_task_(void *arg) {
  auto *self = static_cast<ESP32Remote *>(arg);
  if (self != nullptr)
    self->initialise_hidh_();
  vTaskDelete(nullptr);
}

void ESP32Remote::initialise_hidh_() {
  esp_hidh_config_t config{};
  config.callback = &ESP32Remote::hidh_callback_;
  config.callback_arg = this;
  config.event_stack_size = 4096;
  const esp_err_t result = esp_hidh_init(&config);
  this->hidh_initialised_ = result == ESP_OK;
  this->hidh_initialising_ = false;
  if (result == ESP_OK) {
    esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    if (this->classic_input_bda_known_ && !this->classic_input_descriptor_.empty()) {
      if (this->seed_classic_input_descriptor_())
        ESP_LOGI(TAG, "Preloaded the captured Classic HID descriptor for inbound universal-remote reconnect");
      else
        ESP_LOGW(TAG, "Could not preload the captured Classic HID descriptor");
    }
  }
  this->next_classic_discovery_ms_ = millis() + 250;
  if (result != ESP_OK)
    ESP_LOGE(TAG, "Classic HID host initialisation failed: %s", esp_err_to_name(result));
}

bool ESP32Remote::seed_classic_input_descriptor_() {
  if (this->classic_input_descriptor_.empty())
    return true;
  if (this->classic_input_descriptor_.size() > BTHH_MAX_DSC_LEN)
    return false;

  esp_hidh_hid_info_t info{};
  info.attr_mask = ESP_HIDH_DEV_ATTR_VIRTUAL_CABLE |
                   ESP_HIDH_DEV_ATTR_NORMALLY_CONNECTABLE |
                   ESP_HIDH_DEV_ATTR_RECONNECT_INITIATE |
                   CLASSIC_HID_SECURITY_REQUIRED;
  info.sub_class = 0x40;  // Keyboard subclass; Harmony also sends Consumer reports.
  info.app_id = ESP_HIDH_APP_ID_KEYBOARD;
  info.vendor_id = 0xFFFF;
  info.product_id = 0;
  info.version = 0;
  info.ctry_code = 0;
  info.dl_len = static_cast<int>(this->classic_input_descriptor_.size());
  std::memcpy(info.dsc_list, this->classic_input_descriptor_.data(),
              this->classic_input_descriptor_.size());
  const esp_err_t result = esp_bt_hid_host_set_info(this->classic_input_bda_, &info);
  if (result != ESP_OK) {
    ESP_LOGE(TAG, "Could not install captured universal-remote HID descriptor: %s",
             esp_err_to_name(result));
    return false;
  }
  this->classic_input_descriptor_seed_pending_ = true;
  // set_info is asynchronous: allow BTA_HhAddDev to finish assigning the HID
  // handle before esp_hidh_dev_open asks the lower stack to use it.
  this->classic_input_descriptor_seed_deadline_ms_ = millis() + 1500;
  ESP_LOGI(TAG, "Installing captured %u-byte HID descriptor for %s; live SDP will be skipped",
           static_cast<unsigned>(this->classic_input_descriptor_.size()),
           this->classic_input_name_.c_str());
  return true;
}

bool ESP32Remote::request_classic_input_pairing() {
  if (this->pending_operation_ != PendingOperation::NONE)
    return false;
  if (this->input_bindings_.empty() || this->classic_input_name_.empty())
    return false;
  if (this->classic_input_connected_)
    return true;
  if (!this->exclusive_controller_pairing_) {
    if (!this->set_exclusive_controller_pairing_(true))
      return false;
    this->controller_pairing_reboot_pending_ = true;
    this->controller_pairing_reboot_at_ms_ = millis() + 1200;
    ESP_LOGI(TAG, "Restarting into exclusive controller-pairing mode");
    return true;
  }
  // A2DP source initialisation selects NoInputNoOutput for speaker pairing.
  // Restore the computer-host security personality required by HID keyboards
  // before looking for a Harmony or other Classic controller.
  esp_bt_io_cap_t io_capability = ESP_BT_IO_CAP_OUT;
  esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &io_capability,
                                sizeof(io_capability));
  esp_bt_pin_code_t pin{};
  esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_VARIABLE, 0, pin);
  // Match the learner: remain connectable for an already bonded controller,
  // but do not advertise the ESP32 as a second Classic discovery candidate.
  esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
  {
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    this->classic_input_error_.clear();
    this->classic_input_pairing_code_.clear();
  }
  // Mirror the learner's proven Classic HID path: perform a plain general
  // inquiry and open the matching device immediately. If this exact address is
  // still bonded from learner mode, clear that one-sided key before fresh SDP.
  this->classic_input_reset_bond_pending_ = false;
  this->classic_input_reset_bond_deadline_ms_ = 0;
  this->classic_input_recovered_bond_ = false;
  this->classic_input_retrying_after_bond_failure_ = false;
  this->classic_input_open_started_ms_ = 0;
  this->classic_input_bond_lookup_pending_ = false;
  this->classic_input_bond_lookup_active_ = false;
  this->classic_input_bond_lookup_in_flight_ = false;
  this->classic_input_discovering_ = false;
  this->classic_input_scan_result_count_ = 0;
  this->classic_input_scan_attempt_count_ = 0;
  this->classic_input_scan_started_count_ = 0;
  this->classic_input_scan_last_error_ = ESP_OK;
  this->classic_input_discovery_requested_ = true;
  this->classic_input_discovery_until_ms_ = millis() + 30000;
  this->next_classic_discovery_ms_ = millis();
  this->exclusive_controller_pairing_started_ = true;
  ESP_LOGI(TAG, "Universal-remote discovery requested for %s", this->classic_input_name_.c_str());
  return true;
}

bool ESP32Remote::classic_input_address_is_bonded_(const uint8_t *address) const {
  if (address == nullptr)
    return false;
  int count = std::max(0, std::min(esp_bt_gap_get_bond_device_num(), 16));
  if (count == 0)
    return false;
  esp_bd_addr_t bonds[16]{};
  int loaded = count;
  if (esp_bt_gap_get_bond_device_list(&loaded, bonds) != ESP_OK)
    return false;
  for (int index = 0; index < loaded; index++) {
    if (std::memcmp(bonds[index], address, ESP_BD_ADDR_LEN) == 0)
      return true;
  }
  return false;
}

bool ESP32Remote::forget_classic_input() {
  if (!this->classic_input_bda_known_ && this->classic_input_device_ == nullptr)
    return false;
  const bool was_discovering = this->classic_input_discovering_;
  this->classic_input_discovery_requested_ = false;
  this->classic_input_discovering_ = false;
  this->classic_input_match_pending_ = false;
  this->classic_input_open_started_ms_ = 0;
  this->classic_input_bond_lookup_pending_ = false;
  this->classic_input_bond_lookup_active_ = false;
  this->classic_input_bond_lookup_in_flight_ = false;
  this->classic_input_recovered_bond_ = false;
  this->classic_input_retrying_after_bond_failure_ = false;
  if (was_discovering)
    esp_bt_gap_cancel_discovery();
  if (this->classic_input_device_ != nullptr) {
    esp_hidh_dev_close(this->classic_input_device_);
    this->classic_input_device_ = nullptr;
  }
  if (this->classic_input_bda_known_)
    esp_bt_gap_remove_bond_device(this->classic_input_bda_);
  nvs_handle_t handle;
  if (nvs_open("esp32_remote", NVS_READWRITE, &handle) == ESP_OK) {
    nvs_erase_key(handle, CONTROLLER_ADDRESS_KEY);
    nvs_set_u8(handle, CONTROLLER_PAIRING_MODE_KEY, 0);
    nvs_commit(handle);
    nvs_close(handle);
  }
  this->classic_input_connected_ = false;
  this->classic_input_connecting_ = false;
  this->classic_input_bda_known_ = false;
  this->classic_input_reset_bond_pending_ = false;
  this->classic_input_reset_bond_deadline_ms_ = 0;
  this->classic_input_scan_result_count_ = 0;
  if (this->exclusive_controller_pairing_) {
    this->controller_pairing_reboot_pending_ = true;
    this->controller_pairing_reboot_at_ms_ = millis() + 800;
  }
  {
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    this->classic_input_error_.clear();
    this->classic_input_pairing_code_.clear();
  }
  ESP_LOGI(TAG, "Universal-remote bond removed");
  return true;
}

void ESP32Remote::service_classic_input_() {
  if (this->input_bindings_.empty() || this->classic_input_name_.empty())
    return;
  // Register the HID host before optional A2DP. Both profiles use the shared
  // Classic Bluetooth SDP client, and the learner's proven-good order is HID
  // first. Initialising lazily only after Find/pair let A2DP claim resources
  // first and could make Harmony's descriptor query fail with SDP_ERROR.
  if (!this->hidh_initialised_ && !this->hidh_initialising_ && this->ble_ != nullptr &&
      this->ble_->is_active()) {
    this->hidh_initialising_ = true;
    if (xTaskCreate(&ESP32Remote::hidh_init_task_, "esp32_remote_input", 4096, this, 1, nullptr) != pdPASS) {
      this->hidh_initialising_ = false;
      this->next_classic_discovery_ms_ = millis() + 5000;
    }
    return;
  }
  if (!this->exclusive_controller_pairing_ && this->hidh_initialised_ &&
      this->classic_input_bda_known_ && !this->classic_input_descriptor_.empty() &&
      !this->classic_input_descriptor_seeded_) {
    if (!this->classic_input_descriptor_seed_pending_) {
      if (!this->seed_classic_input_descriptor_()) {
        std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
        this->classic_input_error_ =
            "The captured universal-remote HID descriptor could not be preloaded.";
      }
      return;
    }
    if (static_cast<int32_t>(millis() -
                             this->classic_input_descriptor_seed_deadline_ms_.load()) < 0)
      return;
    this->classic_input_descriptor_seed_pending_ = false;
    this->classic_input_descriptor_seeded_ = true;
    ESP_LOGI(TAG, "Captured Classic HID descriptor is ready for inbound reconnect");
  }
  if (!this->exclusive_controller_pairing_ &&
      !this->normal_controller_reconnect_started_ &&
      !this->classic_input_bda_known_ && this->hidh_initialised_) {
    this->normal_controller_reconnect_started_ = true;
    int bond_count = std::max(0, std::min(esp_bt_gap_get_bond_device_num(), 8));
    if (bond_count > 0) {
      int loaded = bond_count;
      if (esp_bt_gap_get_bond_device_list(
              &loaded, reinterpret_cast<esp_bd_addr_t *>(
                           this->classic_input_bond_candidates_)) == ESP_OK &&
          loaded > 0) {
        if (loaded == 1) {
          std::memcpy(this->classic_input_bda_, this->classic_input_bond_candidates_[0],
                      ESP_BD_ADDR_LEN);
          this->classic_input_bda_known_ = true;
          this->classic_input_recovered_bond_ = true;
          this->persist_classic_input_address_();
          ESP_LOGI(TAG, "Recovered the only saved Classic Bluetooth bond; waiting for the universal remote to reconnect");
        } else {
          this->classic_input_discovery_requested_ = true;
          this->classic_input_discovery_until_ms_ = millis() + 15000;
          this->classic_input_bond_lookup_pending_ = true;
          ESP_LOGI(TAG, "Looking for universal remote among %d saved Classic Bluetooth bonds", loaded);
        }
      }
    }
  }
  if (this->exclusive_controller_pairing_ &&
      !this->exclusive_controller_pairing_started_ &&
      !this->classic_input_discovery_requested_ &&
      this->classic_input_error().empty()) {
    this->request_classic_input_pairing();
    return;
  }
  if (!this->exclusive_controller_pairing_ &&
      !this->normal_controller_reconnect_started_ &&
      this->classic_input_bda_known_ && this->hidh_initialised_) {
    this->normal_controller_reconnect_started_ = true;
    if (this->classic_input_address_is_bonded_(this->classic_input_bda_)) {
      ESP_LOGI(TAG, "Waiting for the saved Classic HID universal remote to reconnect");
    } else {
      this->classic_input_bda_known_ = false;
      ESP_LOGI(TAG, "Saved universal-remote address has no matching Bluetooth bond");
    }
  }
  if (this->classic_input_connecting_ && this->classic_input_open_started_ms_ != 0 &&
      millis() - this->classic_input_open_started_ms_.load() >= 20000) {
    esp_hidh_dev_t *timed_out_device = this->classic_input_device_;
    this->classic_input_device_ = nullptr;
    this->classic_input_connecting_ = false;
    this->classic_input_discovery_requested_ = false;
    this->classic_input_open_started_ms_ = 0;
    this->classic_input_audio_safe_after_ms_ = millis() + 5000;
    {
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      const bool saved_reconnect = !this->exclusive_controller_pairing_ &&
          this->classic_input_bda_known_ && this->classic_input_descriptor_seeded_ &&
          this->classic_input_address_is_bonded_(this->classic_input_bda_);
      if (!saved_reconnect)
        this->classic_input_error_ =
            "The HID connection timed out. Put the universal remote back into pairing mode and retry.";
      this->classic_input_pairing_code_.clear();
    }
    if (timed_out_device != nullptr)
      esp_hidh_dev_close(timed_out_device);
    return;
  }
  // Let the bonded universal remote initiate reconnects. An outgoing open
  // here can collide with its incoming HID control channel and lose startup.
  if (!this->classic_input_discovery_requested_)
    return;
  if (static_cast<int32_t>(millis() - this->classic_input_discovery_until_ms_.load()) >= 0) {
    this->classic_input_discovery_requested_ = false;
    if (this->classic_input_discovering_)
      esp_bt_gap_cancel_discovery();
    this->classic_input_discovering_ = false;
    this->classic_input_bond_lookup_pending_ = false;
    this->classic_input_bond_lookup_active_ = false;
    this->classic_input_bond_lookup_in_flight_ = false;
    const unsigned result_count =
        static_cast<unsigned>(this->classic_input_scan_result_count_.load());
    const unsigned started_count =
        static_cast<unsigned>(this->classic_input_scan_started_count_.load());
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    if (started_count == 0) {
      char message[180];
      std::snprintf(message, sizeof(message),
                    "Classic Bluetooth discovery could not start (error %s). Retry once; audio will be paused first.",
                    esp_err_to_name(this->classic_input_scan_last_error_.load()));
      this->classic_input_error_ = message;
    } else if (result_count == 0) {
      this->classic_input_error_ =
          "No saved Harmony pairing was reachable and no new Classic Bluetooth devices were seen. Keep the Harmony Windows PC Activity pairing screen open, then retry.";
    } else {
      this->classic_input_error_ =
          "The configured universal remote was not advertised. Put the Harmony Windows PC Activity back into pairing mode, then retry.";
    }
    return;
  }
  if (!this->hidh_initialised_ || this->classic_input_connected_ ||
      this->classic_input_connecting_)
    return;
  if (this->classic_input_match_pending_) {
    if (this->classic_input_reset_bond_pending_) {
      if (static_cast<int32_t>(millis() -
                               this->classic_input_reset_bond_deadline_ms_.load()) < 0)
        return;
      if (this->classic_input_address_is_bonded_(this->classic_input_bda_)) {
        this->classic_input_reset_bond_pending_ = false;
        this->classic_input_match_pending_ = false;
        this->classic_input_discovery_requested_ = false;
        std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
        this->classic_input_error_ =
            "The ESP32 could not clear its stale universal remote pairing. Select Unpair, then retry.";
        return;
      }
      this->classic_input_reset_bond_pending_ = false;
    }
    // The learner already captured the controller's complete HID report
    // descriptor. Install it into Bluedroid before opening the device so the
    // host can skip Harmony's unreliable live SDP query.
    if (!this->exclusive_controller_pairing_ &&
        !this->classic_input_descriptor_.empty() &&
        !this->classic_input_descriptor_seeded_) {
      if (!this->classic_input_descriptor_seed_pending_) {
        if (!this->seed_classic_input_descriptor_()) {
          this->classic_input_match_pending_ = false;
          this->classic_input_discovery_requested_ = false;
          std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
          this->classic_input_error_ =
              "The captured universal-remote HID descriptor could not be installed. Upload the universal remote again and retry.";
          return;
        }
        return;
      }
      if (static_cast<int32_t>(millis() -
                               this->classic_input_descriptor_seed_deadline_ms_.load()) < 0)
        return;
      this->classic_input_descriptor_seed_pending_ = false;
      this->classic_input_descriptor_seeded_ = true;
    }

    this->classic_input_match_pending_ = false;
    this->classic_input_connecting_ = true;
    this->classic_input_open_started_ms_ = millis();
    ESP_LOGI(TAG, "Opening Classic HID universal remote%s",
             this->classic_input_descriptor_seeded_
                 ? " with captured descriptor (bonded reconnect)"
                 : " with live SDP (exclusive pairing mode)");
    ESP_LOGI(TAG, "Universal-remote open heap: %u bytes free, %u-byte largest block",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    esp_hidh_dev_t *device =
        esp_hidh_dev_open(this->classic_input_bda_, ESP_HID_TRANSPORT_BT, 0);
    if (device != nullptr) {
      this->classic_input_device_ = device;
    } else {
      this->classic_input_open_started_ms_ = 0;
      this->classic_input_connecting_ = false;
      this->classic_input_discovering_ = false;
      this->classic_input_discovery_requested_ = false;
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_ =
          "Could not open the Classic Bluetooth HID connection. Keep the universal remote in pairing mode and retry.";
    }
    return;
  }

  if (this->classic_input_bond_lookup_pending_.exchange(false)) {
    int count = esp_bt_gap_get_bond_device_num();
    count = std::max(0, std::min(count, 8));
    if (count > 0) {
      int loaded = count;
      const esp_err_t result = esp_bt_gap_get_bond_device_list(
          &loaded, reinterpret_cast<esp_bd_addr_t *>(
                       this->classic_input_bond_candidates_));
      count = result == ESP_OK ? std::max(0, std::min(loaded, 8)) : 0;
    }
    this->classic_input_bond_lookup_count_ = static_cast<uint8_t>(count);
    this->classic_input_bond_lookup_index_ = 0;
    this->classic_input_bond_lookup_in_flight_ = false;
    this->classic_input_bond_lookup_active_ = count > 0;
    this->next_classic_discovery_ms_ = millis();
    ESP_LOGI(TAG, "Checking %d saved Classic Bluetooth bond(s) for the controller", count);
  }

  if (this->classic_input_bond_lookup_active_) {
    if (this->classic_input_bond_lookup_in_flight_) {
      if (static_cast<int32_t>(millis() -
                               this->classic_input_bond_lookup_deadline_ms_.load()) < 0)
        return;
      this->classic_input_bond_lookup_in_flight_ = false;
      this->classic_input_bond_lookup_index_++;
      this->next_classic_discovery_ms_ = millis() + 100;
    }
    const uint8_t index = this->classic_input_bond_lookup_index_;
    if (index >= this->classic_input_bond_lookup_count_) {
      this->classic_input_bond_lookup_active_ = false;
      this->next_classic_discovery_ms_ = millis() + 100;
    } else {
      if (static_cast<int32_t>(millis() - this->next_classic_discovery_ms_) < 0)
        return;
      const esp_err_t result = esp_bt_gap_read_remote_name(
          this->classic_input_bond_candidates_[index]);
      if (result == ESP_OK) {
        this->classic_input_bond_lookup_in_flight_ = true;
        this->classic_input_bond_lookup_deadline_ms_ = millis() + 2500;
      } else {
        this->classic_input_bond_lookup_index_++;
        this->next_classic_discovery_ms_ = millis() + 100;
      }
      return;
    }
  }

  if (static_cast<int32_t>(millis() - this->next_classic_discovery_ms_) < 0)
    return;
  // Use the learner's general-inquiry parameters verbatim.
  const esp_err_t result =
      esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 0x08, 0);
  this->classic_input_scan_attempt_count_++;
  this->classic_input_scan_last_error_ = result;
  this->classic_input_discovering_ = result == ESP_OK;
  if (result == ESP_OK) {
    this->classic_input_scan_started_count_++;
    this->next_classic_discovery_ms_ = millis() + 13000;
  } else {
    if (result == ESP_ERR_INVALID_STATE)
      esp_bt_gap_cancel_discovery();
    this->next_classic_discovery_ms_ =
        millis() + (result == ESP_ERR_INVALID_STATE ? 300 : 1500);
    ESP_LOGW(TAG, "Could not start universal-remote discovery: %s", esp_err_to_name(result));
  }
}

void ESP32Remote::bt_gap_event_handler(esp_bt_gap_cb_event_t event,
                                   esp_bt_gap_cb_param_t *param) {
  if (this->learner_mode_)
    return;
  if (event == ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT &&
      this->classic_input_reset_bond_pending_ &&
      std::memcmp(param->remove_bond_dev_cmpl.bda, this->classic_input_bda_,
                  ESP_BD_ADDR_LEN) == 0) {
    if (param->remove_bond_dev_cmpl.status == ESP_BT_STATUS_SUCCESS) {
      // Keep the matched open gated briefly after NVS confirms deletion so the
      // security database and SDP client have both returned to an idle state.
      this->classic_input_reset_bond_deadline_ms_ = millis() + 150;
      ESP_LOGI(TAG, "Stale Classic HID universal remote bond cleared; continuing fresh pairing");
    } else {
      this->classic_input_reset_bond_pending_ = false;
      this->classic_input_match_pending_ = false;
      this->classic_input_discovery_requested_ = false;
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_ =
          "The ESP32 could not clear its stale universal remote pairing. Select Unpair, then retry.";
    }
    return;
  }
  if (event == ESP_BT_GAP_READ_REMOTE_NAME_EVT &&
      this->classic_input_discovery_requested_ &&
      this->classic_input_bond_lookup_active_ &&
      this->classic_input_bond_lookup_in_flight_) {
    this->classic_input_bond_lookup_in_flight_ = false;
    const char *name = reinterpret_cast<const char *>(param->read_rmt_name.rmt_name);
    if (param->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS && name != nullptr &&
        contains_case_insensitive(name, this->classic_input_name_)) {
      std::memcpy(this->classic_input_bda_, param->read_rmt_name.bda, ESP_BD_ADDR_LEN);
      this->classic_input_bda_known_ = true;
      this->classic_input_recovered_bond_ = true;
      this->classic_input_bond_lookup_active_ = false;
      this->classic_input_match_pending_ = true;
      this->next_classic_discovery_ms_ = millis();
      this->persist_classic_input_address_();
      ESP_LOGI(TAG, "Recovered saved Classic HID universal remote bond '%s'", name);
    } else {
      this->classic_input_bond_lookup_index_++;
      this->next_classic_discovery_ms_ = millis() + 100;
    }
    return;
  }
  if (event == ESP_BT_GAP_KEY_NOTIF_EVT) {
    char passkey[7];
    std::snprintf(passkey, sizeof(passkey), "%06u",
                  static_cast<unsigned>(param->key_notif.passkey));
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    this->classic_input_pairing_code_ = passkey;
    this->classic_input_error_.clear();
    ESP_LOGI(TAG, "Classic HID pairing code: %s", passkey);
    return;
  }
  if (event == ESP_BT_GAP_PIN_REQ_EVT) {
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    this->classic_input_pairing_code_ = param->pin_req.min_16_digit
                                           ? "0000000000000000"
                                           : "1234";
    return;
  }
  if (event == ESP_BT_GAP_AUTH_CMPL_EVT) {
    if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_.clear();
      this->classic_input_pairing_code_.clear();
      this->classic_input_retrying_after_bond_failure_ = false;
      ESP_LOGI(TAG, "Classic HID universal remote authenticated");
    } else if (this->classic_input_recovered_bond_.exchange(false)) {
      // Harmony may retain only one side of an old learner pairing. Remove the
      // ESP32 side and continue with a genuinely fresh inquiry in the same run.
      esp_bt_gap_remove_bond_device(this->classic_input_bda_);
      this->classic_input_bda_known_ = false;
      this->classic_input_connecting_ = false;
      this->classic_input_reset_bond_pending_ = true;
      this->classic_input_retrying_after_bond_failure_ = true;
      this->next_classic_discovery_ms_ = millis() + 500;
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_.clear();
      this->classic_input_pairing_code_.clear();
      ESP_LOGI(TAG, "Saved universal-remote bond was stale; continuing with fresh discovery");
    } else {
      char message[180];
      std::snprintf(message, sizeof(message),
                    "Universal-remote authentication failed (status 0x%03X). Put Harmony back into pairing mode and retry.",
                    static_cast<unsigned>(param->auth_cmpl.stat));
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_ = message;
      this->classic_input_pairing_code_.clear();
      this->classic_input_connecting_ = false;
      this->classic_input_discovering_ = false;
      this->classic_input_discovery_requested_ = false;
      ESP_LOGW(TAG, "%s", message);
    }
    return;
  }
  if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT) {
    // GAP discovery is shared with the A2DP audio source. Only reflect inquiry
    // state owned by an explicit universal remote pairing request.
    if (!this->classic_input_discovery_requested_ &&
        !this->classic_input_discovering_)
      return;
    this->classic_input_discovering_ =
        param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED;
    if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
      // The learner starts the selected HID open without a post-inquiry delay.
      // A matched universal remote is already queued; otherwise continue inquiry
      // cycles promptly while the explicit Find/pair operation remains active.
      this->next_classic_discovery_ms_ =
          millis() + (this->classic_input_match_pending_ ? 0 : 100);
    }
    return;
  }
  if (event != ESP_BT_GAP_DISC_RES_EVT ||
      !this->classic_input_discovery_requested_ ||
      this->classic_input_connected_ || this->classic_input_connecting_)
    return;
  this->classic_input_scan_result_count_++;
  std::string name;
  uint32_t cod_value = 0;
  bool cod_seen = false;
  for (int index = 0; index < param->disc_res.num_prop; index++) {
    const auto &property = param->disc_res.prop[index];
    if (property.type == ESP_BT_GAP_DEV_PROP_BDNAME && property.val != nullptr) {
      name.assign(static_cast<const char *>(property.val), property.len);
    } else if (property.type == ESP_BT_GAP_DEV_PROP_COD && property.val != nullptr) {
      std::memcpy(&cod_value, property.val,
                  std::min<size_t>(property.len, sizeof(cod_value)));
      cod_seen = true;
    } else if (property.type == ESP_BT_GAP_DEV_PROP_EIR && property.val != nullptr &&
               name.empty()) {
      uint8_t length = 0;
      uint8_t *data = esp_bt_gap_resolve_eir_data(static_cast<uint8_t *>(property.val),
                                                  ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &length);
      if (data == nullptr)
        data = esp_bt_gap_resolve_eir_data(static_cast<uint8_t *>(property.val),
                                           ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &length);
      if (data != nullptr && length != 0)
        name.assign(reinterpret_cast<char *>(data), length);
    }
  }
  const bool name_matches =
      contains_case_insensitive(name, this->classic_input_name_);
  const bool expects_keyboard =
      contains_case_insensitive(this->classic_input_name_, "keyboard");
  const uint32_t major = cod_seen ? esp_bt_gap_get_cod_major_dev(cod_value) : 0;
  const uint32_t minor = cod_seen ? esp_bt_gap_get_cod_minor_dev(cod_value) : 0;
  const bool keyboard_class_matches =
      expects_keyboard && major == ESP_BT_COD_MAJOR_DEV_PERIPHERAL &&
      (minor & ESP_BT_COD_MINOR_PERIPHERAL_KEYBOARD) != 0;
  if (!name_matches && !keyboard_class_matches)
    return;
  if (name.empty() && keyboard_class_matches)
    name = "unnamed Bluetooth keyboard";
  std::memcpy(this->classic_input_bda_, param->disc_res.bda, sizeof(this->classic_input_bda_));
  this->classic_input_bda_known_ = true;
  this->classic_input_match_pending_ = true;
  this->classic_input_recovered_bond_ = false;
  this->classic_input_retrying_after_bond_failure_ = false;
  this->next_classic_discovery_ms_ = millis();
  // This is the same cancel-then-open hand-off used by the learner. The main
  // loop performs the open immediately so the GAP callback stays non-blocking.
  esp_bt_gap_cancel_discovery();
  if (this->classic_input_address_is_bonded_(this->classic_input_bda_)) {
    // A Harmony re-pair clears the Hub's key, not the ESP32's NVS entry. The
    // learner and runtime use the same universal-remote address, so an OTA from the
    // learner can otherwise leave the runtime attempting SDP with a one-sided
    // bond. Clear only the matched controller and wait for GAP confirmation.
    const esp_err_t remove_result =
        esp_bt_gap_remove_bond_device(this->classic_input_bda_);
    if (remove_result == ESP_OK) {
      this->classic_input_reset_bond_pending_ = true;
      this->classic_input_reset_bond_deadline_ms_ = millis() + 1500;
      ESP_LOGI(TAG, "Found Classic HID universal remote '%s'; clearing its stale ESP32 bond",
               name.c_str());
      return;
    }
    ESP_LOGW(TAG, "Could not clear matched universal-remote bond: %s",
             esp_err_to_name(remove_result));
  }
  ESP_LOGI(TAG, "Found Classic HID universal remote '%s'; opening immediately", name.c_str());
}

void ESP32Remote::handle_classic_input_open_failure_(esp_hidh_event_data_t *param) {
  if (this->classic_input_device_ == param->open.dev)
    this->classic_input_device_ = nullptr;
  int raw_hidh_status = -1;
  if (param->open.dev != nullptr) {
    esp_hidh_dev_lock(param->open.dev);
    raw_hidh_status = param->open.dev->status;
    esp_hidh_dev_unlock(param->open.dev);
  }
  this->classic_input_discovery_requested_ = false;
  const bool saved_reconnect = !this->exclusive_controller_pairing_ &&
      this->classic_input_bda_known_ && this->classic_input_descriptor_seeded_ &&
      this->classic_input_address_is_bonded_(this->classic_input_bda_);
  if (saved_reconnect) {
    {
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_.clear();
      this->classic_input_pairing_code_.clear();
    }
    ESP_LOGW(TAG, "Saved universal-remote reconnect failed: %s; waiting for the remote",
             classic_hidh_status_name(raw_hidh_status));
    return;
  }
  {
    std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
    if (param->open.status == ESP_ERR_NO_MEM) {
      this->classic_input_error_ =
          "The ESP32 ran out of Bluetooth memory while connecting the universal remote.";
    } else {
      char message[224];
      std::snprintf(
          message, sizeof(message),
          "HID connection failed: %s (raw %d; public %s, 0x%08X). Put the universal remote back into pairing mode and retry.",
          classic_hidh_status_name(raw_hidh_status), raw_hidh_status,
          esp_err_to_name(param->open.status), static_cast<unsigned>(param->open.status));
      this->classic_input_error_ = message;
    }
    this->classic_input_pairing_code_.clear();
  }
  ESP_LOGW(TAG, "Classic HID universal remote open failed: %s",
           esp_err_to_name(param->open.status));
  ESP_LOGW(TAG, "Universal-remote failure heap: %u bytes free, %u-byte largest block",
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
           static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  return;
}

void ESP32Remote::handle_hidh_event_(esp_hidh_event_t event, esp_hidh_event_data_t *param) {
  if (event == ESP_HIDH_OPEN_EVENT) {
    this->classic_input_connecting_ = false;
    this->classic_input_open_started_ms_ = 0;
    this->classic_input_audio_safe_after_ms_ = millis() + 5000;
    if (param->open.status != ESP_OK || param->open.dev == nullptr ||
        esp_hidh_dev_transport_get(param->open.dev) != ESP_HID_TRANSPORT_BT) {
      this->handle_classic_input_open_failure_(param);
      return;
    }
    this->classic_input_device_ = param->open.dev;
    this->classic_input_connected_ = true;
    this->classic_input_audio_safe_after_ms_ = 0;
    this->classic_input_recovered_bond_ = false;
    this->classic_input_retrying_after_bond_failure_ = false;
    this->classic_input_discovery_requested_ = false;
    {
      std::lock_guard<std::mutex> lock(this->classic_input_status_mutex_);
      this->classic_input_error_.clear();
      this->classic_input_pairing_code_.clear();
    }
    // Harmony opens its HID channels in Report Protocol.  Sending a redundant
    // SET_PROTOCOL here can cause the Hub to keep the bond while dropping the
    // ESP32's HID session, so begin listening as soon as OPEN succeeds.
    if (this->exclusive_controller_pairing_) {
      this->persist_classic_input_address_();
      // Keep this boot isolated until the restart. The persisted flag is
      // already clear, so the next boot restores the target and optional A2DP.
      this->controller_pairing_reboot_pending_ = true;
      this->controller_pairing_reboot_at_ms_ = millis() + 1800;
      ESP_LOGI(TAG, "Universal-remote bond complete; restarting into normal runtime");
    }
    ESP_LOGI(TAG, "Classic HID universal remote connected");
  } else if (event == ESP_HIDH_CLOSE_EVENT) {
    if (this->classic_input_device_ == param->close.dev)
      this->classic_input_device_ = nullptr;
    this->classic_input_connected_ = false;
    this->classic_input_connecting_ = false;
    this->classic_input_open_started_ms_ = 0;
    this->classic_input_discovery_requested_ = false;
    this->input_active_ = false;
    esp_hidh_dev_free(param->close.dev);
    this->next_classic_discovery_ms_ = millis() + 2000;
  } else if (event == ESP_HIDH_INPUT_EVENT &&
             esp_hidh_dev_transport_get(param->input.dev) == ESP_HID_TRANSPORT_BT) {
    const ReportType type = param->input.usage == ESP_HID_USAGE_KEYBOARD
                                ? KEYBOARD
                                : (param->input.usage == ESP_HID_USAGE_CCONTROL ? CONSUMER : RAW);
    std::vector<uint8_t> data(param->input.data, param->input.data + param->input.length);
    if (this->input_active_ &&
        (type != this->input_report_type_ || param->input.report_id != this->input_report_id_)) {
      // A logically released Consumer report can contain opaque trailing bytes.
      // Never let it turn the next keyboard press into a chord with the stale
      // action, even when an older profile has no explicit release signature.
      this->dispatch_input_release_();
    }
    if (this->input_active_) {
      const bool learned_release = std::any_of(
          this->input_bindings_.begin(), this->input_bindings_.end(),
          [&](const InputBinding &binding) {
            return binding.report_type == this->input_report_type_ &&
                   binding.report_id == this->input_report_id_ &&
                   this->input_data_matches_(binding.report_id, binding.first_data, this->input_first_data_) &&
                   !binding.release_data.empty() && this->input_data_matches_(binding.report_id, binding.release_data, data);
          });
      if (learned_release) {
        this->dispatch_input_release_();
        return;
      }
    }
    const size_t declared_size = esphome::esp32_remote_input::report_size(
        this->classic_input_descriptor_, param->input.report_id);
    const size_t input_size = declared_size > 0 && declared_size <= data.size()
                                  ? declared_size : data.size();
    if (all_zero(data.data(), input_size)) {
      if (this->input_active_)
        this->dispatch_input_release_();
      return;
    }
    if (!this->input_active_) {
      this->input_active_ = true;
      this->input_report_type_ = type;
      this->input_report_id_ = param->input.report_id;
      this->input_started_ms_ = millis();
      this->input_first_data_ = data;
    }
    this->input_last_data_ = data;
  }
}

bool ESP32Remote::input_data_matches_(uint8_t report_id,
                                      const std::vector<uint8_t> &expected,
                                      const std::vector<uint8_t> &actual) const {
  if (expected == actual)
    return true;
  const size_t size = esphome::esp32_remote_input::report_size(
      this->classic_input_descriptor_, report_id);
  return size > 0 && expected.size() >= size && actual.size() >= size &&
         std::equal(expected.begin(), expected.begin() + size, actual.begin());
}

void ESP32Remote::enqueue_input_action_(const std::string &action) {
  std::lock_guard<std::mutex> lock(this->input_mutex_);
  if (this->pending_input_count_ == this->pending_input_actions_.size()) {
    ESP_LOGW(TAG, "Universal-remote command queue is full; ignoring %s", action.c_str());
    return;
  }
  const size_t slot = (this->pending_input_head_ + this->pending_input_count_) %
                      this->pending_input_actions_.size();
  this->pending_input_actions_[slot] = action;
  this->pending_input_count_++;
}

std::string ESP32Remote::take_input_action_() {
  std::lock_guard<std::mutex> lock(this->input_mutex_);
  if (this->pending_input_count_ == 0)
    return {};
  std::string action;
  action.swap(this->pending_input_actions_[this->pending_input_head_]);
  this->pending_input_head_ = (this->pending_input_head_ + 1) %
                              this->pending_input_actions_.size();
  this->pending_input_count_--;
  return action;
}

void ESP32Remote::dispatch_input_release_() {
  const uint32_t held_ms = millis() - this->input_started_ms_;
  const bool wants_long = held_ms >= 700;
  const InputBinding *selected = nullptr;
  int selected_score = -1;
  size_t matching_bindings = 0;
  const char *canonical_action =
      canonical_input_action(this->input_report_type_, this->input_first_data_);
  for (const auto &binding : this->input_bindings_) {
    if (binding.report_type != this->input_report_type_ ||
        binding.report_id != this->input_report_id_ ||
        !this->input_data_matches_(binding.report_id, binding.first_data, this->input_first_data_))
      continue;
    matching_bindings++;
    const bool alternate_seen = !binding.alternate_data.empty() &&
                                this->input_data_matches_(binding.report_id, binding.alternate_data, this->input_last_data_);
    const bool is_long = binding.variant == "long";
    const bool variant_matches =
        (is_long && (wants_long || alternate_seen)) || (!is_long && !wants_long);
    int score = variant_matches ? 100 : 0;
    if (canonical_action != nullptr && binding.action == canonical_action)
      score += 10;
    if (score > selected_score) {
      selected = &binding;
      selected_score = score;
    }
  }
  if (selected != nullptr) {
    this->enqueue_input_action_(selected->target_action);
    ESP_LOGI(TAG, "Mapped %s:%s to %s", selected->action.c_str(),
             selected->variant.c_str(), selected->target_action.c_str());
    if (matching_bindings > 1)
      ESP_LOGW(TAG, "Resolved %u duplicate universal-remote bindings as %s%s",
               static_cast<unsigned>(matching_bindings), selected->action.c_str(),
               canonical_action == nullptr ? " (capture remains ambiguous)" :
                                              " using the standard HID usage");
  } else {
    ESP_LOGD(TAG, "Unmapped Classic HID report ignored");
  }
  this->input_active_ = false;
  this->input_first_data_.clear();
  this->input_last_data_.clear();
}

ActionProgram *ESP32Remote::find_action_(const std::string &action_id) {
  for (auto &action : this->actions_) {
    if (action.id == action_id)
      return &action;
  }
  return nullptr;
}

bool ESP32Remote::report_ready_(const ActionEvent &event) const {
  if (!this->is_connected() || !this->is_authenticated())
    return false;
  if (event.report_type == ReportType::KEYBOARD)
    return this->is_keyboard_subscribed() && event.data.size() == 8;
  if (event.report_type == ReportType::CONSUMER)
    return this->is_consumer_subscribed() && event.data.size() == 6;
  return false;
}

bool ESP32Remote::play_action(const std::string &action_id, const char *source) {
  std::lock_guard<std::mutex> lock(this->power_queue_mutex_);
  ActionProgram *action = this->find_action_(action_id);
  if (action == nullptr) {
    ESP_LOGW(TAG, "Unknown action variant: %s", action_id.c_str());
    return false;
  }
  if (this->power_on_command_queue_active_ || this->power_on_command_queue_draining_) {
    static constexpr size_t MAX_QUEUED_ACTIONS = 32;
    if (this->queued_actions_.size() >= MAX_QUEUED_ACTIONS) {
      ESP_LOGW(TAG, "Action %s ignored: the Power On command queue is full", action_id.c_str());
      return false;
    }
    this->queued_actions_.push_back(
        {action_id, source == nullptr ? "unknown" : source});
    ESP_LOGI(TAG, "Queued action %s until the target has finished powering on", action_id.c_str());
    return true;
  }
  return this->start_action_(action, source);
}

bool ESP32Remote::start_action_(ActionProgram *action, const char *source) {
  if (action->events.empty() || !this->report_ready_(action->events.front())) {
    ESP_LOGW(TAG, "Action %s ignored: the active HID report is unavailable", action->id.c_str());
    return false;
  }
  if (this->playing_ != nullptr) {
    ESP_LOGW(TAG, "Action %s ignored while %s is still playing", action->id.c_str(),
             this->playing_->id.c_str());
    return false;
  }
  this->playing_ = action;
  this->next_event_ = 0;
  this->action_started_ms_ = millis();
  this->last_action_id_ = action->id;
  this->last_action_source_ = source == nullptr ? "unknown" : source;
  this->last_action_sequence_++;
  ESP_LOGI(TAG, "Playing action %s for %u ms", action->id.c_str(),
           static_cast<unsigned>(action->replay_duration_ms));
  return true;
}

void ESP32Remote::request_power_on() {
  std::lock_guard<std::mutex> lock(this->power_queue_mutex_);
  const bool starts_new_window = !this->desired_power_known() || !this->desired_power_state();
  if (starts_new_window)
    this->start_power_on_command_queue_();
  target_remote::TargetRemote::request_power_on();
}

void ESP32Remote::request_immediate_power_off() {
  std::lock_guard<std::mutex> lock(this->power_queue_mutex_);
  this->clear_power_on_command_queue_();
  target_remote::TargetRemote::request_immediate_power_off();
}

void ESP32Remote::start_power_on_command_queue_() {
  this->queued_actions_.clear();
  this->power_on_command_queue_active_ = true;
  this->power_on_command_queue_draining_ = false;
  // Only a transmitted shutdown must complete before startup can resume.
  this->power_on_command_queue_wait_for_off_ =
      this->power_command_ == PowerCommand::POWER_OFF && this->power_command_sent_ &&
      (!this->actual_power_known() || this->actual_power_state());
  this->power_on_command_queue_actual_on_ = false;
  this->power_on_command_queue_release_at_ms_ = 0;
  ESP_LOGI(TAG, "Started Power On command queue with %u ms post-connection delay",
           static_cast<unsigned>(this->power_on_command_delay_ms_));
}

void ESP32Remote::clear_power_on_command_queue_() {
  if (this->power_on_command_queue_active_ || !this->queued_actions_.empty())
    ESP_LOGI(TAG, "Cleared Power On command queue");
  this->power_on_command_queue_active_ = false;
  this->power_on_command_queue_draining_ = false;
  this->power_on_command_queue_wait_for_off_ = false;
  this->power_on_command_queue_actual_on_ = false;
  this->power_on_command_queue_release_at_ms_ = 0;
  this->queued_actions_.clear();
}

void ESP32Remote::service_power_on_command_queue_() {
  std::lock_guard<std::mutex> lock(this->power_queue_mutex_);
  if ((this->power_on_command_queue_active_ || this->power_on_command_queue_draining_) &&
      (!this->desired_power_known() || !this->desired_power_state())) {
    this->clear_power_on_command_queue_();
    return;
  }
  if (this->power_on_command_queue_active_) {
    const bool actual_on = this->actual_power_known() && this->actual_power_state();
    if (this->power_on_command_queue_wait_for_off_) {
      if (!this->actual_power_known() || actual_on)
        return;
      this->power_on_command_queue_wait_for_off_ = false;
    }
    if (!actual_on) {
      this->power_on_command_queue_actual_on_ = false;
      this->power_on_command_queue_release_at_ms_ = 0;
      return;
    }
    if (!this->power_on_command_queue_actual_on_) {
      this->power_on_command_queue_actual_on_ = true;
      this->power_on_command_queue_release_at_ms_ = millis() + this->power_on_command_delay_ms_;
      ESP_LOGI(TAG, "Target connected; queued actions will run after %u ms",
               static_cast<unsigned>(this->power_on_command_delay_ms_));
    }
    if (static_cast<int32_t>(millis() - this->power_on_command_queue_release_at_ms_) < 0)
      return;
    this->power_on_command_queue_active_ = false;
    this->power_on_command_queue_draining_ = !this->queued_actions_.empty();
  }

  if (this->playing_ != nullptr)
    return;
  if (this->queued_actions_.empty()) {
    this->power_on_command_queue_draining_ = false;
    return;
  }
  const QueuedAction &queued = this->queued_actions_.front();
  ActionProgram *action = this->find_action_(queued.action_id);
  if (action == nullptr) {
    this->queued_actions_.erase(this->queued_actions_.begin());
    return;
  }
  if (this->start_action_(action, queued.source.c_str()))
    this->queued_actions_.erase(this->queued_actions_.begin());
}

void ESP32Remote::send_event_(const ActionEvent &event) {
  if (!this->report_ready_(event)) {
    ESP_LOGW(TAG, "Stopping action because its HID report became unavailable");
    this->release_program_();
    return;
  }
  if (event.report_type == ReportType::KEYBOARD) {
    uint8_t data[8];
    std::copy(event.data.begin(), event.data.end(), data);
    this->notify_keyboard_(data);
  } else if (event.report_type == ReportType::CONSUMER) {
    uint8_t data[6];
    std::copy(event.data.begin(), event.data.end(), data);
    this->notify_consumer_(data);
  }
}

void ESP32Remote::release_program_() {
  if (this->playing_ == nullptr)
    return;
  bool keyboard = false;
  bool consumer = false;
  for (const auto &event : this->playing_->events) {
    keyboard = keyboard || event.report_type == ReportType::KEYBOARD;
    consumer = consumer || event.report_type == ReportType::CONSUMER;
  }
  if (keyboard) {
    uint8_t release[8]{};
    this->notify_keyboard_(release);
  }
  if (consumer) {
    uint8_t release[6]{};
    this->notify_consumer_(release);
  }
  ESP_LOGI(TAG, "Completed action %s", this->playing_->id.c_str());
  this->playing_ = nullptr;
  this->next_event_ = 0;
}

}  // namespace esphome::esp32_remote
