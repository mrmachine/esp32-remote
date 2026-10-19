#include "esp32_remote_config.h"
#include "learner_ui.h"
#include "esphome/components/esp32_ble/esp32_remote_pairing.h"
#include "esphome/components/esp32_ble/esp32_remote_mode.h"
#include "esphome/components/esp32_ble/esp32_remote_hid_client.h"
#include "esphome/components/esp32_ble/esp32_remote_identity.h"

#include "esphome/core/hal.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/log.h"

#include <esp_hidh_bluedroid.h>
#include <esp_hidh_api.h>
#include <esp_hidh_gattc.h>
#include <esp_private/esp_hidh_private.h>
#include <esp_gap_ble_api.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_system.h>
#include <nvs.h>
#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace esphome::esp32_remote_config {

static const char *const TAG = "esp32_remote.learner";
static constexpr const char *CONTROLLER_NVS_NAMESPACE = "esp32_remote";
static constexpr const char *CONTROLLER_ADDRESS_KEY = "ctrl_bda";
static constexpr const char *CONTROLLER_NAME_KEY = "ctrl_name";
static constexpr const char *CONTROLLER_TRANSPORT_KEY = "ctrl_xport";
static constexpr const char *CONTROLLER_PAIRING_MODE_KEY = "ctrl_pair";
static constexpr const char *TARGET_REMOTE_ADDRESS_KEY = "target_bda";
static constexpr const char *TARGET_REMOTE_NAME_KEY = "target_name";
static constexpr const char *TARGET_REMOTE_TRANSPORT_KEY = "target_xport";
// These vectors must never grow from a Bluetooth callback. The original ESP32
// has one small internal heap shared by Bluedroid, NimBLE and the application;
// reallocating after either stack is active can abort even when total free heap
// still looks adequate.
static constexpr size_t MAX_RETAINED_ADVERTISEMENTS = 24;
static constexpr size_t MAX_RETAINED_DEVICES = 40;
static constexpr size_t MAX_COMPACT_DEVICES_PER_POLL = 6;
static constexpr size_t MAX_COMPACT_ADVERTISEMENTS = 6;
// The visible counter runs from 0 through 10. Capture remains active during
// the displayed tenth second and closes only when it would advance to 11.
static constexpr uint32_t POWER_CAPTURE_WINDOW_MS = 11000;

// Logitech Harmony's Windows PC personality has a stable HID descriptor, but
// some pairing sessions stop answering the live SDP query after discovery.
// Preloading the descriptor lets Bluedroid proceed directly to the HID control
// and interrupt channels. Other Classic HID devices still use live SDP.
static constexpr const char *HARMONY_KEYBOARD_DESCRIPTOR =
    "05010902A10185020901A100050919012908150025017501950881020501093009311601F826FF07750C9502810609381581257F750895018106050C0A3802810605091909291015002501950875018102C0C005010906A101850175019508050719E029E715002501810295017508810395017508910395067508150026FF000507190029FF8100C0050C0901A101850375109502150126FF0219012AFF028160C0050C0901A10185AC05010906A10205060920150025FF750895018102C0C005010980A1018504150025017501950109828102950175078103C0050C0901A10185AD05010906A1020600FF2501750195020A03FE0A04FE810295068103C0C0050C0901A10185FF0506150025029501750219242926814075068101C00600FF0901A101851075089506150026FF000901810009019100C0";
static constexpr uint16_t CLASSIC_HID_SECURITY_REQUIRED = 0x8000;

static const char *transport_name(esp_hid_transport_t transport) {
  return transport == ESP_HID_TRANSPORT_BT ? "classic_hid" : "ble_hid";
}

static const char *classic_hidh_status_name(int status) {
  switch (status) {
    case ESP_HIDH_OK: return "OK";
    case ESP_HIDH_ERR: return "GENERAL_ERROR";
    case ESP_HIDH_ERR_SDP: return "SDP_ERROR";
    case ESP_HIDH_ERR_PROTO: return "PROTOCOL_ERROR";
    case ESP_HIDH_ERR_DB_FULL: return "DEVICE_DATABASE_FULL";
    case ESP_HIDH_ERR_TOD_UNSPT: return "DEVICE_TYPE_UNSUPPORTED";
    case ESP_HIDH_ERR_NO_RES: return "OUT_OF_RESOURCES";
    case ESP_HIDH_ERR_AUTH_FAILED: return "AUTHENTICATION_FAILED";
    case ESP_HIDH_ERR_HDL: return "CONNECTION_HANDLE_ERROR";
    case ESP_HIDH_ERR_SEC: return "ENCRYPTION_ERROR";
    default: return "UNKNOWN";
  }
}

static std::string address_string(const uint8_t address[6]) {
  char value[18];
  std::snprintf(value, sizeof(value), "%02X:%02X:%02X:%02X:%02X:%02X", address[0],
                address[1], address[2], address[3], address[4], address[5]);
  return value;
}

static bool classic_address_is_bonded(const uint8_t address[6]) {
  const int count = std::max(0, std::min(esp_bt_gap_get_bond_device_num(), 16));
  if (count <= 0)
    return false;
  esp_bd_addr_t devices[16]{};
  int loaded = count;
  if (esp_bt_gap_get_bond_device_list(&loaded, devices) != ESP_OK)
    return false;
  for (int index = 0; index < loaded; index++) {
    if (std::memcmp(devices[index], address, ESP_BD_ADDR_LEN) == 0)
      return true;
  }
  return false;
}

static bool ble_address_is_bonded(const uint8_t address[6]) {
  const int count = std::max(0, std::min(esp_ble_get_bond_device_num(), 16));
  if (count <= 0)
    return false;
  esp_ble_bond_dev_t devices[16]{};
  int loaded = count;
  if (esp_ble_get_bond_device_list(&loaded, devices) != ESP_OK)
    return false;
  for (int index = 0; index < loaded; index++) {
    if (std::memcmp(devices[index].bd_addr, address, ESP_BD_ADDR_LEN) == 0)
      return true;
  }
  return false;
}

static const char *reset_reason_name(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:
      return "Power on";
    case ESP_RST_EXT:
      return "External reset";
    case ESP_RST_SW:
      return "Software reset";
    case ESP_RST_PANIC:
      return "Firmware panic";
    case ESP_RST_INT_WDT:
      return "Interrupt watchdog";
    case ESP_RST_TASK_WDT:
      return "Task watchdog";
    case ESP_RST_WDT:
      return "Watchdog";
    case ESP_RST_DEEPSLEEP:
      return "Deep sleep wake";
    case ESP_RST_BROWNOUT:
      return "Brownout";
    case ESP_RST_SDIO:
      return "SDIO reset";
    default:
      return "Unknown";
  }
}

static std::string base64_encode(const std::string &value) {
  static constexpr char ALPHABET[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve(((value.size() + 2) / 3) * 4);
  for (size_t index = 0; index < value.size(); index += 3) {
    const size_t remaining = value.size() - index;
    const uint32_t block = static_cast<uint32_t>(static_cast<uint8_t>(value[index])) << 16 |
                           (remaining > 1 ? static_cast<uint32_t>(static_cast<uint8_t>(value[index + 1])) << 8 : 0) |
                           (remaining > 2 ? static_cast<uint8_t>(value[index + 2]) : 0);
    result.push_back(ALPHABET[(block >> 18) & 0x3F]);
    result.push_back(ALPHABET[(block >> 12) & 0x3F]);
    result.push_back(remaining > 1 ? ALPHABET[(block >> 6) & 0x3F] : '=');
    result.push_back(remaining > 2 ? ALPHABET[block & 0x3F] : '=');
  }
  return result;
}

static std::string json_escape(const std::string &value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (char c : value) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (static_cast<unsigned char>(c) >= 0x20) {
      out.push_back(c);
    }
  }
  return out;
}

static std::string hex_bytes(const uint8_t *data, size_t length) {
  static const char HEX[] = "0123456789ABCDEF";
  std::string result(length * 2, '0');
  for (size_t index = 0; index < length; index++) {
    result[index * 2] = HEX[data[index] >> 4];
    result[index * 2 + 1] = HEX[data[index] & 0x0F];
  }
  return result;
}

static bool is_release_report(const uint8_t *data, size_t length) {
  if (data == nullptr || length == 0)
    return false;
  for (size_t index = 0; index < length; index++) {
    if (data[index] != 0)
      return false;
  }
  return true;
}

static std::string filename_slug(const std::string &value) {
  std::string slug;
  for (const unsigned char character : value) {
    if ((character >= 'a' && character <= 'z') ||
        (character >= '0' && character <= '9')) {
      slug.push_back(static_cast<char>(character));
    } else if (character >= 'A' && character <= 'Z') {
      slug.push_back(static_cast<char>(character - 'A' + 'a'));
    } else if (!slug.empty() && slug.back() != '-') {
      slug.push_back('-');
    }
  }
  while (!slug.empty() && slug.back() == '-')
    slug.pop_back();
  return slug.empty() ? "esp32-remote" : slug;
}

static bool ascii_equal_fold(const std::string &left, const std::string &right) {
  if (left.size() != right.size())
    return false;
  for (size_t index = 0; index < left.size(); index++) {
    char a = left[index];
    char b = right[index];
    if (a >= 'A' && a <= 'Z')
      a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
      b = static_cast<char>(b - 'A' + 'a');
    if (a != b)
      return false;
  }
  return true;
}

static bool ascii_contains_fold(std::string value, std::string needle) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
    return static_cast<char>(std::toupper(c));
  });
  std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) {
    return static_cast<char>(std::toupper(c));
  });
  return value.find(needle) != std::string::npos;
}

static bool parse_address(const std::string &value, uint8_t output[6]) {
  unsigned parts[6];
  if (std::sscanf(value.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &parts[0], &parts[1],
                  &parts[2], &parts[3], &parts[4], &parts[5]) != 6)
    return false;
  for (size_t index = 0; index < 6; index++)
    output[index] = static_cast<uint8_t>(parts[index]);
  return true;
}

static int hex_nibble(char value) {
  if (value >= '0' && value <= '9')
    return value - '0';
  if (value >= 'a' && value <= 'f')
    return value - 'a' + 10;
  if (value >= 'A' && value <= 'F')
    return value - 'A' + 10;
  return -1;
}

static bool decode_hex(const std::string &value, std::vector<uint8_t> &output) {
  if (value.empty() || value.size() % 2 != 0)
    return false;
  output.clear();
  output.reserve(value.size() / 2);
  for (size_t index = 0; index < value.size(); index += 2) {
    const int high = hex_nibble(value[index]);
    const int low = hex_nibble(value[index + 1]);
    if (high < 0 || low < 0) {
      output.clear();
      return false;
    }
    output.push_back(static_cast<uint8_t>((high << 4) | low));
  }
  return true;
}

static bool manufacturer_data(const std::vector<uint8_t> &advertisement,
                              std::vector<uint8_t> &output) {
  for (size_t offset = 0; offset < advertisement.size();) {
    const size_t field_length = advertisement[offset];
    if (field_length == 0)
      break;
    const size_t next = offset + field_length + 1;
    if (next > advertisement.size())
      return false;
    if (field_length >= 3 && advertisement[offset + 1] == 0xFF) {
      output.assign(advertisement.begin() + offset + 2,
                    advertisement.begin() + next);
      return true;
    }
    offset = next;
  }
  return false;
}

static bool is_xgimi_wake_manufacturer(const std::vector<uint8_t> &manufacturer) {
  // Captured Titan Noir wake packets contain the Bluetooth SIG company ID,
  // one rolling-counter byte, six installation-specific bytes and this fixed
  // nine-byte trailer. The original remote may omit its local name while
  // transmitting these packets, so identify the packet itself rather than a
  // scan response that may never arrive.
  static constexpr uint8_t TRAILER[] =
      {0xFF, 0xFF, 0xFF, 0x30, 0x43, 0x52, 0x4B, 0x54, 0x4D};
  return manufacturer.size() == 18 &&
         manufacturer[0] == 0x46 && manufacturer[1] == 0x00 &&
         std::equal(TRAILER, TRAILER + sizeof(TRAILER), manufacturer.begin() + 9);
}

static bool form_url_decode(char *value) {
  char *read = value;
  char *write = value;
  while (*read != '\0') {
    if (*read == '+') {
      *write++ = ' ';
      read++;
    } else if (*read == '%') {
      if (read[1] == '\0' || read[2] == '\0')
        return false;
      const int high = hex_nibble(read[1]);
      const int low = hex_nibble(read[2]);
      if (high < 0 || low < 0)
        return false;
      *write++ = static_cast<char>((high << 4) | low);
      read += 3;
    } else {
      *write++ = *read++;
    }
  }
  *write = '\0';
  return true;
}

float ESP32RemoteConfig::get_setup_priority() const { return setup_priority::AFTER_BLUETOOTH; }

void ESP32RemoteConfig::add_known_profile(const char *profile_json, const char *id, const char *name,
                                       const char *captured_name, const char *hid_descriptor,
                                       const char *manufacturer, const char *model,
                                       const char *serial_number, const char *firmware_revision,
                                       uint16_t appearance, uint8_t vendor_id_source,
                                       uint16_t vendor_id, uint16_t product_id,
                                       uint16_t product_version,
                                       const char *wake_advertised_name,
                                       uint16_t wake_company_id, const char *wake_template,
                                       uint8_t wake_counter_offset, uint8_t wake_counter_width,
                                       bool wake_counter_little_endian,
                                       uint32_t wake_counter_step, uint32_t wake_counter_last,
                                       uint16_t wake_dwell_ms, uint16_t wake_gap_ms,
                                       const char *prepared_trials_json,
                                       uint16_t prepared_trial_count) {
  this->known_profiles_.push_back({profile_json, id, name, captured_name, hid_descriptor, manufacturer,
                                   model, serial_number, firmware_revision, appearance,
                                   vendor_id_source, vendor_id, product_id, product_version,
                                   wake_advertised_name, wake_company_id, wake_template,
                                   wake_counter_offset, wake_counter_width,
                                   wake_counter_little_endian, wake_counter_step,
                                   wake_counter_last, wake_dwell_ms, wake_gap_ms,
                                   prepared_trials_json, prepared_trial_count, {}});
}

void ESP32RemoteConfig::add_known_action(const char *profile_id, const char *action_id,
                                      const char *short_report_type,
                                      uint16_t short_report_id, const char *short_data) {
  auto profile = std::find_if(this->known_profiles_.begin(), this->known_profiles_.end(),
                              [&](const KnownProfileDefinition &item) {
                                return std::strcmp(item.id, profile_id) == 0;
                              });
  if (profile == this->known_profiles_.end())
    return;
  const esp_hid_usage_t usage = std::strcmp(short_report_type, "keyboard") == 0
                                    ? ESP_HID_USAGE_KEYBOARD
                                    : (std::strcmp(short_report_type, "consumer") == 0
                                           ? ESP_HID_USAGE_CCONTROL
                                           : ESP_HID_USAGE_GENERIC);
  profile->actions.push_back({action_id, usage, short_report_id, short_data});
}

void ESP32RemoteConfig::identify_known_profile_locked_() {
  if (!this->known_profile_id_.empty())
    return;
  for (const auto &profile : this->known_profiles_) {
    const bool name_matches = profile.captured_name[0] == '\0' ||
                              ascii_equal_fold(profile.captured_name, this->hid_name_);
    const bool descriptor_matches = profile.hid_descriptor[0] == '\0' ||
                                    this->hid_descriptor_ == profile.hid_descriptor;
    if (!name_matches || !descriptor_matches)
      continue;
    this->active_known_profile_ = &profile;
    this->known_profile_id_ = profile.id;
    this->known_profile_name_ = profile.name;
    ESP_LOGI(TAG, "Loaded bundled learner profile %s with %u prepared action variants",
             profile.id, static_cast<unsigned>(profile.prepared_trial_count));
    return;
  }
}

void ESP32RemoteConfig::adopt_known_wake_profile_locked_() {
  if (this->active_known_profile_ != nullptr || this->wake_candidate_name_.empty())
    return;
  const auto profile = std::find_if(
      this->known_profiles_.begin(), this->known_profiles_.end(),
      [&](const KnownProfileDefinition &item) {
        return item.captured_name[0] != '\0' &&
               ascii_equal_fold(item.captured_name, this->wake_candidate_name_);
      });
  if (profile == this->known_profiles_.end())
    return;

  this->active_known_profile_ = &*profile;
  this->known_profile_id_ = profile->id;
  this->known_profile_name_ = profile->name;
  this->known_profile_adopted_without_pair_ = true;
  this->hid_transport_ = ESP_HID_TRANSPORT_BLE;
  this->hid_name_ = profile->captured_name;
  this->hid_descriptor_ = profile->hid_descriptor;
  if (!this->capture_name_custom_)
    this->capture_name_ = profile->captured_name;
  this->identity_manufacturer_ = profile->manufacturer;
  this->identity_model_ = profile->model;
  this->identity_serial_number_ = profile->serial_number;
  this->identity_firmware_revision_ = profile->firmware_revision;
  this->identity_appearance_ = profile->appearance;
  this->identity_vendor_id_source_ = profile->vendor_id_source;
  this->identity_vendor_id_ = profile->vendor_id;
  this->identity_product_id_ = profile->product_id;
  this->identity_product_version_ = profile->product_version;
  this->capture_action_order_.clear();
  for (const auto &action : profile->actions)
    this->capture_action_order_.push_back(action.id);
  ESP_LOGI(TAG,
           "Adopted bundled target profile %s from its Power advertisement; the original remote remains paired while ESP32 REMOTE uses its own identity",
           profile->id);
}

void ESP32RemoteConfig::setup() {
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  this->learner_mode_ = false;
#elif defined(ESP32_REMOTE_FORCE_LEARNER_MODE)
  this->learner_mode_ = true;
#else
  this->learner_mode_ = esp32_remote_mode::load() == esp32_remote_mode::FirmwareMode::LEARNER;
#endif
  if (this->learner_mode_) {
    if (this->confirmation_button_pin_ != nullptr)
      this->confirmation_button_pin_->setup();
    if (!this->http_password_.empty()) {
      this->basic_authorisation_ =
          "Basic " + base64_encode(this->http_username_ + ":" + this->http_password_);
    }
    char token[33];
    std::snprintf(token, sizeof(token), "%08X%08X%08X%08X",
                  static_cast<unsigned>(esp_random()), static_cast<unsigned>(esp_random()),
                  static_cast<unsigned>(esp_random()), static_cast<unsigned>(esp_random()));
    this->csrf_token_ = token;
    std::snprintf(token, sizeof(token), "%08X%08X%08X%08X",
                  static_cast<unsigned>(esp_random()), static_cast<unsigned>(esp_random()),
                  static_cast<unsigned>(esp_random()), static_cast<unsigned>(esp_random()));
    this->boot_id_ = token;
    this->reset_reason_ = reset_reason_name(esp_reset_reason());
    // Allocate the complete scan evidence buffers before either Bluetooth stack
    // becomes busy. Capturing one longest packet per press normally uses ten of
    // the 24 advertisement slots; the remainder tolerates rotating addresses.
    this->advertisements_.reserve(MAX_RETAINED_ADVERTISEMENTS);
    this->pairing_advertisements_.reserve(12);
    this->devices_.reserve(MAX_RETAINED_DEVICES);
    this->load_persisted_controller_();
    this->load_persisted_target_remote_();
    // Radio discovery is expensive on the original ESP32 and shares memory
    // with the Classic HID host.  Start it only for an explicit Power capture
    // or device search, never merely because the learner UI is running.
    this->scan_restart_pending_ = false;
    ESP_LOGI(TAG, "Combined firmware started in learner mode");
  } else {
    ESP_LOGI(TAG, "Learner is dormant while the combined firmware is in bridge mode");
  }
}

void ESP32RemoteConfig::loop() {
  if (!this->learner_mode_)
    return;
  if (!this->directed_advertisement_summary_reported_ &&
      millis() - this->directed_advertisement_last_ms_ >= 250) {
    this->directed_advertisement_summary_reported_ = true;
    ESP_LOGI(TAG,
             "DIRECTED_ADVERTISEMENT_SUMMARY count=%u first_ms=%u last_ms=%u span_ms=%u",
             static_cast<unsigned>(this->directed_advertisement_count_),
             static_cast<unsigned>(this->directed_advertisement_first_ms_),
             static_cast<unsigned>(this->directed_advertisement_last_ms_),
             static_cast<unsigned>(this->directed_advertisement_last_ms_ -
                                   this->directed_advertisement_first_ms_));
  }
  const uint32_t bluetooth_reset_at = this->bluetooth_reset_at_ms_.load();
  if (bluetooth_reset_at != 0 &&
      static_cast<int32_t>(millis() - bluetooth_reset_at) >= 0) {
    // Restart directly, before Bluedroid's delayed in-memory config flush can
    // recreate the HID/SDP records which were deliberately erased.
    esp_restart();
  }
  bool finish_power_capture = false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    finish_power_capture =
        this->power_sequence_active_ && this->power_capture_started_ms_ != 0 &&
        millis() - this->power_capture_started_ms_ >= POWER_CAPTURE_WINDOW_MS;
  }
  if (finish_power_capture) {
    ESP_LOGI(TAG, "Finishing Power capture after the displayed tenth second");
    this->finish_power_sequence_();
  }
  if (this->target_device_bond_refresh_pending_ && this->ble_ != nullptr &&
      this->ble_->is_active() && this->tracker_ != nullptr &&
      this->tracker_->get_scanner_state() == esp32_ble_tracker::ScannerState::IDLE) {
    // Bond storage belongs to Bluedroid. Read it once on the component loop
    // before any explicit scan begins; HTTP state requests must never call
    // into the Bluetooth stack concurrently with scan callbacks.
    this->target_device_bond_refresh_pending_ = false;
    this->refresh_target_device_bond_state_();
  }
  esp_hidh_dev_t *timed_out_pairing_device = nullptr;
  bool pairing_timed_out = false;
  if (!this->hidh_initialised_ && !this->hidh_initialising_ && this->ble_ != nullptr &&
      this->ble_->is_active() && millis() >= this->next_hidh_attempt_ms_) {
    this->hidh_initialising_ = true;
    if (xTaskCreate(&ESP32RemoteConfig::hidh_init_task_, "esp32_remote_hidh_init", 4096, this, 1, nullptr) != pdPASS) {
      this->hidh_initialising_ = false;
      this->next_hidh_attempt_ms_ = millis() + 5000;
      std::lock_guard<std::mutex> lock(this->mutex_);
      this->hidh_error_ = "Could not allocate the HID initialisation task";
    }
  }
  std::string reconnect_address;
  std::string reconnect_name;
  esp_hid_transport_t reconnect_transport = ESP_HID_TRANSPORT_BLE;
  bool reconnect_target_role = false;
  bool validate_persisted_peer = false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    const bool target_role = this->capture_role_ == "target";
    reconnect_target_role = target_role;
    const std::string &saved_address = target_role ? this->persisted_target_address_
                                                    : this->persisted_controller_address_;
    const std::string &saved_name = target_role ? this->persisted_target_name_
                                                 : this->persisted_controller_name_;
    const esp_hid_transport_t saved_transport =
        target_role ? this->persisted_target_transport_ : this->persisted_controller_transport_;
    bool &saved_reconnect_pending = target_role ? this->persisted_target_reconnect_pending_
                                                 : this->persisted_controller_reconnect_pending_;
    const bool reconnecting_saved_peer = !saved_address.empty() &&
        this->pairing_address_ == saved_address && this->pairing_transport_ == saved_transport;
    if (this->hid_reconnect_pending_.exchange(false) &&
        (this->hid_pair_complete_ || reconnecting_saved_peer) &&
        !this->hid_connected_ && !this->hid_pairing_ &&
        !this->pairing_address_.empty() &&
        static_cast<int32_t>(millis() - this->next_hid_reconnect_ms_) >= 0) {
      reconnect_address = this->pairing_address_;
      reconnect_name = this->pairing_name_;
      reconnect_transport = this->pairing_transport_;
      this->next_hid_reconnect_ms_ = millis() + 1500;
    }
    if (reconnect_address.empty() && saved_reconnect_pending && this->hidh_initialised_ &&
        !this->hid_connected_ && !this->hid_pairing_ &&
        !saved_address.empty() &&
        static_cast<int32_t>(millis() - this->next_hid_reconnect_ms_) >= 0) {
      saved_reconnect_pending = false;
      reconnect_address = saved_address;
      reconnect_name = saved_name;
      reconnect_transport = saved_transport;
      const auto candidate = std::find_if(
          this->devices_.begin(), this->devices_.end(),
          [&](const DeviceCandidate &item) {
            return item.transport == reconnect_transport &&
                   item.address == reconnect_address && !item.name.empty();
          });
      if (candidate != this->devices_.end())
        reconnect_name = candidate->name;
      if (reconnect_name.empty())
        reconnect_name = target_role ? "Saved original remote" : "Saved universal remote";
      this->next_hid_reconnect_ms_ = millis() + 1500;
      validate_persisted_peer = true;
    }
  }
  if (validate_persisted_peer) {
    uint8_t bda[6]{};
    const bool valid_address = parse_address(reconnect_address, bda);
    const bool bonded = valid_address &&
                        (reconnect_transport == ESP_HID_TRANSPORT_BT
                             ? classic_address_is_bonded(bda)
                             : ble_address_is_bonded(bda));
    if (!bonded) {
      ESP_LOGW(TAG, "Saved %s address %s no longer has a matching %s bond",
               reconnect_target_role ? "original-remote" : "universal-remote",
               reconnect_address.c_str(), transport_name(reconnect_transport));
      if (reconnect_target_role)
        this->clear_persisted_target_remote_();
      else
        this->clear_persisted_controller_();
      {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->pairing_address_ == reconnect_address) {
          this->pairing_address_.clear();
          this->pairing_name_.clear();
        }
      }
      reconnect_address.clear();
    } else {
      ESP_LOGI(TAG, "Reopening saved %s %s %s (%s)",
               transport_name(reconnect_transport),
               reconnect_target_role ? "original remote" : "universal remote", reconnect_name.c_str(),
               reconnect_address.c_str());
    }
  }
  if (!reconnect_address.empty())
    this->pair_(reconnect_address,
                reconnect_transport == ESP_HID_TRANSPORT_BT ? "classic_hid" : "ble_hid",
                reconnect_name, false);

  this->service_pending_pair_();
  this->service_failed_pair_cleanup_();
  this->service_pending_bond_removal_();
  this->service_classic_discovery_();
  if (this->scan_restart_pending_ && this->tracker_ != nullptr &&
      this->tracker_->get_scanner_state() == esp32_ble_tracker::ScannerState::IDLE) {
    this->scan_restart_pending_ = false;
    this->tracker_->set_scan_continuous(true);
    this->tracker_->start_scan();
  }
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->hid_pairing_ && this->pairing_started_ms_ != 0 &&
        millis() - this->pairing_started_ms_ >= 20000) {
      timed_out_pairing_device = this->pairing_device_;
      pairing_timed_out = true;
      this->pairing_device_ = nullptr;
      this->pair_open_pending_ = false;
      this->pairing_cancelled_ = true;
      this->hid_pairing_ = false;
      this->pairing_started_ms_ = 0;
      this->classic_pairing_passkey_.clear();
      this->pair_error_ =
          "The HID connection timed out. Put the remote back into pairing mode, then refresh the device list and retry.";
      this->next_classic_discovery_ms_ = millis() + 250;
    }
    if (this->guided_trial_active_ && this->guided_press_seen_ &&
        this->guided_nonrelease_pending_ &&
        this->hid_transport_ == ESP_HID_TRANSPORT_BT) {
      const bool short_release_missing =
          this->current_variant_ == "short" &&
          millis() - this->guided_last_report_ms_ >= 500;
      const bool long_release_missing =
          this->current_variant_ == "long" &&
          millis() - this->guided_press_started_ms_ >= 2000 &&
          millis() - this->guided_last_report_ms_ >= 600;
      if (short_release_missing || long_release_missing) {
        // Harmony omits the neutral report for some keyboard and consumer
        // commands. End the action after the report train becomes quiet and
        // retain an explicitly marked inferred release for deterministic replay.
        this->infer_guided_release_locked_();
      }
    }
    if (this->guided_trial_active_ && this->guided_press_seen_ &&
        this->current_variant_ == "long" &&
        this->guided_intermediate_release_seen_ &&
        !this->guided_long_signal_seen_ &&
        !this->guided_release_requested_ &&
        millis() - this->guided_press_started_ms_ >= 2000 &&
        millis() - this->guided_last_report_ms_ >= 600) {
      // A few Harmony commands, notably Menu, emit a complete short-shaped HID
      // pulse immediately and provide only local haptic feedback for the long
      // hold. There is no alternate HID code to wait for. Retain the report
      // sequence we actually observed, mark its release as inferred evidence,
      // and complete after the requested hold window without requiring a
      // second physical press.
      if (!this->current_reports_.empty())
        this->current_reports_.back().inferred = true;
      this->guided_release_requested_ = true;
      this->guided_deferred_complete_ms_ = millis() + 1000;
      this->guided_error_.clear();
    }
    if (this->guided_trial_active_ && this->guided_release_requested_ &&
        static_cast<int32_t>(millis() - this->guided_deferred_complete_ms_) >= 0) {
      this->finish_trial_locked_();
      this->guided_trial_active_ = false;
      this->guided_trial_complete_ = true;
      this->guided_release_requested_ = false;
    }
  }
  if (timed_out_pairing_device != nullptr)
    esp_hidh_dev_close(timed_out_pairing_device);
  if (pairing_timed_out)
    this->schedule_scan_restart_();
  const bool pressed = this->confirmation_button_pin_ != nullptr &&
                       this->confirmation_button_pin_->digital_read();
  if (pressed != this->front_button_pressed_) {
    this->front_button_pressed_ = pressed;
    if (pressed)
      this->start_press_();
    else
      this->stop_press_();
  }
  if (wifi::global_wifi_component->is_connected() && this->http_server_ == nullptr &&
      millis() >= this->next_http_attempt_ms_) {
    this->next_http_attempt_ms_ = millis() + 5000;
    this->start_http_server_();
  }
}

void ESP32RemoteConfig::dump_config() {
  ESP_LOGCONFIG(TAG,
                "ESP32 REMOTE learner:\n"
                "  UI port: %u (HTTP authentication %s)\n"
                "  BLE HID host: %s\n"
                "  Capture persistence: browser download only",
                this->http_port_, this->basic_authorisation_.empty() ? "disabled" : "required",
                this->hidh_initialised_ ? "ready" : "initialising");
}

bool ESP32RemoteConfig::parse_device(const esp32_ble_tracker::ESPBTDevice &device) {
  if (!this->learner_mode_)
    return false;
  const auto &scan = device.get_scan_result();
  const size_t raw_length = std::min<size_t>(scan.adv_data_len + scan.scan_rsp_len, sizeof(scan.ble_adv));
  DeviceCandidate candidate{ESP_HID_TRANSPORT_BLE, static_cast<uint8_t>(device.get_address_type()),
                            static_cast<int8_t>(device.get_rssi()), device.address_str(), device.get_name(),
                            0, 0, 0, 0, 0};
  std::vector<uint8_t> raw(scan.ble_adv, scan.ble_adv + raw_length);
  static const std::vector<uint8_t> xgimi_pairing_field =
      {0x07, 0xFF, 0x0D, 0x00, 0x38, 0x38, 0x02, 0x00, 0x00, 0x01};
  const bool xgimi_pairing_advertisement =
      std::search(raw.begin(), raw.end(), xgimi_pairing_field.begin(),
                  xgimi_pairing_field.end()) != raw.end();
  const uint32_t now = millis();
  const std::string packet_signature =
      str_sprintf("%u:%u:%u:%s", static_cast<unsigned>(scan.ble_evt_type),
                  static_cast<unsigned>(scan.adv_data_len),
                  static_cast<unsigned>(scan.scan_rsp_len),
                  hex_bytes(scan.ble_adv, raw_length).c_str());
  static std::string last_xgimi_packet_signature;
  const bool directed_advertisement =
      scan.ble_evt_type == ESP_BLE_EVT_CONN_DIR_ADV;
  if (directed_advertisement) {
    if (this->directed_advertisement_summary_reported_) {
      this->directed_advertisement_count_ = 0;
      this->directed_advertisement_first_ms_ = now;
    }
    this->directed_advertisement_count_++;
    this->directed_advertisement_last_ms_ = now;
    this->directed_advertisement_summary_reported_ = false;
  }
  if ((xgimi_pairing_advertisement || directed_advertisement) &&
      (packet_signature != last_xgimi_packet_signature ||
       this->last_xgimi_pairing_packet_log_ms_ == 0 ||
       now - this->last_xgimi_pairing_packet_log_ms_ >= 500)) {
    last_xgimi_packet_signature = packet_signature;
    this->last_xgimi_pairing_packet_log_ms_ = now;
    ESP_LOGI(TAG,
             "%s at_ms=%u address=%s address_type=%u event_type=%u rssi=%d adv_len=%u scan_rsp_len=%u raw=%s",
             directed_advertisement ? "DIRECTED_ADVERTISEMENT" :
                                      "XGIMI_PAIRING_PACKET",
             static_cast<unsigned>(now), candidate.address.c_str(),
             static_cast<unsigned>(candidate.address_type),
             static_cast<unsigned>(scan.ble_evt_type), static_cast<int>(candidate.rssi),
             static_cast<unsigned>(scan.adv_data_len), static_cast<unsigned>(scan.scan_rsp_len),
             hex_bytes(scan.ble_adv, raw_length).c_str());
  }
  std::lock_guard<std::mutex> lock(this->mutex_);
  const bool is_background = !this->power_sequence_active_;
  auto found = std::find_if(this->devices_.begin(), this->devices_.end(), [&](const DeviceCandidate &item) {
    return item.address == candidate.address && item.transport == candidate.transport;
  });
  if (found == this->devices_.end()) {
    if (this->devices_.size() >= MAX_RETAINED_DEVICES)
      this->devices_.erase(this->devices_.begin());
    candidate.background_advertisements = is_background ? 1 : 0;
    this->devices_.push_back(candidate);
    found = this->devices_.end() - 1;
  } else {
    found->address_type = candidate.address_type;
    found->rssi = candidate.rssi;
    if (!candidate.name.empty())
      found->name = candidate.name;
    if (is_background && found->background_advertisements < UINT16_MAX)
      found->background_advertisements++;
  }
  found->last_seen_ms = now;
  const bool target_role = this->capture_role_ == "target";
  const bool saved_peer_candidate = target_role
      ? (!this->persisted_target_address_.empty() &&
         this->persisted_target_address_ == candidate.address &&
         this->persisted_target_transport_ == candidate.transport)
      : (!this->persisted_controller_address_.empty() &&
         this->persisted_controller_address_ == candidate.address &&
         this->persisted_controller_transport_ == candidate.transport);
  if ((this->hid_pair_complete_ || saved_peer_candidate) &&
      !this->hid_connected_ && !this->hid_pairing_ &&
      this->pairing_transport_ == ESP_HID_TRANSPORT_BLE &&
      this->pairing_address_ == candidate.address &&
      static_cast<int32_t>(millis() - this->next_hid_reconnect_ms_) >= 0) {
    // Battery BLE remotes commonly close their idle HID connection after
    // bonding. Their next button press makes them advertise again; use that
    // observation to reopen the saved HID peer automatically.
    this->hid_reconnect_pending_ = true;
  }
  // Active scanning may deliver the counter-bearing advertisement without a
  // local name, then the scan response with the name. Correlate them through
  // the stable address and the candidate name retained above.
  const std::string raw_payload = hex_bytes(scan.ble_adv, raw_length);
  if (this->pairing_signal_capture_active_ &&
      (this->wake_address_.empty() || candidate.address == this->wake_address_ ||
       xgimi_pairing_advertisement)) {
    auto pairing_record = std::find_if(
        this->pairing_advertisements_.begin(), this->pairing_advertisements_.end(),
        [&](const AdvertisementCapture &item) {
          return item.address == candidate.address && item.payload == raw_payload;
        });
    if (pairing_record != this->pairing_advertisements_.end()) {
      pairing_record->at_ms = now;
      pairing_record->rssi = candidate.rssi;
      pairing_record->name = found->name;
      if (pairing_record->duplicate_count < UINT16_MAX)
        pairing_record->duplicate_count++;
    } else if (this->pairing_advertisements_.size() < 12) {
      this->pairing_advertisements_.push_back(
          {now, 0, candidate.rssi, candidate.address_type, candidate.address,
           found->name, raw_payload, 1});
    }
  }
  if (this->power_sequence_active_ && this->press_active_ &&
      candidate.address == this->wake_capture_address_) {
    // Step 1 already identifies the original remote. Restrict Power On
    // evidence to that exact address so background advertisers cannot affect
    // the result. A quiet gap still separates repeated button-press bursts.
    const uint16_t elapsed_second = std::min<uint32_t>(
        10, ((now - this->power_capture_started_ms_) / 1000) + 1);
    this->current_press_id_ = std::max<uint16_t>(this->current_press_id_, elapsed_second);
    if (found->foreground_advertisements < UINT16_MAX)
      found->foreground_advertisements++;
    const bool new_burst = found->last_foreground_advertisement_ms == 0 ||
                           now - found->last_foreground_advertisement_ms >= 600;
    if (new_burst) {
      if (found->last_foreground_burst_ms != 0) {
        const uint32_t interval_ms = now - found->last_foreground_burst_ms;
        if (interval_ms >= 650 && interval_ms <= 1600 &&
            found->regular_foreground_intervals < UINT16_MAX)
          found->regular_foreground_intervals++;
      }
      found->last_foreground_burst_ms = now;
      if (found->foreground_presses < UINT16_MAX)
        found->foreground_presses++;
    }
    found->last_foreground_advertisement_ms = now;
    found->last_foreground_press = found->foreground_presses;
    this->foreground_advertisement_count_++;
    {
      auto retained = std::find_if(
          this->advertisements_.begin(), this->advertisements_.end(),
          [&](const AdvertisementCapture &item) {
            return item.address == candidate.address && item.payload == raw_payload;
          });
      if (retained != this->advertisements_.end()) {
        retained->at_ms = millis();
        retained->rssi = candidate.rssi;
        retained->press_id = found->foreground_presses;
        retained->name = found->name;
        if (retained->duplicate_count < UINT16_MAX)
          retained->duplicate_count++;
      } else {
        const auto records_for_address = std::count_if(
            this->advertisements_.begin(), this->advertisements_.end(),
            [&](const AdvertisementCapture &item) {
              return item.address == candidate.address;
            });
        if (records_for_address >= 4) {
          // Four distinct variants are enough to infer a static packet or a
          // small rolling field. Replace this source's oldest variant instead
          // of allowing any continuously advertising device to monopolise the
          // bounded evidence pool.
          auto oldest = this->advertisements_.end();
          for (auto item = this->advertisements_.begin();
               item != this->advertisements_.end(); ++item) {
            if (item->address == candidate.address &&
                (oldest == this->advertisements_.end() || item->at_ms < oldest->at_ms))
              oldest = item;
          }
          if (oldest != this->advertisements_.end()) {
            *oldest = {millis(), found->foreground_presses, candidate.rssi,
                       candidate.address_type, candidate.address, found->name,
                       raw_payload, 1};
          }
          return false;
        }
        if (this->advertisements_.size() >= MAX_RETAINED_ADVERTISEMENTS) {
          const auto retention_priority = [&](const std::string &address) {
            const auto device = std::find_if(
                this->devices_.begin(), this->devices_.end(),
                [&](const DeviceCandidate &item) { return item.address == address; });
            if (device == this->devices_.end())
              return uint16_t{0};
            const uint16_t activity =
                std::min<uint16_t>(device->foreground_advertisements, 20);
            const uint16_t capture_novelty =
                device->background_advertisements == 0 ? 30 : 0;
            const uint16_t signal = static_cast<uint16_t>(
                std::max<int>(0, std::min<int>(12, (device->rssi + 100) / 4)));
            return static_cast<uint16_t>(activity + capture_novelty + signal);
          };
          const auto weakest = std::min_element(
              this->advertisements_.begin(), this->advertisements_.end(),
              [&](const AdvertisementCapture &left, const AdvertisementCapture &right) {
                return retention_priority(left.address) < retention_priority(right.address);
              });
          if (weakest != this->advertisements_.end() &&
              retention_priority(weakest->address) < retention_priority(candidate.address))
            this->advertisements_.erase(weakest);
        }
        if (this->advertisements_.size() < MAX_RETAINED_ADVERTISEMENTS) {
          this->advertisements_.push_back({millis(), found->foreground_presses,
                                           candidate.rssi,
                                           candidate.address_type, candidate.address,
                                           found->name, raw_payload, 1});
        }
      }
    }
  }
  return false;
}

void ESP32RemoteConfig::handle_bt_gap_event_(esp_bt_gap_cb_event_t event,
                                          esp_bt_gap_cb_param_t *param) {
  if (event == ESP_BT_GAP_DISC_RES_EVT) {
    std::string name;
    int8_t rssi = -127;
    uint32_t cod_value = 0;
    for (int index = 0; index < param->disc_res.num_prop; index++) {
      const auto &property = param->disc_res.prop[index];
      if (property.type == ESP_BT_GAP_DEV_PROP_BDNAME && property.val != nullptr) {
        name.assign(static_cast<const char *>(property.val), property.len);
      } else if (property.type == ESP_BT_GAP_DEV_PROP_RSSI && property.val != nullptr) {
        rssi = *static_cast<int8_t *>(property.val);
      } else if (property.type == ESP_BT_GAP_DEV_PROP_COD && property.val != nullptr) {
        std::memcpy(&cod_value, property.val, std::min<size_t>(property.len, sizeof(cod_value)));
      } else if (property.type == ESP_BT_GAP_DEV_PROP_EIR && property.val != nullptr && name.empty()) {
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
    const auto *cod = reinterpret_cast<const esp_bt_cod_t *>(&cod_value);
    if (cod->major != ESP_BT_COD_MAJOR_DEV_PERIPHERAL && name.empty())
      return;
    DeviceCandidate candidate{ESP_HID_TRANSPORT_BT, 0, rssi,
                              address_string(param->disc_res.bda), name, 0, 0, 0, 0, 0};
    std::lock_guard<std::mutex> lock(this->mutex_);
    auto found = std::find_if(this->devices_.begin(), this->devices_.end(),
                              [&](const DeviceCandidate &item) {
                                return item.address == candidate.address &&
                                       item.transport == ESP_HID_TRANSPORT_BT;
                              });
    if (found == this->devices_.end()) {
      if (this->devices_.size() >= MAX_RETAINED_DEVICES)
        this->devices_.erase(this->devices_.begin());
      this->devices_.push_back(candidate);
    } else {
      found->rssi = candidate.rssi;
      if (!candidate.name.empty())
        found->name = candidate.name;
    }
  } else if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->classic_discovery_active_ =
        param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED;
    ESP_LOGI(TAG, "Classic discovery %s",
             this->classic_discovery_active_ ? "started" : "stopped");
    if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
      if (this->classic_refresh_state_ == ClassicRefreshState::SCANNING) {
        // Keep an explicitly opened picker searching across inquiry cycles.
        this->classic_refresh_state_ = ClassicRefreshState::WAITING_TO_START;
        this->next_classic_discovery_ms_ = millis() + 100;
      } else if (this->classic_refresh_state_ == ClassicRefreshState::WAITING_TO_START) {
        // An existing background inquiry was cancelled before the explicit
        // search began. Start the requested inquiry now.
        this->next_classic_discovery_ms_ = millis() + 100;
      } else {
        this->next_classic_discovery_ms_ = millis() + 2500;
      }
    }
  } else if (event == ESP_BT_GAP_KEY_NOTIF_EVT) {
    char passkey[7];
    std::snprintf(passkey, sizeof(passkey), "%06" PRIu32, param->key_notif.passkey);
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->classic_pairing_passkey_ = passkey;
    ESP_LOGI(TAG, "Classic Bluetooth pairing code: %s", passkey);
  } else if (event == ESP_BT_GAP_PIN_REQ_EVT) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->classic_pairing_passkey_ = param->pin_req.min_16_digit
                                         ? "0000000000000000"
                                         : "1234";
    ESP_LOGI(TAG, "Classic Bluetooth legacy PIN requested; display %s",
             this->classic_pairing_passkey_.c_str());
  } else if (event == ESP_BT_GAP_AUTH_CMPL_EVT) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
      const std::string address = address_string(param->auth_cmpl.bda);
      const auto name_length =
          strnlen(reinterpret_cast<const char *>(param->auth_cmpl.device_name),
                  ESP_BT_GAP_MAX_BDNAME_LEN);
      const std::string name(reinterpret_cast<const char *>(param->auth_cmpl.device_name),
                             name_length);
      auto found = std::find_if(this->devices_.begin(), this->devices_.end(),
                                [&](const DeviceCandidate &item) {
                                  return item.transport == ESP_HID_TRANSPORT_BT &&
                                         item.address == address;
                                });
      if (found == this->devices_.end()) {
        if (this->devices_.size() >= MAX_RETAINED_DEVICES)
          this->devices_.erase(this->devices_.begin());
        this->devices_.push_back(
            {ESP_HID_TRANSPORT_BT, 0, -127, address, name, 0, 0, 0, 0});
      } else if (!name.empty()) {
        found->name = name;
      }
      this->classic_pairing_passkey_.clear();
      this->pair_error_.clear();
      ESP_LOGI(TAG, "Classic authentication succeeded for %s", address.c_str());
      if (!name.empty() && address == this->persisted_controller_address_) {
        this->persisted_controller_name_ = name;
        nvs_handle_t controller_handle;
        if (nvs_open(CONTROLLER_NVS_NAMESPACE, NVS_READWRITE,
                     &controller_handle) == ESP_OK) {
          esp_err_t save_result = nvs_set_str(controller_handle,
                                              CONTROLLER_NAME_KEY, name.c_str());
          if (save_result == ESP_OK)
            save_result = nvs_commit(controller_handle);
          nvs_close(controller_handle);
          if (save_result != ESP_OK)
            ESP_LOGW(TAG, "Could not persist recovered universal-remote name: %s",
                     esp_err_to_name(save_result));
        }
      }
      // Authentication may complete while the picker is open, but the HID
      // channel is opened only after the user selects this row and presses
      // Pair. Automatically opening here raced the manual request and could
      // leave Harmony bonded while SDP failed with raw status 7.
    } else {
      char message[190];
      std::snprintf(message, sizeof(message),
                    "Classic Bluetooth authentication failed (status 0x%03X). Put Harmony back into pairing mode and retry the displayed pairing code.",
                    static_cast<unsigned>(param->auth_cmpl.stat));
      this->pair_error_ = message;
      this->hid_pairing_ = false;
      this->pairing_cancelled_ = true;
      this->pairing_started_ms_ = 0;
      ESP_LOGW(TAG, "Classic Bluetooth authentication failed with status 0x%03X",
               static_cast<unsigned>(param->auth_cmpl.stat));
    }
  }
}

void ESP32RemoteConfig::service_classic_discovery_() {
  bool explicit_refresh = false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    // Target remotes are BLE in stage one. Do not let background Classic
    // inquiry or a saved Harmony bond consume the radio while learning one.
    if (this->capture_role_ != "control" &&
        this->classic_refresh_state_ == ClassicRefreshState::IDLE)
      return;
    if (!this->hidh_initialised_ || this->hid_connected_ || this->hid_pairing_ ||
        static_cast<int32_t>(millis() - this->next_classic_discovery_ms_) < 0)
      return;
    explicit_refresh =
        this->classic_refresh_state_ == ClassicRefreshState::WAITING_TO_START;
  }
  const esp_err_t result =
      esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 0x04, 0);
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (result == ESP_OK) {
      // Treat a successfully requested inquiry as active immediately. The GAP
      // STARTED event follows asynchronously; without this guard a quick Pair
      // click could open SDP in the small gap before that event arrived.
      this->classic_discovery_active_ = true;
      this->next_classic_discovery_ms_ = millis() + 7000;
      if (explicit_refresh)
        this->classic_refresh_state_ = ClassicRefreshState::SCANNING;
    } else {
      this->next_classic_discovery_ms_ =
          millis() + (result == ESP_ERR_INVALID_STATE && explicit_refresh ? 100 : 3000);
    }
  }
  if (result != ESP_OK && result != ESP_ERR_INVALID_STATE)
    ESP_LOGW(TAG, "Could not start Classic Bluetooth discovery: %s", esp_err_to_name(result));
}

void ESP32RemoteConfig::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                         esp_ble_gattc_cb_param_t *param) {
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->hid_pairing_) {
      if (event == ESP_GATTC_OPEN_EVT) {
        uint8_t pairing_bda[6];
        if (parse_address(this->pairing_address_, pairing_bda) &&
            std::memcmp(pairing_bda, param->open.remote_bda, sizeof(pairing_bda)) == 0) {
          this->pairing_gatt_status_ = param->open.status;
          this->pairing_gatt_opened_ = param->open.status == ESP_GATT_OK;
        }
      } else if (event == ESP_GATTC_SEARCH_RES_EVT &&
                 param->search_res.srvc_id.uuid.len == ESP_UUID_LEN_16 &&
                 param->search_res.srvc_id.uuid.uuid.uuid16 == ESP_GATT_UUID_HID_SVC) {
        this->pairing_hid_service_seen_ = true;
      } else if (event == ESP_GATTC_SEARCH_CMPL_EVT && param->search_cmpl.status != ESP_GATT_OK) {
        this->pairing_gatt_status_ = param->search_cmpl.status;
      }
    }
  }
  if (!esp32_remote_hid_client::owns_event(this->hidh_initialised_, this->hidh_initialising_,
                                           this->hidh_gattc_if_, event, gattc_if, param))
    return;
  esp_hidh_gattc_event_handler(event, gattc_if, param);
}

void ESP32RemoteConfig::hidh_callback_(void *arg, esp_event_base_t, int32_t id, void *event_data) {
  auto *self = static_cast<ESP32RemoteConfig *>(arg);
  if (self != nullptr)
    self->handle_hidh_event_(static_cast<esp_hidh_event_t>(id),
                             static_cast<esp_hidh_event_data_t *>(event_data));
}

void ESP32RemoteConfig::hidh_init_task_(void *arg) {
  auto *self = static_cast<ESP32RemoteConfig *>(arg);
  if (self != nullptr)
    self->initialise_hidh_();
  vTaskDelete(nullptr);
}

void ESP32RemoteConfig::pair_open_task_(void *arg) {
  auto *self = static_cast<ESP32RemoteConfig *>(arg);
  if (self != nullptr) {
    self->open_pending_pair_();
    self->pair_open_task_running_ = false;
  }
  vTaskDelete(nullptr);
}

void ESP32RemoteConfig::initialise_hidh_() {
  esp_hidh_config_t config{};
  config.callback = &ESP32RemoteConfig::hidh_callback_;
  config.event_stack_size = 4096;
  config.callback_arg = this;
  const esp_err_t err = esp_hidh_init(&config);
  this->hidh_initialised_ = err == ESP_OK;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (err == ESP_OK) {
      this->hidh_error_.clear();
    } else {
      this->hidh_error_ = esp_err_to_name(err);
      ESP_LOGE(TAG, "Could not initialise the Bluetooth HID host: %s", this->hidh_error_.c_str());
    }
  }
  if (err != ESP_OK)
    this->next_hidh_attempt_ms_ = millis() + 5000;
  this->hidh_initialising_ = false;
}

void ESP32RemoteConfig::handle_hidh_event_(esp_hidh_event_t event, esp_hidh_event_data_t *param) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  if (event == ESP_HIDH_OPEN_EVENT) {
    this->pairing_device_ = nullptr;
    this->pair_open_pending_ = false;
    this->pairing_started_ms_ = 0;
    if (this->pairing_cancelled_) {
      this->hid_pairing_ = false;
      if (param->open.status == ESP_OK && param->open.dev != nullptr)
        esp_hidh_dev_close(param->open.dev);
      return;
    }
    this->hid_pairing_ = false;
    this->hid_connected_ = param->open.status == ESP_OK;
    this->hid_report_ready_ = false;
    this->hid_report_error_.clear();
    this->hid_input_count_ = 0;
    this->last_hid_input_ms_ = 0;
    if (!this->hid_connected_) {
      this->next_hid_reconnect_ms_ = millis() + 1500;
      int raw_hidh_status = -1;
      if (param->open.dev != nullptr) {
        esp_hidh_dev_lock(param->open.dev);
        raw_hidh_status = param->open.dev->status;
        esp_hidh_dev_unlock(param->open.dev);
      }
      // IDF 5.5.5 retains a Classic wrapper after SDP failure so callers can
      // inject cached SDP data. Fresh pairing never does that: retaining it
      // poisons the next live-SDP retry with "Already Connected". Release it
      // only after this callback and IDF's postprocessor have both returned.
      if (raw_hidh_status == ESP_HIDH_ERR_SDP && param->open.dev != nullptr &&
          esp_hidh_dev_transport_get(param->open.dev) == ESP_HID_TRANSPORT_BT) {
        this->failed_pairing_device_ = param->open.dev;
        this->failed_pairing_cleanup_not_before_ms_ = millis() + 100;
      }
      if (this->pair_error_.empty()) {
        char message[224];
        if (raw_hidh_status == ESP_HIDH_ERR_SDP) {
          std::snprintf(
              message, sizeof(message),
              "Harmony's Classic Bluetooth SDP service was unavailable. Restart the Harmony Hub, reopen its Windows PC pairing screen, then scan and pair again.");
        } else {
          std::snprintf(message, sizeof(message),
                        "HID connection failed at %s (raw %d; public %s, 0x%08X).",
                        classic_hidh_status_name(raw_hidh_status), raw_hidh_status,
                        esp_err_to_name(param->open.status),
                        static_cast<unsigned>(param->open.status));
        }
        this->pair_error_ = message;
      }
      ESP_LOGE(TAG, "HID open failed at %s: raw status %d, public status %s (0x%08X)",
               classic_hidh_status_name(raw_hidh_status), raw_hidh_status,
               esp_err_to_name(param->open.status),
               static_cast<unsigned>(param->open.status));
      this->classic_pairing_passkey_.clear();
      this->schedule_scan_restart_();
      return;
    }
    this->classic_pairing_passkey_.clear();
    this->pair_error_.clear();
    const uint8_t *connected_address = esp_hidh_dev_bda_get(param->open.dev);
    const std::string connected_address_text =
        connected_address == nullptr ? "" : address_string(connected_address);
    if (!this->pairing_address_.empty() && !connected_address_text.empty() &&
        connected_address_text != this->pairing_address_) {
      ESP_LOGW(TAG, "Closing unexpected HID peer %s while waiting for %s",
               connected_address_text.c_str(), this->pairing_address_.c_str());
      this->hid_connected_ = false;
      this->hid_pair_complete_ = false;
      esp_hidh_dev_close(param->open.dev);
      return;
    }
    if (this->capture_role_ != "control" && !connected_address_text.empty() &&
        connected_address_text == this->persisted_controller_address_) {
      // Harmony can initiate its bonded Classic connection even when the
      // learner is capturing the target remote. It is unrelated to that pass
      // and consumes the same scarce heap/radio resources as BLE scanning.
      ESP_LOGI(TAG,
               "Closing saved universal remote %s during target-remote capture",
               connected_address_text.c_str());
      this->hid_connected_ = false;
      this->next_hid_reconnect_ms_ = millis() + 1500;
      esp_hidh_dev_close(param->open.dev);
      return;
    }
    this->hid_device_ = param->open.dev;
    this->hid_transport_ = esp_hidh_dev_transport_get(param->open.dev);
    if (this->hid_transport_ == ESP_HID_TRANSPORT_BLE) {
      ESP_LOGI(TAG, "BLE HID attribute map follows (captured from the connected remote)");
      esp_hidh_dev_dump(param->open.dev, stdout);
    }
    // An open HID transport is not proof that input reports are usable. Both
    // original and universal remotes remain unconfirmed until a real non-zero
    // input report arrives from the device tracked for the current role.
    this->hid_pair_complete_ = false;
    if (connected_address != nullptr) {
      if (this->pairing_address_.empty())
        this->pairing_address_ = connected_address_text;
      auto candidate = std::find_if(
          this->devices_.begin(), this->devices_.end(),
          [&](const DeviceCandidate &item) {
            return item.transport == this->hid_transport_ &&
                   item.address == connected_address_text;
          });
      if (this->pairing_name_.empty() && candidate != this->devices_.end())
        this->pairing_name_ = candidate->name;
    }
    const char *name = esp_hidh_dev_name_get(param->open.dev);
    if (name != nullptr && name[0] != '\0') {
      this->hid_name_ = name;
    } else if (!this->pairing_name_.empty()) {
      this->hid_name_ = this->pairing_name_;
    } else {
      this->hid_name_ = this->hid_transport_ == ESP_HID_TRANSPORT_BT
                            ? "Classic Bluetooth HID remote"
                            : "BLE HID remote";
    }
    if (!this->capture_name_custom_)
      this->capture_name_ = this->hid_name_.empty() ? "Remote" : this->hid_name_;
    const char *manufacturer = esp_hidh_dev_manufacturer_get(param->open.dev);
    const char *serial = esp_hidh_dev_serial_get(param->open.dev);
    this->identity_manufacturer_ = manufacturer == nullptr ? "" : manufacturer;
    this->identity_model_ = this->hid_name_;
    this->identity_serial_number_ = serial == nullptr ? "" : serial;
    this->identity_firmware_revision_.clear();
    // esp_hidh declares an appearance getter but the original ESP32 HID host
    // library does not provide its implementation. Known profiles fill this
    // from their validated identity; unknown devices safely leave it unset.
    this->identity_appearance_ = 0;
    this->identity_vendor_id_source_ = 2;
    this->identity_vendor_id_ = esp_hidh_dev_vendor_id_get(param->open.dev);
    this->identity_product_id_ = esp_hidh_dev_product_id_get(param->open.dev);
    this->identity_product_version_ = esp_hidh_dev_version_get(param->open.dev);
    size_t map_count = 0;
    esp_hid_raw_report_map_t *maps = nullptr;
    if (esp_hidh_dev_report_maps_get(param->open.dev, &map_count, &maps) == ESP_OK) {
      this->hid_descriptor_.clear();
      for (size_t index = 0; index < map_count; index++)
        this->hid_descriptor_ += hex_bytes(maps[index].data, maps[index].len);
    }
    // ESP-IDF's Classic HID host has already parsed the SDP report map by the
    // time OPEN succeeds.  Harmony also opens in Report Protocol itself.  An
    // extra SET_PROTOCOL control transaction was observed to leave Harmony
    // paired in its app while the ESP32 subsequently closed with raw status 6.
    // Listen immediately and use the first input report as end-to-end proof.
    this->hid_report_ready_ = true;
    this->identify_known_profile_locked_();
    if (this->active_known_profile_ != nullptr) {
      const auto &known = *this->active_known_profile_;
      if (this->identity_manufacturer_.empty()) this->identity_manufacturer_ = known.manufacturer;
      if (this->identity_model_.empty()) this->identity_model_ = known.model;
      if (this->identity_serial_number_.empty()) this->identity_serial_number_ = known.serial_number;
      this->identity_firmware_revision_ = known.firmware_revision;
      if (this->identity_appearance_ == 0) this->identity_appearance_ = known.appearance;
      this->identity_vendor_id_source_ = known.vendor_id_source;
      if (this->identity_vendor_id_ == 0) this->identity_vendor_id_ = known.vendor_id;
      if (this->identity_product_id_ == 0) this->identity_product_id_ = known.product_id;
      if (this->identity_product_version_ == 0)
        this->identity_product_version_ = known.product_version;
    }
    ESP_LOGI(TAG, "HID input ready: %s at %s over %s; waiting for a real report",
             this->hid_name_.c_str(), this->pairing_address_.c_str(),
             transport_name(this->hid_transport_));
  } else if (event == ESP_HIDH_INPUT_EVENT) {
    if (param->input.dev == nullptr || param->input.dev != this->hid_device_) {
      ESP_LOGW(TAG, "Ignoring HID input from a device that is not active for the current capture role");
      return;
    }
    this->hid_report_ready_ = true;
    this->hid_report_error_.clear();
    this->hid_input_count_++;
    this->last_hid_input_ms_ = millis();
    this->observe_input_(param->input.report_id, param->input.map_index,
                         param->input.usage, param->input.data, param->input.length);
    const uint8_t *input_address = esp_hidh_dev_bda_get(param->input.dev);
    ESP_LOGI(TAG,
             "HID input report #%u from %s: usage=%u map=%u id=%u length=%u data=%s",
             static_cast<unsigned>(this->hid_input_count_),
             input_address == nullptr ? "unknown" : address_string(input_address).c_str(),
             static_cast<unsigned>(param->input.usage),
             static_cast<unsigned>(param->input.map_index),
             static_cast<unsigned>(param->input.report_id),
             static_cast<unsigned>(param->input.length),
             hex_bytes(param->input.data, param->input.length).c_str());
    const bool released = is_release_report(param->input.data, param->input.length);
    const bool real_input = param->input.length > 0 && !released;
    if (!this->hid_pair_complete_ && real_input) {
      this->hid_pair_complete_ = true;
      const uint8_t *controller_address = esp_hidh_dev_bda_get(param->input.dev);
      nvs_handle_t controller_handle;
      if (controller_address != nullptr &&
          nvs_open(CONTROLLER_NVS_NAMESPACE, NVS_READWRITE, &controller_handle) == ESP_OK) {
        const bool target_role = this->capture_role_ == "target";
        const char *address_key = target_role ? TARGET_REMOTE_ADDRESS_KEY : CONTROLLER_ADDRESS_KEY;
        const char *name_key = target_role ? TARGET_REMOTE_NAME_KEY : CONTROLLER_NAME_KEY;
        const char *transport_key = target_role ? TARGET_REMOTE_TRANSPORT_KEY : CONTROLLER_TRANSPORT_KEY;
        esp_err_t save_result = nvs_set_blob(controller_handle, address_key,
                                             controller_address, ESP_BD_ADDR_LEN);
        if (save_result == ESP_OK)
          save_result = nvs_set_str(controller_handle, name_key, this->hid_name_.c_str());
        if (save_result == ESP_OK)
          save_result = nvs_set_u8(controller_handle, transport_key,
                                   static_cast<uint8_t>(this->hid_transport_));
        if (!target_role && save_result == ESP_OK)
          save_result = nvs_set_u8(controller_handle, CONTROLLER_PAIRING_MODE_KEY, 0);
        if (save_result == ESP_OK)
          save_result = nvs_commit(controller_handle);
        nvs_close(controller_handle);
        if (save_result != ESP_OK) {
          ESP_LOGW(TAG, "Could not persist verified %s address: %s",
                   target_role ? "original remote" : "universal remote",
                   esp_err_to_name(save_result));
        } else if (target_role) {
          this->persisted_target_address_ = address_string(controller_address);
          this->persisted_target_name_ = this->hid_name_;
          this->persisted_target_transport_ = this->hid_transport_;
        } else {
          this->persisted_controller_address_ = address_string(controller_address);
          this->persisted_controller_name_ = this->hid_name_;
          this->persisted_controller_transport_ = this->hid_transport_;
        }
      }
    } else if (!this->hid_pair_complete_ && released) {
      ESP_LOGI(TAG, "Neutral HID release observed; still waiting for a real input report");
    }
    if (!this->trial_active_)
      return;
    if (this->guided_trial_active_ && !this->guided_press_seen_ && released)
      return;
    const ReportCapture report =
        {millis() - this->trial_started_ms_, param->input.report_id, param->input.map_index,
         param->input.usage, hex_bytes(param->input.data, param->input.length)};
    if (this->current_reports_.size() < 256) {
      this->current_reports_.push_back(report);
    }
    if (this->guided_trial_active_) {
      this->guided_last_report_ms_ = millis();
      if (!released && !this->guided_press_seen_) {
        this->guided_press_seen_ = true;
        this->guided_press_started_ms_ = millis();
        this->guided_nonrelease_pending_ = true;
        if (this->current_variant_ == "long" &&
            this->guided_report_differs_from_short_locked_(report))
          this->guided_long_signal_seen_ = true;
        this->guided_error_.clear();
      } else if (!released && this->guided_press_seen_) {
        this->guided_nonrelease_pending_ = true;
        if (this->guided_intermediate_release_seen_)
          this->guided_long_signal_seen_ = true;
      } else if (released && this->guided_press_seen_ && this->guided_nonrelease_pending_) {
        const uint32_t held_ms = millis() - this->guided_press_started_ms_;
        this->guided_nonrelease_pending_ = false;
        if (this->current_variant_ == "long" && this->guided_long_signal_seen_) {
          // Some remotes emit the distinct long code as a brief HID pulse after
          // the physical hold. Its zero report is not the user's release, so
          // keep the prompt visible briefly before advancing automatically.
          this->guided_release_requested_ = true;
          this->guided_deferred_complete_ms_ = millis() + 1000;
          this->guided_error_.clear();
        } else if (this->current_variant_ == "long" && held_ms < 800) {
          // Some remotes emit a complete short-code press/release immediately,
          // then emit a different code after the physical button has been held.
          // Preserve that first sequence and continue listening so the learned
          // long action contains every report transition.
          this->guided_intermediate_release_seen_ = true;
          this->guided_error_.clear();
        } else {
          this->finish_trial_locked_();
          this->guided_trial_active_ = false;
          this->guided_trial_complete_ = true;
        }
      }
    }
  } else if (event == ESP_HIDH_CLOSE_EVENT) {
    ESP_LOGI(TAG,
             "HID connection closed (reason %d; guided=%d, press=%d, reports=%u)",
             param->close.reason, this->guided_trial_active_, this->guided_press_seen_,
             static_cast<unsigned>(this->current_reports_.size()));
    if (this->hid_transport_ == ESP_HID_TRANSPORT_BLE &&
        this->guided_trial_active_ && this->guided_press_seen_ &&
        this->guided_nonrelease_pending_ && !this->current_reports_.empty()) {
      const uint32_t held_ms = millis() - this->guided_press_started_ms_;
      if (this->current_variant_ == "short" || this->guided_long_signal_seen_ ||
          held_ms >= 800) {
        // Some battery BLE remotes send the key-down report and immediately
        // close their HID connection instead of sending a neutral report.
        // Treat that close as the release boundary so a complete press can be
        // captured even though the browser never observes the brief session.
        this->infer_guided_release_locked_();
      } else {
        // A distinct long-press code may arrive in a later connection. Retain
        // the initial short-shaped pulse and keep the same trial armed until
        // the alternate code arrives or the normal long-hold timeout expires.
        this->guided_intermediate_release_seen_ = true;
        this->guided_nonrelease_pending_ = false;
        this->current_reports_.back().inferred = true;
        this->guided_last_report_ms_ = millis();
      }
    }
    this->hid_connected_ = false;
    this->hid_report_ready_ = false;
    this->next_hid_reconnect_ms_ = millis() + 100;
    if (this->hid_device_ == param->close.dev)
      this->hid_device_ = nullptr;
    if (this->pairing_device_ == param->close.dev)
      this->pairing_device_ = nullptr;
    if (this->bond_close_pending_)
      this->bond_close_pending_ = false;
    esp_hidh_dev_free(param->close.dev);
    this->schedule_scan_restart_();
  }
}

void ESP32RemoteConfig::service_failed_pair_cleanup_() {
  esp_hidh_dev_t *device = nullptr;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->failed_pairing_device_ == nullptr || this->pair_open_task_running_ ||
        static_cast<int32_t>(millis() -
                             this->failed_pairing_cleanup_not_before_ms_) < 0)
      return;
    device = this->failed_pairing_device_;
    this->failed_pairing_device_ = nullptr;
    this->failed_pairing_cleanup_not_before_ms_ = 0;
    if (this->pairing_device_ == device)
      this->pairing_device_ = nullptr;
  }
  const esp_err_t result = esp_hidh_dev_free_inner(device);
  if (result == ESP_OK) {
    ESP_LOGI(TAG, "Released failed Classic HID device so live SDP can be retried");
  } else {
    ESP_LOGW(TAG, "Could not release failed Classic HID device: %s",
             esp_err_to_name(result));
  }
}

void ESP32RemoteConfig::start_press_() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  if (!this->press_active_) {
    this->current_press_id_++;
    this->press_active_ = true;
  }
}

void ESP32RemoteConfig::stop_press_() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  if (!this->press_active_)
    return;
  this->press_active_ = false;
  this->completed_press_count_ = this->current_press_id_;
  this->evaluate_wake_candidate_();
}

void ESP32RemoteConfig::start_power_sequence_(const std::string &address) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const bool current_wake_valid =
      !this->wake_address_.empty() &&
      (this->wake_strategy_ == "static" || this->wake_strategy_ == "counter");
  // Keep the original backup across repeated failed attempts in the same edit
  // session. Only replace it when there is a new, valid configuration to save.
  if (current_wake_valid) {
    this->wake_backup_valid_ = true;
    this->wake_backup_address_ = this->wake_address_;
    this->wake_backup_candidate_address_ = this->wake_candidate_address_;
    this->wake_backup_candidate_name_ = this->wake_candidate_name_;
    this->wake_backup_candidate_presses_ = this->wake_candidate_presses_;
    this->wake_backup_candidate_advertisements_ = this->wake_candidate_advertisements_;
    this->wake_backup_candidate_confidence_ = this->wake_candidate_confidence_;
    this->wake_backup_strategy_ = this->wake_strategy_;
    this->wake_backup_payload_ = this->wake_payload_;
    this->wake_backup_company_id_ = this->wake_company_id_;
    this->wake_backup_has_company_id_ = this->wake_has_company_id_;
    this->wake_backup_counter_offset_ = this->wake_counter_offset_;
    this->wake_backup_counter_width_ = this->wake_counter_width_;
    this->wake_backup_counter_little_endian_ = this->wake_counter_little_endian_;
    this->wake_backup_counter_step_ = this->wake_counter_step_;
    this->wake_backup_counter_last_ = this->wake_counter_last_;
    this->wake_backup_uses_configured_token_ = this->wake_uses_configured_token_;
  }
  this->advertisements_.clear();
  this->wake_candidate_options_.clear();
  this->wake_capture_address_ = address;
  this->foreground_advertisement_count_ = 0;
  this->power_capture_started_ms_ = millis();
  this->current_press_id_ = 0;
  this->completed_press_count_ = 0;
  this->wake_address_.clear();
  this->wake_candidate_address_.clear();
  this->wake_candidate_name_.clear();
  this->wake_candidate_presses_ = 0;
  this->wake_candidate_advertisements_ = 0;
  this->wake_candidate_confidence_ = 0;
  this->wake_strategy_.clear();
  this->wake_payload_.clear();
  this->wake_company_id_ = 0;
  this->wake_has_company_id_ = false;
  this->wake_counter_offset_ = 0;
  this->wake_counter_width_ = 0;
  this->wake_counter_little_endian_ = false;
  this->wake_counter_step_ = 0;
  this->wake_counter_last_ = 0;
  this->wake_uses_configured_token_ = false;
  for (auto &device : this->devices_) {
    device.foreground_advertisements = 0;
    device.foreground_presses = 0;
    device.last_foreground_press = 0;
    device.last_foreground_advertisement_ms = 0;
    device.last_foreground_burst_ms = 0;
    device.regular_foreground_intervals = 0;
  }
  this->power_sequence_active_ = true;
  this->press_active_ = true;
  this->schedule_scan_restart_();
}

void ESP32RemoteConfig::cancel_power_sequence_() {
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->press_active_ = false;
    this->power_sequence_active_ = false;
    this->pairing_signal_capture_active_ = false;
    this->power_capture_started_ms_ = 0;
    this->advertisements_.clear();
    this->wake_candidate_options_.clear();
    this->wake_capture_address_.clear();
    this->foreground_advertisement_count_ = 0;
    this->current_press_id_ = 0;
    this->completed_press_count_ = 0;
    if (this->wake_backup_valid_) {
      this->wake_address_ = this->wake_backup_address_;
      this->wake_candidate_address_ = this->wake_backup_candidate_address_;
      this->wake_candidate_name_ = this->wake_backup_candidate_name_;
      this->wake_candidate_presses_ = this->wake_backup_candidate_presses_;
      this->wake_candidate_advertisements_ = this->wake_backup_candidate_advertisements_;
      this->wake_candidate_confidence_ = this->wake_backup_candidate_confidence_;
      this->wake_strategy_ = this->wake_backup_strategy_;
      this->wake_payload_ = this->wake_backup_payload_;
      this->wake_company_id_ = this->wake_backup_company_id_;
      this->wake_has_company_id_ = this->wake_backup_has_company_id_;
      this->wake_counter_offset_ = this->wake_backup_counter_offset_;
      this->wake_counter_width_ = this->wake_backup_counter_width_;
      this->wake_counter_little_endian_ = this->wake_backup_counter_little_endian_;
      this->wake_counter_step_ = this->wake_backup_counter_step_;
      this->wake_counter_last_ = this->wake_backup_counter_last_;
      this->wake_uses_configured_token_ = this->wake_backup_uses_configured_token_;
    }
    this->wake_backup_valid_ = false;
  }
  if (this->tracker_ != nullptr) {
    this->tracker_->set_scan_continuous(false);
    this->tracker_->stop_scan();
  }
}

void ESP32RemoteConfig::finish_power_sequence_() {
  bool sequence_complete = false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (!this->power_sequence_active_)
      return;
    this->press_active_ = false;
    this->power_sequence_active_ = false;
    this->pairing_signal_capture_active_ = false;
    this->completed_press_count_ = 10;
    this->current_press_id_ = 10;
    sequence_complete = true;
  }
  if (!sequence_complete)
    return;

  // Never call the ESP-IDF GAP scanner while holding the mutex used by its
  // advertisement callback. The callback may already be waiting for this
  // mutex when the tenth press completes; stopping the scanner from inside the
  // lock can otherwise deadlock until the task watchdog resets the ESP32.
  if (this->tracker_ != nullptr) {
    this->tracker_->set_scan_continuous(false);
    this->tracker_->stop_scan();
  }

  // The sequence is inactive before the scan-stop request, so any final
  // callback is classified as background evidence. Serialise with that callback
  // once more before analysing the completed foreground capture.
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->evaluate_wake_candidate_();
  // Ambiguous captures retain their bounded raw samples until the user chooses
  // a ranked candidate. A clear result can release them immediately.
  if (!this->wake_address_.empty()) {
    this->wake_backup_valid_ = false;
    this->advertisements_.clear();
  }
  this->wake_capture_address_.clear();
}

void ESP32RemoteConfig::evaluate_wake_candidate_() {
  uint16_t best_score = 0;
  uint16_t second_score = 0;
  uint16_t best_advertisements = 0;
  uint16_t second_advertisements = 0;
  this->wake_candidate_address_.clear();
  this->wake_candidate_name_.clear();
  this->wake_candidate_presses_ = 0;
  this->wake_candidate_advertisements_ = 0;
  this->wake_candidate_confidence_ = 0;
  this->wake_candidate_options_.clear();
  for (const auto &device : this->devices_) {
    const uint16_t advertisements = device.foreground_advertisements;
    const uint16_t presses = device.foreground_presses;
    if (advertisements == 0 || presses == 0)
      continue;
    const uint16_t regular_intervals = device.regular_foreground_intervals;
    const uint16_t coverage = std::min<uint16_t>(presses, 10) * 50 / 10;
    const uint16_t rhythm = presses <= 1
                                ? 0
                                : regular_intervals * 30 / (presses - 1);
    const uint16_t exclusivity = advertisements * 15 /
                                 (advertisements + device.background_advertisements);
    const uint16_t count_fit = presses <= 13 ? 5 : 0;
    const uint16_t score = std::min<uint16_t>(100, coverage + rhythm + exclusivity + count_fit);
    const bool plausible_ten_press_sequence =
        presses >= 6 && presses <= 13 && regular_intervals >= 4;
    const bool novel_active_signal =
        device.background_advertisements == 0 && advertisements >= 4;
    const uint16_t novel_score = std::min<uint16_t>(
        69, 40 + std::min<uint16_t>(20, advertisements / 2) +
                static_cast<uint16_t>(
                    std::max<int>(0, std::min<int>(9, (device.rssi + 90) / 5))));
    if ((plausible_ten_press_sequence && score >= 55) || novel_active_signal) {
      this->wake_candidate_options_.push_back(
          {device.address, device.name,
           plausible_ten_press_sequence ? score : novel_score,
           advertisements, presses});
    }
    if (!plausible_ten_press_sequence)
      continue;
    if (score > best_score || (score == best_score && advertisements > best_advertisements)) {
      second_score = best_score;
      second_advertisements = best_advertisements;
      best_score = score;
      best_advertisements = advertisements;
      this->wake_candidate_address_ = device.address;
      this->wake_candidate_name_ = device.name;
      this->wake_candidate_presses_ = presses;
    } else if (score > second_score) {
      second_score = score;
      second_advertisements = advertisements;
    }
  }
  this->wake_candidate_confidence_ = best_score;
  this->wake_candidate_advertisements_ = best_advertisements;
  std::sort(this->wake_candidate_options_.begin(), this->wake_candidate_options_.end(),
            [](const WakeCandidateOption &left, const WakeCandidateOption &right) {
              return left.score > right.score ||
                     (left.score == right.score &&
                      left.advertisements > right.advertisements);
            });
  if (this->wake_candidate_options_.size() > 4)
    this->wake_candidate_options_.resize(4);

  // XGIMI's counter advances around wake attempts, not once for every physical
  // press. Its packet can therefore look static throughout this ten-second
  // exercise. Prefer the hardware-validated packet structure even when the
  // remote omits its local name.
  struct KnownXgimiEvidence {
    std::string address;
    std::string name;
    uint16_t presses{0};
    uint16_t advertisements{0};
    uint16_t last_press{0};
    uint16_t variants{0};
  };
  std::vector<KnownXgimiEvidence> known_xgimi;
  for (const auto &item : this->advertisements_) {
    std::vector<uint8_t> raw;
    std::vector<uint8_t> manufacturer;
    if (!decode_hex(item.payload, raw) || !manufacturer_data(raw, manufacturer) ||
        !is_xgimi_wake_manufacturer(manufacturer))
      continue;
    auto found = std::find_if(known_xgimi.begin(), known_xgimi.end(),
                              [&](const KnownXgimiEvidence &evidence) {
                                return evidence.address == item.address;
                              });
    if (found == known_xgimi.end()) {
      known_xgimi.push_back(
          {item.address, item.name.empty() ? "XGIMI RC" : item.name, 0, 0, 0, 0});
      found = known_xgimi.end() - 1;
    }
    found->advertisements = std::min<uint32_t>(
        UINT16_MAX, static_cast<uint32_t>(found->advertisements) + item.duplicate_count);
    found->variants++;
    if (item.press_id != 0 && item.press_id != found->last_press) {
      found->last_press = item.press_id;
      found->presses++;
    }
  }
  const auto known = std::max_element(
      known_xgimi.begin(), known_xgimi.end(),
      [](const KnownXgimiEvidence &left, const KnownXgimiEvidence &right) {
        return left.presses < right.presses ||
               (left.presses == right.presses && left.advertisements < right.advertisements);
      });
  // Recognition happens only after generic collection. Two independently
  // retained variants with the validated manufacturer structure are stronger
  // evidence for this long-dwell remote than attempting to manufacture ten
  // gaps from its continuously repeated advertisements.
  const bool known_packet_evidence = known != known_xgimi.end() &&
                                     known->variants >= 2 &&
                                     known->advertisements >= 4;
  if (known != known_xgimi.end() && this->completed_press_count_ >= 10 &&
      known_packet_evidence) {
    this->wake_candidate_address_ = known->address;
    this->wake_candidate_name_ = known->name;
    this->wake_candidate_presses_ = known->presses;
    this->wake_candidate_advertisements_ = known->advertisements;
    this->wake_candidate_confidence_ = 100;
    this->wake_address_ = known->address;
    this->infer_wake_program_();
    return;
  }

  const auto best_device = std::find_if(
      this->devices_.begin(), this->devices_.end(), [&](const DeviceCandidate &device) {
        return device.address == this->wake_candidate_address_;
      });
  const bool enough_evidence =
      this->completed_press_count_ >= 10 && best_device != this->devices_.end() &&
      this->wake_candidate_presses_ >= 8 && this->wake_candidate_presses_ <= 13 &&
      best_device->regular_foreground_intervals >= 7;
  const bool score_is_clear = second_score == 0 || best_score >= second_score + 8;
  const bool burst_is_clear = second_score != 0 &&
                              best_advertisements >= this->completed_press_count_ * 5 &&
                              best_advertisements >= second_advertisements * 3;
  const bool clearly_ahead = score_is_clear || burst_is_clear;
  if (enough_evidence && best_score >= 70 && clearly_ahead) {
    this->wake_address_ = this->wake_candidate_address_;
    this->infer_wake_program_();
  } else {
    this->wake_address_.clear();
    this->wake_strategy_.clear();
  }
}

bool ESP32RemoteConfig::select_wake_candidate_(const std::string &address) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const auto selected = std::find_if(
      this->wake_candidate_options_.begin(), this->wake_candidate_options_.end(),
      [&](const WakeCandidateOption &candidate) { return candidate.address == address; });
  if (selected == this->wake_candidate_options_.end() || this->power_sequence_active_)
    return false;
  this->wake_candidate_address_ = selected->address;
  this->wake_candidate_name_ = selected->name;
  this->wake_candidate_advertisements_ = selected->advertisements;
  this->wake_candidate_presses_ = selected->bursts;
  this->wake_candidate_confidence_ = selected->score;
  this->wake_address_ = selected->address;
  this->infer_wake_program_();
  if (this->wake_strategy_ == "static" || this->wake_strategy_ == "counter") {
    this->wake_backup_valid_ = false;
    this->advertisements_.clear();
    return true;
  }
  this->wake_address_.clear();
  return false;
}

void ESP32RemoteConfig::infer_wake_program_() {
  this->wake_strategy_ = "ambiguous";
  this->wake_payload_.clear();
  this->wake_company_id_ = 0;
  this->wake_has_company_id_ = false;
  this->wake_counter_offset_ = 0;
  this->wake_counter_width_ = 0;
  this->wake_counter_little_endian_ = false;
  this->wake_counter_step_ = 0;
  this->wake_counter_last_ = 0;
  this->wake_uses_configured_token_ = false;

  // The XGIMI packet structure is stronger evidence than observing a
  // transition in a short capture. Preserve the captured private suffix and
  // current value, then apply the known one-byte counter model immediately.
  for (auto item = this->advertisements_.rbegin(); item != this->advertisements_.rend(); ++item) {
    if (item->address != this->wake_address_)
      continue;
    std::vector<uint8_t> raw;
    std::vector<uint8_t> manufacturer;
    if (!decode_hex(item->payload, raw) || !manufacturer_data(raw, manufacturer) ||
        !is_xgimi_wake_manufacturer(manufacturer))
      continue;
    std::vector<uint8_t> model(manufacturer.begin() + 2, manufacturer.end());
    this->wake_counter_last_ = model[0];
    model[0] = 0;
    // This fast path deliberately observes the physical remote before it is
    // ever paired to the learner, while it still belongs to the target. Its
    // just-captured suffix is therefore the authoritative installation token.
    this->wake_strategy_ = "counter";
    this->wake_payload_ = hex_bytes(model.data(), model.size());
    this->wake_company_id_ = 0x0046;
    this->wake_has_company_id_ = true;
    this->wake_counter_offset_ = 0;
    this->wake_counter_width_ = 1;
    this->wake_counter_little_endian_ = false;
    this->wake_counter_step_ = 1;
    this->adopt_known_wake_profile_locked_();
    return;
  }
  if (ascii_contains_fold(this->wake_candidate_name_, "XGIMI") &&
      this->known_xgimi_wake_token_.size() == 15) {
    // A paired XGIMI remote advertises its normal 0x000D identity packet
    // instead of the private 0x0046 wake packet. This combined migration
    // build already owns the installation's captured private suffix, so use
    // it with the bundled, hardware-validated one-byte counter model rather
    // than incorrectly treating the normal advertisement as a static wake.
    std::vector<uint8_t> model(1, 0);
    model.insert(model.end(), this->known_xgimi_wake_token_.begin(),
                 this->known_xgimi_wake_token_.end());
    this->wake_strategy_ = "counter";
    this->wake_payload_ = hex_bytes(model.data(), model.size());
    this->wake_company_id_ = 0x0046;
    this->wake_has_company_id_ = true;
    this->wake_counter_offset_ = 0;
    this->wake_counter_width_ = 1;
    this->wake_counter_little_endian_ = false;
    this->wake_counter_step_ = 1;
    this->wake_uses_configured_token_ = true;
    this->adopt_known_wake_profile_locked_();
    return;
  }

  // A physical press can produce both a complete advertisement and shorter
  // scan-response fragments. Prefer the longest packet for each press, then
  // the most frequently repeated packet of that length.
  std::vector<std::vector<uint8_t>> samples;
  for (uint16_t press = 1; press <= this->completed_press_count_; press++) {
    const AdvertisementCapture *best = nullptr;
    for (const auto &item : this->advertisements_) {
      if (item.press_id != press || item.address != this->wake_address_)
        continue;
      if (best == nullptr || item.payload.size() > best->payload.size() ||
          (item.payload.size() == best->payload.size() &&
           item.duplicate_count > best->duplicate_count))
        best = &item;
    }
    if (best == nullptr)
      continue;
    std::vector<uint8_t> raw;
    if (!decode_hex(best->payload, raw))
      return;
    std::vector<uint8_t> manufacturer;
    if (manufacturer_data(raw, manufacturer)) {
      if (manufacturer.size() < 3)
        return;
      const uint16_t company_id = static_cast<uint16_t>(manufacturer[0]) |
                                  static_cast<uint16_t>(manufacturer[1] << 8);
      if (this->wake_has_company_id_ && company_id != this->wake_company_id_)
        return;
      this->wake_company_id_ = company_id;
      this->wake_has_company_id_ = true;
      samples.emplace_back(manufacturer.begin() + 2, manufacturer.end());
    } else {
      if (this->wake_has_company_id_)
        return;
      samples.push_back(std::move(raw));
    }
  }
  if (samples.size() < 3 || samples.front().empty())
    return;
  const size_t length = samples.front().size();
  for (const auto &sample : samples) {
    if (sample.size() != length)
      return;
  }
  if (std::all_of(samples.begin() + 1, samples.end(), [&](const auto &sample) {
        return sample == samples.front();
      })) {
    if (ascii_contains_fold(this->wake_candidate_name_, "XGIMI")) {
      // Never claim XGIMI's normal identity packet is a usable static wake
      // program. A counter packet (or an explicitly configured private suffix)
      // is required for safe replay.
      this->wake_strategy_ = "ambiguous";
      return;
    }
    this->wake_strategy_ = "static";
    this->wake_payload_ = hex_bytes(samples.front().data(), samples.front().size());
    this->adopt_known_wake_profile_locked_();
    return;
  }

  std::vector<size_t> changing;
  for (size_t index = 0; index < length; index++) {
    const uint8_t initial = samples.front()[index];
    if (std::any_of(samples.begin() + 1, samples.end(), [&](const auto &sample) {
          return sample[index] != initial;
        }))
      changing.push_back(index);
  }
  if (changing.empty())
    return;
  const size_t start = changing.front();
  const size_t end = changing.back() + 1;
  const size_t width = end - start;
  if (width > 4 || changing.size() != width)
    return;
  for (size_t index = 0; index < width; index++) {
    if (changing[index] != start + index)
      return;
  }

  struct Match {
    bool little;
    uint32_t step;
    uint32_t last;
  };
  std::vector<Match> matches;
  for (const bool little : {false, true}) {
    std::vector<uint32_t> values;
    for (const auto &sample : samples) {
      uint32_t value = 0;
      for (size_t index = 0; index < width; index++) {
        const size_t byte_index = little ? width - index - 1 : index;
        value = (value << 8) | sample[start + byte_index];
      }
      values.push_back(value);
    }
    const uint64_t modulus = uint64_t{1} << (8 * width);
    uint32_t step = 0;
    bool valid = true;
    for (size_t index = 1; index < values.size(); index++) {
      const uint32_t delta = static_cast<uint32_t>(
          (static_cast<uint64_t>(values[index]) + modulus - values[index - 1]) % modulus);
      // XGIMI repeats one counter value throughout an advertising dwell, so
      // zero deltas are plateaus rather than evidence against counter mode.
      if (delta == 0)
        continue;
      if (step == 0)
        step = delta;
      else if (delta != step) {
        valid = false;
        break;
      }
    }
    if (valid && step != 0)
      matches.push_back({little, step, values.back()});
  }
  if (matches.empty())
    return;
  if (width > 1 && matches.size() > 1 && matches[0].step != matches[1].step)
    return;

  auto model = samples.back();
  std::fill(model.begin() + start, model.begin() + end, 0);
  this->wake_strategy_ = "counter";
  this->wake_payload_ = hex_bytes(model.data(), model.size());
  this->wake_counter_offset_ = static_cast<uint8_t>(start);
  this->wake_counter_width_ = static_cast<uint8_t>(width);
  this->wake_counter_little_endian_ = matches.front().little;
  this->wake_counter_step_ = matches.front().step;
  this->wake_counter_last_ = matches.front().last;
  this->adopt_known_wake_profile_locked_();
}

bool ESP32RemoteConfig::pair_(const std::string &address,
                           const std::string &transport_name_value,
                           const std::string &selected_name,
                           bool fresh_pairing) {
  uint8_t bda[6];
  if (!parse_address(address, bda)) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->pair_error_ = "The selected Bluetooth address is invalid.";
    return false;
  }
  if (!this->hidh_initialised_) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->hidh_initialising_) {
      this->pair_error_ = "The Bluetooth HID host is still initialising. Wait a moment, then try again.";
    } else if (this->hidh_error_.empty()) {
      this->pair_error_ = "The Bluetooth HID host is unavailable.";
    } else {
      this->pair_error_ = "The Bluetooth HID host is unavailable (" + this->hidh_error_ + ").";
    }
    return false;
  }
  // A browser-side picker close is not a radio operation.  Stop both inquiry
  // engines here as well, so every caller gets the same safe sequencing and a
  // Classic HID open cannot race an outstanding inquiry.
  this->stop_device_refresh_();
  ESP_LOGI(TAG, "Pair requested for %s (%s, fresh=%d)", address.c_str(),
           transport_name_value.c_str(), fresh_pairing);

  uint8_t address_type = BLE_ADDR_TYPE_PUBLIC;
  esp_hid_transport_t transport = transport_name_value == "classic_hid"
                                      ? ESP_HID_TRANSPORT_BT
                                      : ESP_HID_TRANSPORT_BLE;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->pair_forget_pending_) {
      this->pair_error_ = "The previous pairing is still being removed. Wait for unpairing to finish, then retry.";
      return false;
    }
    auto found = std::find_if(this->devices_.begin(), this->devices_.end(), [&](const DeviceCandidate &item) {
      return item.address == address && item.transport == transport;
    });
    if (found == this->devices_.end() && selected_name.empty()) {
      this->pair_error_ = "That universal remote is no longer visible. Put it into pairing mode and wait for it to reappear.";
      return false;
    }
    if (this->hid_connected_ && this->hid_device_ != nullptr &&
        this->hid_transport_ == transport) {
      const uint8_t *connected_address = esp_hidh_dev_bda_get(this->hid_device_);
      if (connected_address != nullptr &&
          std::memcmp(connected_address, bda, sizeof(bda)) == 0) {
        // Harmony often reconnects its saved HID channels as soon as the
        // learner boots. Treat Pair for that same peer as an idempotent
        // success instead of forwarding it to ESP-IDF's Already Connected
        // guard and showing a false failure.
        this->pairing_address_ = address;
        this->pairing_name_ = found != this->devices_.end() ? found->name
                                                            : selected_name;
        this->hid_pair_complete_ = this->hid_input_count_ != 0;
        this->pair_error_.clear();
        return true;
      }
    }
    if (found != this->devices_.end())
      address_type = found->address_type;
    this->pairing_address_ = address;
    this->pairing_name_ = found != this->devices_.end() && !found->name.empty()
                              ? found->name
                              : selected_name;
    this->pairing_gatt_status_ = 0xFFFF;
    this->pairing_gatt_opened_ = false;
    this->pairing_hid_service_seen_ = false;
    this->classic_pairing_passkey_.clear();
    this->pair_error_.clear();
    this->hid_pairing_ = true;
    this->pairing_started_ms_ = millis();
    this->pairing_cancelled_ = false;
    this->pairing_fresh_ = fresh_pairing;
    this->pair_bond_cleanup_pending_ = fresh_pairing;
    this->pairing_address_type_ = address_type;
    this->pairing_transport_ = transport;
    this->classic_descriptor_seed_attempted_ = false;
    this->classic_descriptor_seed_waiting_ = false;
    this->classic_descriptor_seed_deadline_ms_ = 0;
  }
  // Queue both BLE and Classic opens.  Classic discovery cancellation is
  // asynchronous, so opening it inline is the race that intermittently left
  // Harmony authenticated but without usable HID channels (raw status 6/7).
  // The short quiet period also lets the BLE scanner return its shared heap.
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->pair_open_pending_ = true;
    this->pair_open_not_before_ms_ = millis() + 150;
  }
  return true;
}

void ESP32RemoteConfig::service_pending_pair_() {
  if (this->tracker_ == nullptr ||
      this->tracker_->get_scanner_state() != esp32_ble_tracker::ScannerState::IDLE)
    return;
  bool seed_known_descriptor = false;
  bool clean_stale_bond = false;
  std::string cleanup_address;
  esp_hid_transport_t cleanup_transport = ESP_HID_TRANSPORT_BLE;
  uint8_t seed_address[6]{};
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (!this->pair_open_pending_ || !this->hid_pairing_ || this->pairing_cancelled_ ||
        (this->pairing_transport_ == ESP_HID_TRANSPORT_BT &&
         this->classic_discovery_active_) ||
        this->pair_open_task_running_)
      return;
    if (this->pair_bond_cleanup_pending_) {
      this->pair_bond_cleanup_pending_ = false;
      cleanup_address = this->pairing_address_;
      cleanup_transport = this->pairing_transport_;
      clean_stale_bond = true;
    } else if (static_cast<int32_t>(millis() - this->pair_open_not_before_ms_) < 0) {
      return;
    }
    if (!clean_stale_bond && !this->pairing_fresh_ &&
        this->pairing_transport_ == ESP_HID_TRANSPORT_BT &&
        ascii_contains_fold(this->pairing_name_, "Harmony Keyboard")) {
      if (!this->classic_descriptor_seed_attempted_) {
        this->classic_descriptor_seed_attempted_ = true;
        if (parse_address(this->pairing_address_, seed_address))
          seed_known_descriptor = true;
      } else if (this->classic_descriptor_seed_waiting_) {
        if (static_cast<int32_t>(millis() -
                                 this->classic_descriptor_seed_deadline_ms_) < 0)
          return;
        this->classic_descriptor_seed_waiting_ = false;
      }
    }
    if (!clean_stale_bond && !seed_known_descriptor) {
      this->pair_open_pending_ = false;
      this->pair_open_task_running_ = true;
    }
  }
  if (clean_stale_bond) {
    uint8_t cleanup_bda[6]{};
    uint32_t next_delay_ms = 150;
    if (parse_address(cleanup_address, cleanup_bda)) {
      const bool bonded = cleanup_transport == ESP_HID_TRANSPORT_BT
                              ? classic_address_is_bonded(cleanup_bda)
                              : ble_address_is_bonded(cleanup_bda);
      if (bonded) {
        const esp_err_t remove_result = cleanup_transport == ESP_HID_TRANSPORT_BT
                                            ? esp_bt_gap_remove_bond_device(cleanup_bda)
                                            : esp_ble_remove_bond_device(cleanup_bda);
        if (remove_result == ESP_OK) {
          next_delay_ms = 1600;
          ESP_LOGI(TAG, "Cleared stale ESP-side %s bond for selected remote %s after discovery stopped",
                   transport_name(cleanup_transport), cleanup_address.c_str());
          bool cleared_saved_controller = false;
          bool cleared_saved_target = false;
          {
            std::lock_guard<std::mutex> lock(this->mutex_);
            cleared_saved_controller = cleanup_address == this->persisted_controller_address_;
            cleared_saved_target = cleanup_address == this->persisted_target_address_;
          }
          if (cleared_saved_controller)
            this->clear_persisted_controller_();
          if (cleared_saved_target)
            this->clear_persisted_target_remote_();
        } else if (remove_result != ESP_ERR_NOT_FOUND) {
          ESP_LOGW(TAG, "Could not clear selected %s bond: %s",
                   transport_name(cleanup_transport), esp_err_to_name(remove_result));
        }
      }
    }
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->pair_open_not_before_ms_ = millis() + next_delay_ms;
    return;
  }
  if (seed_known_descriptor) {
    const bool seeded = this->seed_known_classic_descriptor_(seed_address);
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (seeded) {
      this->classic_descriptor_seed_waiting_ = true;
      this->classic_descriptor_seed_deadline_ms_ = millis() + 1200;
      this->pair_open_not_before_ms_ = this->classic_descriptor_seed_deadline_ms_;
    } else {
      // A preload failure is not fatal for another compatible implementation;
      // fall back to the standard live SDP path on the next loop iteration.
      this->pair_open_not_before_ms_ = millis() + 100;
    }
    return;
  }
  // Some BLE HID devices make esp_hidh_dev_open() wait several seconds while
  // GATT is established. Never run that call on ESPHome's watched main loop.
  if (xTaskCreate(&ESP32RemoteConfig::pair_open_task_, "esp32_remote_pair", 4096,
                  this, 1, nullptr) != pdPASS) {
    this->pair_open_task_running_ = false;
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->hid_pairing_ = false;
    this->pairing_started_ms_ = 0;
    this->pair_error_ = "The ESP32 could not allocate the Bluetooth pairing task.";
  }
}

bool ESP32RemoteConfig::seed_known_classic_descriptor_(uint8_t address[6]) {
  std::vector<uint8_t> descriptor;
  if (!decode_hex(HARMONY_KEYBOARD_DESCRIPTOR, descriptor) ||
      descriptor.size() > BTHH_MAX_DSC_LEN)
    return false;
  esp_hidh_hid_info_t info{};
  info.attr_mask = ESP_HIDH_DEV_ATTR_VIRTUAL_CABLE |
                   ESP_HIDH_DEV_ATTR_NORMALLY_CONNECTABLE |
                   ESP_HIDH_DEV_ATTR_RECONNECT_INITIATE |
                   CLASSIC_HID_SECURITY_REQUIRED;
  info.sub_class = 0x40;
  info.app_id = ESP_HIDH_APP_ID_KEYBOARD;
  info.vendor_id = 0xFFFF;
  info.dl_len = static_cast<int>(descriptor.size());
  std::memcpy(info.dsc_list, descriptor.data(), descriptor.size());
  const esp_err_t result = esp_bt_hid_host_set_info(address, &info);
  if (result != ESP_OK) {
    ESP_LOGW(TAG, "Could not preload Harmony HID descriptor: %s",
             esp_err_to_name(result));
    return false;
  }
  ESP_LOGI(TAG, "Preloaded bundled Harmony Keyboard HID descriptor; live SDP will be skipped");
  return true;
}

void ESP32RemoteConfig::open_pending_pair_() {
  uint8_t bda[6];
  uint8_t address_type = BLE_ADDR_TYPE_PUBLIC;
  esp_hid_transport_t transport = ESP_HID_TRANSPORT_BLE;
  bool fresh_pairing = true;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (!this->hid_pairing_ || this->pairing_cancelled_) {
      if (this->pair_forget_pending_)
        this->bond_close_pending_ = false;
      return;
    }
    if (!parse_address(this->pairing_address_, bda)) {
      this->hid_pairing_ = false;
      this->pairing_started_ms_ = 0;
      this->pair_error_ = "The selected Bluetooth address became invalid.";
      return;
    }
    address_type = this->pairing_address_type_;
    transport = this->pairing_transport_;
    fresh_pairing = this->pairing_fresh_;
  }
  ESP_LOGI(TAG, "Opening HID connection to %s with %s",
           address_string(bda).c_str(),
           transport == ESP_HID_TRANSPORT_BT
               ? (fresh_pairing ? "live Classic SDP" : "saved Classic SDP data")
               : "BLE GATT");
  esp_hidh_dev_t *device = esp_hidh_dev_open(bda, transport, address_type);
  if (device != nullptr) {
    bool cancelled = false;
    {
      std::lock_guard<std::mutex> lock(this->mutex_);
      // ESP_HIDH_OPEN_EVENT is delivered before esp_hidh_dev_open() returns.
      // A successful callback clears hid_pairing_, so that flag cannot mean
      // cancellation here; using it closed every successful BLE HID session
      // immediately after its notification listeners were attached.
      cancelled = this->pairing_cancelled_;
      if (!cancelled)
        this->pairing_device_ = device;
    }
    if (cancelled) {
      esp_hidh_dev_close(device);
    }
    return;
  }
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->hid_pairing_ = false;
    this->pairing_started_ms_ = 0;
    if (this->pair_forget_pending_)
      this->bond_close_pending_ = false;
    if (transport == ESP_HID_TRANSPORT_BT) {
      this->pair_error_ =
          "Could not open Harmony's Classic Bluetooth HID connection. Keep the Windows PC Activity pairing screen open, then try again.";
    } else {
      this->pair_error_ = this->pairing_gatt_opened_ && !this->pairing_hid_service_seen_
                              ? "The device connected, but did not expose a BLE HID remote service."
                              : "Could not open the BLE HID connection. Put the remote into pairing mode, keep it close to the ESP32, then try again.";
    }
  }
  // Keep the radio quiet after failure.  Discovery resumes only when the user
  // explicitly asks to find a remote again.
}

void ESP32RemoteConfig::service_pending_bond_removal_() {
  std::string address;
  esp_hid_transport_t transport = ESP_HID_TRANSPORT_BLE;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (!this->pair_forget_pending_ || this->pair_open_task_running_ ||
        this->bond_close_pending_ || this->hid_device_ != nullptr ||
        this->pairing_device_ != nullptr ||
        static_cast<int32_t>(millis() - this->pending_bond_not_before_ms_) < 0)
      return;
    address.swap(this->pending_bond_address_);
    transport = this->pending_bond_transport_;
    this->pair_forget_pending_ = false;
    this->pending_bond_not_before_ms_ = 0;
    this->pair_error_.clear();
  }
  uint8_t bda[6];
  bool removed_or_absent = false;
  if (!address.empty() && parse_address(address, bda)) {
    const esp_err_t result = transport == ESP_HID_TRANSPORT_BT
                                 ? esp_bt_gap_remove_bond_device(bda)
                                 : esp_ble_remove_bond_device(bda);
    removed_or_absent = result == ESP_OK || result == ESP_ERR_NOT_FOUND;
    if (result != ESP_OK && result != ESP_ERR_NOT_FOUND)
      ESP_LOGW(TAG, "Could not remove HID bond for %s: %s", address.c_str(),
               esp_err_to_name(result));
  }
  bool removed_persisted_controller = false;
  bool removed_persisted_target = false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    removed_persisted_controller =
        removed_or_absent && address == this->persisted_controller_address_;
    removed_persisted_target =
        removed_or_absent && address == this->persisted_target_address_;
  }
  if (removed_persisted_controller)
    this->clear_persisted_controller_();
  if (removed_persisted_target)
    this->clear_persisted_target_remote_();
  this->schedule_scan_restart_();
}

void ESP32RemoteConfig::load_persisted_controller_() {
  nvs_handle_t handle;
  if (nvs_open(CONTROLLER_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    return;
  uint8_t address[ESP_BD_ADDR_LEN]{};
  size_t address_length = sizeof(address);
  const bool address_loaded =
      nvs_get_blob(handle, CONTROLLER_ADDRESS_KEY, address, &address_length) == ESP_OK &&
      address_length == ESP_BD_ADDR_LEN;
  std::string name;
  size_t name_length = 0;
  if (nvs_get_str(handle, CONTROLLER_NAME_KEY, nullptr, &name_length) == ESP_OK &&
      name_length > 1 && name_length <= 81) {
    std::vector<char> value(name_length, '\0');
    if (nvs_get_str(handle, CONTROLLER_NAME_KEY, value.data(), &name_length) == ESP_OK)
      name.assign(value.data());
  }
  uint8_t saved_transport = static_cast<uint8_t>(ESP_HID_TRANSPORT_BT);
  nvs_get_u8(handle, CONTROLLER_TRANSPORT_KEY, &saved_transport);
  nvs_close(handle);
  if (!address_loaded)
    return;
  esp_hid_transport_t transport =
      saved_transport == static_cast<uint8_t>(ESP_HID_TRANSPORT_BLE)
          ? ESP_HID_TRANSPORT_BLE
          : ESP_HID_TRANSPORT_BT;
  const bool classic_bonded = classic_address_is_bonded(address);
  const bool ble_bonded = ble_address_is_bonded(address);
  const bool corrupted_harmony_identity =
      transport == ESP_HID_TRANSPORT_BLE && name == "XGIMI RC" &&
      address[0] == 0x00 && address[1] == 0x04 && address[2] == 0x20;
  if (corrupted_harmony_identity ||
      (transport == ESP_HID_TRANSPORT_BLE && !ble_bonded && classic_bonded)) {
    ESP_LOGW(TAG, "Repairing saved universal-remote transport from BLE to Classic");
    transport = ESP_HID_TRANSPORT_BT;
    // A previous role-transition bug could save the original remote's display
    // name over the already verified Harmony address. Repair that exact
    // internally-created mismatch so the bonded reconnect can seed its SDP.
    if (corrupted_harmony_identity)
      name = "Harmony Keyboard";
  }
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->persisted_controller_address_ = address_string(address);
  this->persisted_controller_name_ = name;
  this->persisted_controller_transport_ = transport;
  // Loading a saved universal remote must not make it the active HID peer
  // while the learner starts in original-remote mode. Entering the universal
  // remote step copies this identity into the active pairing state explicitly.
  ESP_LOGI(TAG, "Recovered saved universal-remote address %s (%s)",
           this->persisted_controller_address_.c_str(),
           transport_name(this->persisted_controller_transport_));
}

void ESP32RemoteConfig::clear_persisted_controller_() {
  nvs_handle_t handle;
  if (nvs_open(CONTROLLER_NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
    esp_err_t result = nvs_erase_key(handle, CONTROLLER_ADDRESS_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_erase_key(handle, CONTROLLER_NAME_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_erase_key(handle, CONTROLLER_TRANSPORT_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_erase_key(handle, CONTROLLER_PAIRING_MODE_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK)
      ESP_LOGW(TAG, "Could not clear saved universal-remote identity: %s",
               esp_err_to_name(result));
  }
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->persisted_controller_address_.clear();
  this->persisted_controller_name_.clear();
  this->persisted_controller_transport_ = ESP_HID_TRANSPORT_BT;
  this->persisted_controller_reconnect_pending_ = false;
}

void ESP32RemoteConfig::load_persisted_target_remote_() {
  nvs_handle_t handle;
  if (nvs_open(CONTROLLER_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    return;
  uint8_t address[ESP_BD_ADDR_LEN]{};
  size_t address_length = sizeof(address);
  const bool address_loaded =
      nvs_get_blob(handle, TARGET_REMOTE_ADDRESS_KEY, address, &address_length) == ESP_OK &&
      address_length == ESP_BD_ADDR_LEN;
  std::string name;
  size_t name_length = 0;
  if (nvs_get_str(handle, TARGET_REMOTE_NAME_KEY, nullptr, &name_length) == ESP_OK &&
      name_length > 1 && name_length <= 81) {
    std::vector<char> value(name_length, '\0');
    if (nvs_get_str(handle, TARGET_REMOTE_NAME_KEY, value.data(), &name_length) == ESP_OK)
      name.assign(value.data());
  }
  uint8_t saved_transport = static_cast<uint8_t>(ESP_HID_TRANSPORT_BLE);
  nvs_get_u8(handle, TARGET_REMOTE_TRANSPORT_KEY, &saved_transport);
  nvs_close(handle);
  if (!address_loaded)
    return;
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->persisted_target_address_ = address_string(address);
  this->persisted_target_name_ = name;
  this->persisted_target_transport_ =
      saved_transport == static_cast<uint8_t>(ESP_HID_TRANSPORT_BT)
          ? ESP_HID_TRANSPORT_BT : ESP_HID_TRANSPORT_BLE;
  ESP_LOGI(TAG, "Recovered saved original-remote address %s (%s)",
           this->persisted_target_address_.c_str(),
           transport_name(this->persisted_target_transport_));
}

void ESP32RemoteConfig::clear_persisted_target_remote_() {
  nvs_handle_t handle;
  if (nvs_open(CONTROLLER_NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
    esp_err_t result = nvs_erase_key(handle, TARGET_REMOTE_ADDRESS_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_erase_key(handle, TARGET_REMOTE_NAME_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_erase_key(handle, TARGET_REMOTE_TRANSPORT_KEY);
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK)
      ESP_LOGW(TAG, "Could not clear saved original-remote identity: %s", esp_err_to_name(result));
  }
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->persisted_target_address_.clear();
  this->persisted_target_name_.clear();
  this->persisted_target_transport_ = ESP_HID_TRANSPORT_BLE;
  this->persisted_target_reconnect_pending_ = false;
}

bool ESP32RemoteConfig::reset_configuration_() {
  this->stop_device_refresh_();
  this->cancel_trial_();

  // Removing bonds from the live Bluedroid host races its asynchronous HID
  // teardown and can trigger the watchdog. Persist the request so the next
  // boot erases Bluedroid's storage before either Bluetooth stack starts.
  const esp_err_t reset_result = esp32_remote_mode::request_bluetooth_reset();
  if (reset_result != ESP_OK) {
    ESP_LOGE(TAG, "Could not schedule Bluetooth reset: %s", esp_err_to_name(reset_result));
    return false;
  }

  this->clear_persisted_controller_();
  this->clear_persisted_target_remote_();
  for (const char *name : {CONTROLLER_NVS_NAMESPACE, "esp32rc"}) {
    nvs_handle_t handle;
    const esp_err_t opened = nvs_open(name, NVS_READWRITE, &handle);
    if (opened != ESP_OK)
      return false;
    esp_err_t result = nvs_erase_key(handle, "runtime_cfg");
    if (result == ESP_OK || result == ESP_ERR_NVS_NOT_FOUND)
      result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK)
      return false;
  }
  // An explicit reset removes the installed runtime, so setup must remain
  // available rather than inheriting the one-shot Configure return mode.
  if (!esp32_remote_mode::save(esp32_remote_mode::FirmwareMode::LEARNER))
    return false;
  this->reset_capture_();
  this->bluetooth_reset_at_ms_ = millis() + 1800;
  return true;
}

bool ESP32RemoteConfig::forget_pairing_(const std::string &requested_address,
                                    const std::string &transport_name,
                                    const std::string &selected_name) {
  const esp_hid_transport_t requested_transport =
      transport_name == "classic_hid" ? ESP_HID_TRANSPORT_BT
                                      : ESP_HID_TRANSPORT_BLE;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->pair_forget_pending_)
      return true;
    if (requested_address.empty()) {
      this->pair_error_ = "Select the universal remote to unpair.";
      return false;
    }
    esp_bd_addr_t parsed_address{};
    if (!parse_address(requested_address, parsed_address)) {
      this->pair_error_ = "The selected remote address is invalid.";
      return false;
    }
    this->pairing_address_ = requested_address;
    this->pairing_transport_ = requested_transport;
    if (!selected_name.empty())
      this->pairing_name_ = selected_name;
    this->pair_error_.clear();
  }
  esp_hidh_dev_t *device = nullptr;
  std::string bond_address;
  esp_hid_transport_t transport = ESP_HID_TRANSPORT_BLE;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    bond_address = this->pairing_address_;
    transport = this->pairing_transport_;
    device = this->hid_device_ != nullptr ? this->hid_device_ : this->pairing_device_;
    this->pair_forget_pending_ = true;
    this->bond_close_pending_ = device != nullptr || this->pair_open_task_running_;
    this->pending_bond_address_ = bond_address;
    this->pending_bond_transport_ = transport;
    this->pending_bond_not_before_ms_ = millis() + 350;
    this->pair_open_pending_ = false;
    this->pairing_cancelled_ = true;
    this->pairing_started_ms_ = 0;
    this->hid_connected_ = false;
    this->hid_pair_complete_ = false;
    this->hid_pairing_ = false;
    this->hid_reconnect_pending_ = false;
    this->hid_report_ready_ = false;
    this->hid_report_error_.clear();
    this->hid_input_count_ = 0;
    this->last_hid_input_ms_ = 0;
    this->hid_name_.clear();
    this->hid_descriptor_.clear();
    this->identity_manufacturer_.clear();
    this->identity_model_.clear();
    this->identity_serial_number_.clear();
    this->identity_firmware_revision_.clear();
    this->identity_appearance_ = 0;
    this->identity_vendor_id_ = 0;
    this->identity_product_id_ = 0;
    this->identity_product_version_ = 0;
    this->pairing_address_.clear();
    this->pairing_name_.clear();
    this->classic_pairing_passkey_.clear();
    this->pair_error_.clear();
    this->active_known_profile_ = nullptr;
    this->known_profile_id_.clear();
    this->known_profile_name_.clear();
    this->devices_.clear();
    this->classic_refresh_state_ = ClassicRefreshState::IDLE;
  }
  esp_bt_gap_cancel_discovery();
  if (device != nullptr)
    esp_hidh_dev_close(device);
  // Never erase bt_config.conf while Bluedroid is running. That live namespace
  // access was the cause of the observed task-watchdog restart. The public bond
  // API also scopes removal to this remote. Bond removal is deferred until the
  // asynchronous HID close callback has freed its device, avoiding the
  // close/remove/discovery race which previously caused a firmware panic.
  return true;
}

void ESP32RemoteConfig::refresh_devices_() {
  // Cancelling can complete asynchronously. Mark the explicit refresh only
  // after requesting cancellation so its STOP event cannot be mistaken for
  // completion of the new inquiry.
  const esp_err_t cancel_result = esp_bt_gap_cancel_discovery();
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (cancel_result == ESP_ERR_INVALID_STATE)
      this->classic_discovery_active_ = false;
    this->devices_.erase(
        std::remove_if(this->devices_.begin(), this->devices_.end(),
                       [](const DeviceCandidate &device) {
                         return device.transport == ESP_HID_TRANSPORT_BT;
                       }),
        this->devices_.end());
    this->classic_refresh_state_ = ClassicRefreshState::WAITING_TO_START;
    this->classic_refresh_started_ms_ = millis();
    this->next_classic_discovery_ms_ = millis() + 100;
  }
  this->schedule_scan_restart_();
}

void ESP32RemoteConfig::stop_device_refresh_() {
  this->scan_restart_pending_ = false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->classic_refresh_state_ = ClassicRefreshState::IDLE;
    this->classic_refresh_started_ms_ = 0;
    this->next_classic_discovery_ms_ = millis() + 2500;
  }
  const esp_err_t cancel_result = esp_bt_gap_cancel_discovery();
  if (cancel_result == ESP_ERR_INVALID_STATE) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->classic_discovery_active_ = false;
  }
  if (this->tracker_ != nullptr) {
    this->tracker_->set_scan_continuous(false);
    this->tracker_->stop_scan();
  }
}

void ESP32RemoteConfig::schedule_scan_restart_() {
  if (this->tracker_ == nullptr)
    return;
  // This helper is also called from code which already owns mutex_.  These
  // two flags are loop-thread state; reading them here avoids recursive locking.
  if (this->power_sequence_active_ ||
      this->classic_refresh_state_ != ClassicRefreshState::IDLE)
    this->scan_restart_pending_ = true;
}

void ESP32RemoteConfig::start_trial_(const std::string &label, const std::string &variant) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->current_label_ = label;
  this->current_variant_ = variant;
  this->current_target_action_.clear();
  this->current_reports_.clear();
  this->trial_started_ms_ = millis();
  this->trial_active_ = true;
  this->guided_trial_active_ = false;
  this->guided_trial_complete_ = false;
  this->guided_press_seen_ = false;
  this->guided_intermediate_release_seen_ = false;
  this->guided_nonrelease_pending_ = false;
  this->guided_long_signal_seen_ = false;
  this->guided_release_requested_ = false;
  this->guided_last_report_ms_ = 0;
  this->guided_deferred_complete_ms_ = 0;
  this->guided_error_.clear();
}

void ESP32RemoteConfig::start_guided_trial_(const std::string &label,
                                         const std::string &variant,
                                         const std::string &target_action) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->current_label_ = label;
  this->current_variant_ = variant;
  this->current_target_action_ = target_action;
  this->current_reports_.clear();
  this->trial_started_ms_ = millis();
  this->trial_active_ = true;
  this->guided_trial_active_ = true;
  this->guided_trial_complete_ = false;
  this->guided_press_seen_ = false;
  this->guided_intermediate_release_seen_ = false;
  this->guided_nonrelease_pending_ = false;
  this->guided_long_signal_seen_ = false;
  this->guided_release_requested_ = false;
  this->guided_last_report_ms_ = millis();
  this->guided_deferred_complete_ms_ = 0;
  if (std::find(this->capture_action_order_.begin(), this->capture_action_order_.end(), label) ==
      this->capture_action_order_.end())
    this->capture_action_order_.push_back(label);
  this->guided_error_.clear();
}

void ESP32RemoteConfig::stop_trial_() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  if (!this->trial_active_)
    return;
  this->guided_trial_active_ = false;
  this->guided_trial_complete_ = false;
  this->finish_trial_locked_();
}

void ESP32RemoteConfig::cancel_trial_() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->trial_active_ = false;
  this->guided_trial_active_ = false;
  this->guided_trial_complete_ = false;
  this->guided_press_seen_ = false;
  this->guided_intermediate_release_seen_ = false;
  this->guided_nonrelease_pending_ = false;
  this->guided_long_signal_seen_ = false;
  this->guided_release_requested_ = false;
  this->guided_last_report_ms_ = 0;
  this->guided_deferred_complete_ms_ = 0;
  this->current_reports_.clear();
  this->guided_error_.clear();
}

void ESP32RemoteConfig::finish_trial_locked_() {
  this->trial_active_ = false;
  if (this->current_reports_.empty()) {
    ESP_LOGW(TAG, "Discarded empty %s:%s capture", this->current_label_.c_str(),
             this->current_variant_.c_str());
    return;
  }

  this->compact_controller_reports_locked_();

  // UI reaction time is not part of the physical action. Make the first HID
  // report time zero and measure through the final report (normally release),
  // preserving delayed alternate codes and repeat trains exactly as observed.
  const uint32_t first_report_ms = this->current_reports_.front().at_ms;
  for (auto &report : this->current_reports_)
    report.at_ms -= first_report_ms;
  uint32_t duration_ms = this->current_reports_.back().at_ms;
  if (this->current_reports_.size() == 1) {
    const uint32_t elapsed_ms = millis() - this->trial_started_ms_;
    duration_ms = elapsed_ms > first_report_ms ? elapsed_ms - first_report_ms : 1;
  }
  duration_ms = std::max<uint32_t>(duration_ms, 1);

  // A recapture replaces the mapping slot it corrects. Keeping the obsolete
  // trial made browser validation continue to report conflicts after the user
  // had assigned a different universal-remote button and also made the export
  // depend on which duplicate happened to be read first.
  const bool control_mapping = this->capture_role_ == "control" &&
                               !this->current_target_action_.empty();
  if (control_mapping) {
    this->trials_.erase(
        std::remove_if(this->trials_.begin(), this->trials_.end(),
                       [&](const ActionTrial &trial) {
                         return trial.target_action == this->current_target_action_;
                       }),
        this->trials_.end());
  }
  this->trials_.push_back(
      {duration_ms, this->current_label_, this->current_variant_,
       this->current_target_action_,
       std::move(this->current_reports_)});
  this->current_reports_.clear();
}

void ESP32RemoteConfig::compact_controller_reports_locked_() {
  if (this->capture_role_ != "control" || this->current_reports_.size() < 3)
    return;

  // Classic HID remotes can send dozens of identical repeat reports during a
  // two-second hold. Runtime matching needs the first report, meaningful code
  // transitions and the final release; retaining every repeat across the full
  // mapping pass needlessly fragments the original ESP32's small heap.
  std::vector<ReportCapture> compacted;
  compacted.reserve(std::min<size_t>(this->current_reports_.size(), 12));
  for (const auto &report : this->current_reports_) {
    const bool changed = compacted.empty() ||
                         compacted.back().report_id != report.report_id ||
                         compacted.back().map_index != report.map_index ||
                         compacted.back().usage != report.usage ||
                         compacted.back().data != report.data;
    if (!changed)
      continue;
    if (compacted.size() < 11) {
      compacted.push_back(report);
    } else {
      // Preserve the latest transition (normally the release) while keeping a
      // hard bound on retained evidence for unusually noisy controllers.
      compacted.back() = report;
    }
  }
  this->current_reports_.swap(compacted);
}

void ESP32RemoteConfig::infer_guided_release_locked_() {
  if (this->current_reports_.empty())
    return;
  const auto &pressed = this->current_reports_.back();
  this->current_reports_.push_back(
      {millis() - this->trial_started_ms_, pressed.report_id, pressed.map_index,
       pressed.usage, std::string(pressed.data.size(), '0'), true});
  this->guided_nonrelease_pending_ = false;
  this->finish_trial_locked_();
  this->guided_trial_active_ = false;
  this->guided_trial_complete_ = true;
}

bool ESP32RemoteConfig::guided_report_differs_from_short_locked_(
    const ReportCapture &report) const {
  for (auto trial = this->trials_.rbegin(); trial != this->trials_.rend(); ++trial) {
    if (trial->label != this->current_label_ || trial->variant != "short")
      continue;
    for (const auto &short_report : trial->events) {
      if (short_report.data.find_first_not_of('0') == std::string::npos)
        continue;
      return short_report.report_id != report.report_id ||
             short_report.map_index != report.map_index ||
             short_report.usage != report.usage || short_report.data != report.data;
    }
    return false;
  }
  if (this->active_known_profile_ != nullptr) {
    for (const auto &action : this->active_known_profile_->actions) {
      if (this->current_label_ != action.id)
        continue;
      return action.short_report_id != report.report_id ||
             action.short_usage != report.usage || report.data != action.short_data;
    }
  }
  return false;
}

bool ESP32RemoteConfig::set_capture_name_(const std::string &name) {
  if (name.empty() || name.size() > 80)
    return false;
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->capture_name_ = name;
  this->capture_name_custom_ = true;
  return true;
}

bool ESP32RemoteConfig::set_capture_role_(const std::string &role) {
  if (role != "target" && role != "control")
    return false;
  esp_hidh_dev_t *device = nullptr;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->capture_role_ != role) {
      device = this->hid_device_ != nullptr ? this->hid_device_ : this->pairing_device_;
      this->hid_device_ = nullptr;
      this->pairing_device_ = nullptr;
      this->pair_open_pending_ = false;
      this->pairing_cancelled_ = true;
      this->pairing_started_ms_ = 0;
      this->hid_connected_ = false;
      this->hid_pair_complete_ = false;
      this->hid_pairing_ = false;
      this->hid_report_ready_ = false;
      this->hid_report_error_.clear();
      this->hid_input_count_ = 0;
      this->last_hid_input_ms_ = 0;
      this->hid_name_.clear();
      this->pairing_address_.clear();
      this->pairing_name_.clear();
      this->pair_error_.clear();
    }
    this->capture_role_ = role;
    if (role == "control" && !this->persisted_controller_address_.empty()) {
      this->pairing_address_ = this->persisted_controller_address_;
      this->pairing_name_ = this->persisted_controller_name_;
      this->pairing_transport_ = this->persisted_controller_transport_;
      this->persisted_controller_reconnect_pending_ = true;
      this->persisted_target_reconnect_pending_ = false;
    } else if (role == "target" && !this->persisted_target_address_.empty()) {
      this->pairing_address_ = this->persisted_target_address_;
      this->pairing_name_ = this->persisted_target_name_;
      this->pairing_transport_ = this->persisted_target_transport_;
      this->persisted_target_reconnect_pending_ = true;
      this->persisted_controller_reconnect_pending_ = false;
    }
  }
  if (device != nullptr)
    esp_hidh_dev_close(device);
  return true;
}

bool ESP32RemoteConfig::select_known_profile_(const std::string &id) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const auto profile = std::find_if(
      this->known_profiles_.begin(), this->known_profiles_.end(),
      [&](const KnownProfileDefinition &item) { return id == item.id; });
  if (profile == this->known_profiles_.end() || profile->wake_template[0] == '\0' ||
      profile->wake_counter_width == 0)
    return false;

  std::vector<uint8_t> wake_template;
  if (!decode_hex(profile->wake_template, wake_template) || wake_template.size() != 16 ||
      profile->wake_counter_offset + profile->wake_counter_width > wake_template.size())
    return false;

  // A bundled model profile is a complete target definition. It does not
  // require the original handset to surrender its target-device bond or repeat
  // model-level HID and wake data already validated for this remote family.
  this->capture_role_ = "target";
  this->advertisements_.clear();
  this->trials_.clear();
  this->current_reports_.clear();
  this->current_press_id_ = 10;
  this->wake_address_ = std::string("bundled:") + profile->id;
  this->wake_candidate_address_ = this->wake_address_;
  this->wake_candidate_name_ = profile->captured_name;
  this->wake_candidate_presses_ = 10;
  this->wake_candidate_advertisements_ = 0;
  this->wake_candidate_confidence_ = 100;
  this->wake_strategy_ = "counter";
  this->wake_has_company_id_ = true;
  this->wake_company_id_ = profile->wake_company_id;
  this->wake_payload_ = profile->wake_template;
  this->wake_counter_offset_ = profile->wake_counter_offset;
  this->wake_counter_width_ = profile->wake_counter_width;
  this->wake_counter_little_endian_ = profile->wake_counter_little_endian;
  this->wake_counter_step_ = profile->wake_counter_step;
  this->wake_counter_last_ = profile->wake_counter_last;
  this->wake_uses_configured_token_ = false;
  this->active_known_profile_ = nullptr;
  this->known_profile_id_.clear();
  this->known_profile_name_.clear();
  this->known_profile_adopted_without_pair_ = false;
  this->adopt_known_wake_profile_locked_();
  ESP_LOGI(TAG, "Selected bundled target %s without Power capture", profile->id);
  return this->active_known_profile_ != nullptr;
}

bool ESP32RemoteConfig::set_capture_order_(const std::string &order) {
  std::vector<std::string> actions;
  std::istringstream input(order);
  std::string action;
  while (std::getline(input, action, ',')) {
    if (action.empty() || action.size() > 64 || action[0] < 'a' || action[0] > 'z' ||
        action.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") !=
            std::string::npos ||
        std::find(actions.begin(), actions.end(), action) != actions.end())
      return false;
    actions.push_back(action);
  }
  if (actions.empty() || actions.size() > 64)
    return false;
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->capture_action_order_ = std::move(actions);
  return true;
}

bool ESP32RemoteConfig::set_mapping_target_(const std::string &id,
                                         const std::string &name,
                                         const std::string &order) {
  if (id.size() < 2 || id.size() > 64 || id[0] < 'a' || id[0] > 'z' ||
      id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") !=
          std::string::npos ||
      name.empty() || name.size() > 80)
    return false;
  if (!this->set_capture_order_(order))
    return false;
  if (!this->set_capture_role_("control"))
    return false;
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->mapping_target_id_ = id;
  this->mapping_target_name_ = name;
  this->mapping_target_actions_.clear();
  this->mapping_target_actions_.push_back("power_on");
  this->mapping_target_actions_.push_back("power_off");
  for (const auto &action : this->capture_action_order_) {
    if (action != "power" && action != "power_on" && action != "power_off") {
      this->mapping_target_actions_.push_back(action);
    }
  }
  this->trials_.reserve(this->mapping_target_actions_.size() + 2);
  if (!this->persisted_controller_address_.empty()) {
    this->pairing_address_ = this->persisted_controller_address_;
    this->pairing_name_ = this->persisted_controller_name_;
    this->pairing_transport_ = this->persisted_controller_transport_;
    this->persisted_controller_reconnect_pending_ = true;
  }
  return true;
}

bool ESP32RemoteConfig::capture_export_ready_locked_() const {
  const bool controller_delta = this->capture_role_ == "control" &&
                                !this->mapping_target_id_.empty() &&
                                !this->trials_.empty();
  return controller_delta ||
         (!this->hid_name_.empty() && !this->hid_descriptor_.empty() &&
          (this->active_known_profile_ != nullptr || !this->trials_.empty()));
}

void ESP32RemoteConfig::reset_capture_() {
  esp_hidh_dev_t *device = nullptr;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    const bool retain_as_mapping_target = this->capture_role_ == "target" &&
                                          (this->active_known_profile_ != nullptr ||
                                           !this->trials_.empty());
    if (retain_as_mapping_target) {
      this->mapping_target_id_ = this->known_profile_id_.empty()
                                     ? filename_slug(this->capture_name_)
                                     : this->known_profile_id_;
      this->mapping_target_name_ = this->known_profile_name_.empty()
                                       ? this->capture_name_
                                       : this->known_profile_name_;
      this->mapping_target_actions_.clear();
      this->mapping_target_actions_.push_back("power_on");
      this->mapping_target_actions_.push_back("power_off");
      if (this->active_known_profile_ != nullptr) {
        // capture_action_order_ is the profile's public/canonical remote
        // layout. Do not rebuild the mapping from the internal action storage
        // order, which is allowed to differ.
        for (const auto &action : this->capture_action_order_) {
          if (action != "power" && action != "power_on" && action != "power_off") {
            this->mapping_target_actions_.push_back(action);
          }
        }
      } else {
        for (const auto &action : this->capture_action_order_) {
          if (action != "power" && action != "power_on" && action != "power_off") {
            this->mapping_target_actions_.push_back(action);
          }
        }
        for (const auto &trial : this->trials_) {
          if (std::find(this->mapping_target_actions_.begin(),
                        this->mapping_target_actions_.end(), trial.label) ==
              this->mapping_target_actions_.end())
            this->mapping_target_actions_.push_back(trial.label);
        }
      }
    }
    device = this->hid_device_ != nullptr ? this->hid_device_ : this->pairing_device_;
    this->hid_device_ = nullptr;
    this->pairing_device_ = nullptr;
    this->pair_open_pending_ = false;
    this->pairing_cancelled_ = true;
    this->pairing_started_ms_ = 0;
    this->press_active_ = false;
    this->power_sequence_active_ = false;
    this->trial_active_ = false;
    this->guided_trial_active_ = false;
    this->guided_trial_complete_ = false;
    this->guided_press_seen_ = false;
    this->guided_intermediate_release_seen_ = false;
    this->guided_nonrelease_pending_ = false;
    this->guided_long_signal_seen_ = false;
    this->guided_release_requested_ = false;
    this->guided_last_report_ms_ = 0;
    this->hid_connected_ = false;
    this->hid_pair_complete_ = false;
    this->hid_pairing_ = false;
    this->hid_reconnect_pending_ = false;
    this->hid_report_ready_ = false;
    this->hid_report_error_.clear();
    this->hid_input_count_ = 0;
    this->last_hid_input_ms_ = 0;
    this->pairing_gatt_opened_ = false;
    this->pairing_hid_service_seen_ = false;
    this->current_press_id_ = 0;
    this->completed_press_count_ = 0;
    this->foreground_advertisement_count_ = 0;
    this->current_label_.clear();
    this->current_variant_.clear();
    this->current_target_action_.clear();
    this->guided_error_.clear();
    this->wake_address_.clear();
    this->wake_candidate_address_.clear();
    this->wake_candidate_name_.clear();
    this->wake_candidate_presses_ = 0;
    this->wake_candidate_advertisements_ = 0;
    this->wake_candidate_confidence_ = 0;
    this->wake_strategy_.clear();
    this->wake_payload_.clear();
    this->wake_company_id_ = 0;
    this->wake_has_company_id_ = false;
    this->wake_counter_offset_ = 0;
    this->wake_counter_width_ = 0;
    this->wake_counter_little_endian_ = false;
    this->wake_counter_step_ = 0;
    this->wake_counter_last_ = 0;
    this->wake_uses_configured_token_ = false;
    this->pairing_advertisements_.clear();
    this->known_profile_adopted_without_pair_ = false;
    this->hid_name_.clear();
    this->capture_name_ = "Remote";
    this->capture_role_ = retain_as_mapping_target ? "control" : "target";
    this->capture_name_custom_ = false;
    this->hid_descriptor_.clear();
    this->identity_manufacturer_.clear();
    this->identity_model_.clear();
    this->identity_serial_number_.clear();
    this->identity_firmware_revision_.clear();
    this->identity_appearance_ = 0;
    this->identity_vendor_id_ = 0;
    this->identity_product_id_ = 0;
    this->identity_product_version_ = 0;
    this->active_known_profile_ = nullptr;
    this->known_profile_id_.clear();
    this->known_profile_name_.clear();
    this->pairing_address_.clear();
    this->pairing_name_.clear();
    this->classic_pairing_passkey_.clear();
    this->pair_error_.clear();
    this->advertisements_.clear();
    this->wake_candidate_options_.clear();
    this->devices_.clear();
    this->current_reports_.clear();
    this->trials_.clear();
    this->capture_action_order_.clear();
  }
  if (device != nullptr)
    esp_hidh_dev_close(device);
  this->schedule_scan_restart_();
}

void ESP32RemoteConfig::refresh_target_device_bond_state_() {
  bool bonded = false;
  if (!this->target_device_address_configured_)
    this->target_device_address_configured_ =
        esp32_remote_identity::load_target_address(this->target_device_address_);
  if (!this->target_device_address_configured_) {
    this->target_device_bonded_ = false;
    return;
  }
  int count = std::min(esp_ble_get_bond_device_num(), 16);
  if (count > 0) {
    esp_ble_bond_dev_t devices[16]{};
    if (esp_ble_get_bond_device_list(&count, devices) == ESP_OK) {
      for (int index = 0; index < count; index++) {
        if (std::memcmp(devices[index].bd_addr, this->target_device_address_,
                        ESP_BD_ADDR_LEN) == 0) {
          bonded = true;
          break;
        }
      }
    }
  }
  this->target_device_bonded_ = bonded;
}

// Called under mutex_ by the HID callback. Observations never start a trial or
// dispatch target commands; keep only a bounded window for the polling editor.
void ESP32RemoteConfig::observe_input_(uint16_t report_id, uint8_t map_index,
                                      esp_hid_usage_t usage, const uint8_t *data,
                                      size_t length) {
  if (this->capture_role_ != "control" || this->trial_active_ || data == nullptr ||
      length == 0 || length > 64)
    return;
  if (this->input_observations_.size() == 16)
    this->input_observations_.erase(this->input_observations_.begin());
  this->input_observations_.push_back(
      {++this->input_observation_sequence_, report_id, map_index, usage,
       hex_bytes(data, length)});
}

// Append directly to the status stream. Avoid nested buffers and temporary
// JSON copies in the fragmented Bluetooth heap.
void ESP32RemoteConfig::write_input_observations_(std::ostream &out) const {
  // Compact tuples keep a full Harmony history below 1 KiB. Larger reports
  // retain fewer recent entries rather than growing the status response.
  static constexpr size_t MAX_PREVIEW_JSON_BYTES = 1024;
  size_t first = this->input_observations_.size();
  size_t bytes = 0;
  while (first > 0) {
    const size_t entry_bytes = this->input_observations_[first - 1].data.size() + 48;
    if (bytes + entry_bytes > MAX_PREVIEW_JSON_BYTES)
      break;
    bytes += entry_bytes;
    first--;
  }
  out << ",\"input_observation_sequence\":" << this->input_observation_sequence_
      << ",\"input_observations\":[";
  for (size_t index = first; index < this->input_observations_.size(); index++) {
    const auto &report = this->input_observations_[index];
    if (index != first) out << ',';
    const unsigned type = report.usage == ESP_HID_USAGE_KEYBOARD ? 1 :
                          report.usage == ESP_HID_USAGE_CCONTROL ? 2 : 3;
    out << '[' << report.sequence << ',' << type << ',' << report.report_id
        << ',' << static_cast<unsigned>(report.map_index) << ",\"" << report.data << "\"]";
  }
  out << ']';
}

std::string ESP32RemoteConfig::pairing_state_json_(bool target_bonded) const {
  const esp32_remote_pairing::Peer target{target_bonded, false, "",
      this->target_device_address_configured_ ? address_string(this->target_device_address_) : "", "ble_hid"};
  const bool control = this->capture_role_ == "control";
  const bool matches = control && !this->pairing_address_.empty() &&
      (this->persisted_controller_address_.empty() ||
       this->pairing_address_ == this->persisted_controller_address_);
  const esp32_remote_pairing::Peer universal{
      !this->persisted_controller_address_.empty() || (matches && this->hid_pair_complete_),
      matches && this->hid_connected_,
      matches ? this->hid_name_ : this->persisted_controller_name_,
      matches ? this->pairing_address_ : this->persisted_controller_address_,
      transport_name(matches ? (this->hid_connected_ ? this->hid_transport_ : this->pairing_transport_)
                            : this->persisted_controller_transport_)};
  auto operation = esp32_remote_pairing::input_operation(
      control ? "universal_remote" : "original_remote", control ? universal : esp32_remote_pairing::Peer{},
      this->hid_pairing_, this->pair_forget_pending_,
      this->classic_refresh_state_ != ClassicRefreshState::IDLE, this->pair_error_);
  return esp32_remote_pairing::json(target, universal, operation, json_escape);
}

std::string ESP32RemoteConfig::state_json_() {
  const bool target_device_bonded = this->target_device_bonded_.load();
  std::lock_guard<std::mutex> lock(this->mutex_);
  std::ostringstream out;
  out << "{\"csrf_token\":\"" << this->csrf_token_ << "\",\"boot_id\":\""
      << this->boot_id_ << "\",\"target_device_pairing_known\":"
      << (this->target_device_address_configured_ ? "true" : "false")
      << ",\"target_device_bonded\":" << (target_device_bonded ? "true" : "false")
      << ",\"target_device_address\":\""
      << (this->target_device_address_configured_
              ? address_string(this->target_device_address_)
              : std::string{})
      << "\",\"press_count\":"
      << this->completed_press_count_
      << ",\"advertisement_count\":" << this->foreground_advertisement_count_
      << ",\"press_active\":" << (this->press_active_ ? "true" : "false")
      << ",\"power_sequence_active\":" << (this->power_sequence_active_ ? "true" : "false")
      << ",\"power_sequence_elapsed_ms\":"
      << (this->power_sequence_active_ && this->power_capture_started_ms_ != 0
              ? std::min<uint32_t>(POWER_CAPTURE_WINDOW_MS,
                                   millis() - this->power_capture_started_ms_)
              : (this->completed_press_count_ >= 10 ? POWER_CAPTURE_WINDOW_MS : 0))
      << ",\"pairing_signal_capture_active\":"
      << (this->pairing_signal_capture_active_ ? "true" : "false")
      << ",\"pairing_signal_count\":" << this->pairing_advertisements_.size()
      << ",\"power_sequence_press\":" << this->current_press_id_
      << ",\"wake_address\":\"" << json_escape(this->wake_address_) << "\""
      << ",\"wake_candidate_address\":\"" << json_escape(this->wake_candidate_address_) << "\""
      << ",\"wake_candidate_name\":\"" << json_escape(this->wake_candidate_name_) << "\""
      << ",\"wake_candidate_presses\":" << this->wake_candidate_presses_
      << ",\"wake_candidate_advertisements\":" << this->wake_candidate_advertisements_
      << ",\"wake_candidate_confidence\":" << static_cast<unsigned>(this->wake_candidate_confidence_)
      << ",\"wake_candidates\":[";
  for (size_t index = 0; index < this->wake_candidate_options_.size(); index++) {
    const auto &candidate = this->wake_candidate_options_[index];
    if (index)
      out << ',';
    out << "{\"address\":\"" << json_escape(candidate.address)
        << "\",\"name\":\"" << json_escape(candidate.name)
        << "\",\"score\":" << candidate.score
        << ",\"advertisements\":" << candidate.advertisements
        << ",\"bursts\":" << candidate.bursts << '}';
  }
  out << "]"
      << ",\"wake_strategy\":\"" << json_escape(this->wake_strategy_) << "\""
      << ",\"wake_company_id\":" << this->wake_company_id_
      << ",\"wake_counter_offset\":" << static_cast<unsigned>(this->wake_counter_offset_)
      << ",\"wake_counter_width\":" << static_cast<unsigned>(this->wake_counter_width_)
      << ",\"wake_counter_byte_order\":\""
      << (this->wake_counter_little_endian_ ? "little" : "big") << "\""
      << ",\"wake_counter_step\":" << this->wake_counter_step_
      << ",\"wake_counter_last\":" << this->wake_counter_last_
      << ",\"wake_uses_configured_token\":"
      << (this->wake_uses_configured_token_ ? "true" : "false")
      << ",\"known_profile_fast_path\":"
      << (this->known_profile_adopted_without_pair_ ? "true" : "false")
      << ",\"hidh_ready\":" << (this->hidh_initialised_ ? "true" : "false")
      << ",\"hidh_initialising\":" << (this->hidh_initialising_ ? "true" : "false")
      << ",\"hidh_initialised\":" << (this->hidh_initialised_ ? "true" : "false")
      << ",\"hidh_error\":\"" << json_escape(this->hidh_error_) << "\""
      << ",\"hid_connected\":" << (this->hid_connected_ ? "true" : "false")
      << ",\"hid_pair_complete\":" << (this->hid_pair_complete_ ? "true" : "false")
      << ",\"hid_address\":\"" << json_escape(this->pairing_address_) << "\""
      << ",\"hid_transport\":\""
      << transport_name(this->hid_connected_ ? this->hid_transport_
                                             : this->pairing_transport_)
      << "\""
      << ",\"saved_controller_address\":\""
      << json_escape(this->persisted_controller_address_) << "\""
      << ",\"saved_controller_name\":\""
      << json_escape(this->persisted_controller_name_) << "\""
      << ",\"saved_controller_transport\":\""
      << transport_name(this->persisted_controller_transport_) << "\""
      << ",\"saved_target_address\":\""
      << json_escape(this->persisted_target_address_) << "\""
      << ",\"saved_target_name\":\""
      << json_escape(this->persisted_target_name_) << "\""
      << ",\"saved_target_transport\":\""
      << transport_name(this->persisted_target_transport_) << "\""
      << ",\"hid_report_ready\":" << (this->hid_report_ready_ ? "true" : "false")
      << ",\"hid_report_error\":\"" << json_escape(this->hid_report_error_) << "\""
      << ",\"hid_input_count\":" << this->hid_input_count_
      << ",\"last_hid_input_ms\":" << this->last_hid_input_ms_;
  out << "," << this->pairing_state_json_(target_device_bonded);
  this->write_input_observations_(out);
  out << ",\"hid_pairing\":" << (this->hid_pairing_ ? "true" : "false")
      << ",\"pair_forget_pending\":"
      << (this->pair_forget_pending_ ? "true" : "false")
      << ",\"pairing_elapsed_ms\":"
      << ((this->hid_pairing_ && this->pairing_started_ms_ != 0)
              ? millis() - this->pairing_started_ms_
              : 0)
      << ",\"device_refreshing\":"
      << (this->classic_refresh_state_ != ClassicRefreshState::IDLE ? "true" : "false")
      << ",\"device_refresh_elapsed_ms\":"
      << ((this->classic_refresh_state_ != ClassicRefreshState::IDLE &&
           this->classic_refresh_started_ms_ != 0)
              ? millis() - this->classic_refresh_started_ms_
              : 0)
      << ",\"bond_count\":"
      << (esp_bt_gap_get_bond_device_num() + esp_ble_get_bond_device_num())
      << ",\"hid_name\":\"" << json_escape(this->hid_name_) << "\""
      << ",\"capture_role\":\"" << json_escape(this->capture_role_) << "\""
      << ",\"capture_name\":\"" << json_escape(this->capture_name_) << "\""
      << ",\"pairing_passkey\":\"" << json_escape(this->classic_pairing_passkey_) << "\""
      << ",\"pair_error\":\"" << json_escape(this->pair_error_) << "\""
      << ",\"guided_trial_active\":" << (this->guided_trial_active_ ? "true" : "false")
      << ",\"guided_trial_complete\":" << (this->guided_trial_complete_ ? "true" : "false")
      << ",\"guided_press_seen\":" << (this->guided_press_seen_ ? "true" : "false")
      << ",\"guided_intermediate_release\":"
      << (this->guided_intermediate_release_seen_ ? "true" : "false")
      << ",\"guided_long_signal_seen\":" << (this->guided_long_signal_seen_ ? "true" : "false")
      << ",\"guided_release_requested\":" << (this->guided_release_requested_ ? "true" : "false")
      << ",\"guided_inferred_release\":"
      << ((!this->trials_.empty() && !this->trials_.back().events.empty() &&
           this->trials_.back().events.back().inferred)
              ? "true"
              : "false")
      << ",\"guided_label\":\"" << json_escape(this->current_label_) << "\""
      << ",\"guided_variant\":\"" << json_escape(this->current_variant_) << "\""
      << ",\"guided_error\":\"" << json_escape(this->guided_error_) << "\""
      << ",\"uptime_ms\":" << millis()
      << ",\"reset_reason\":\"" << json_escape(this->reset_reason_) << "\""
      << ",\"free_heap\":" << heap_caps_get_free_size(MALLOC_CAP_8BIT)
      << ",\"minimum_free_heap\":" << esp_get_minimum_free_heap_size()
      << ",\"largest_free_block\":" << heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)
      << ",\"trial_count\":"
      << (this->trials_.size() +
          (this->active_known_profile_ == nullptr
               ? 0
               : this->active_known_profile_->prepared_trial_count))
      << ",\"current_report_count\":" << this->current_reports_.size()
      << ",\"capture_export_ready\":"
      << (this->capture_export_ready_locked_() ? "true" : "false")
      << ",\"known_profile_id\":\"" << json_escape(this->known_profile_id_) << "\""
      << ",\"known_profile_name\":\"" << json_escape(this->known_profile_name_) << "\""
      << ",\"mapping_target_id\":\"" << json_escape(this->mapping_target_id_) << "\""
      << ",\"mapping_target_name\":\"" << json_escape(this->mapping_target_name_) << "\""
      << ",\"mapping_target_actions\":[";
  for (size_t index = 0; index < this->mapping_target_actions_.size(); index++) {
    if (index)
      out << ',';
    out << "\"" << json_escape(this->mapping_target_actions_[index]) << "\"";
  }
  out << "]"
      << ",\"known_actions\":[";
  if (this->active_known_profile_ != nullptr) {
    for (size_t index = 0; index < this->active_known_profile_->actions.size(); index++) {
      if (index)
        out << ',';
      out << "\"" << json_escape(this->active_known_profile_->actions[index].id) << "\"";
    }
  }
  out << "],\"devices\":[";
  for (size_t index = 0; index < this->devices_.size(); index++) {
    const auto &item = this->devices_[index];
    if (index)
      out << ',';
    out << "{\"address\":\"" << item.address << "\",\"name\":\"" << json_escape(item.name)
        << "\",\"transport\":\"" << transport_name(item.transport)
        << "\",\"rssi\":" << static_cast<int>(item.rssi) << '}';
  }
  out << "],\"recent_advertisements\":[";
  const size_t adv_start = this->advertisements_.size() > 20 ? this->advertisements_.size() - 20 : 0;
  for (size_t index = adv_start; index < this->advertisements_.size(); index++) {
    const auto &item = this->advertisements_[index];
    if (index != adv_start)
      out << ',';
    out << "{\"press_id\":" << item.press_id << ",\"rssi\":" << static_cast<int>(item.rssi)
        << ",\"address\":\"" << item.address << "\",\"name\":\"" << json_escape(item.name)
        << "\",\"payload\":\"" << item.payload << "\",\"duplicates\":"
        << item.duplicate_count << '}';
  }
  out << "],\"current_reports\":[";
  for (size_t index = 0; index < this->current_reports_.size(); index++) {
    const auto &item = this->current_reports_[index];
    if (index)
      out << ',';
    out << "{\"at_ms\":" << item.at_ms << ",\"report_id\":" << item.report_id
        << ",\"data\":\"" << item.data << "\"}";
  }
  out << "],\"trial_summaries\":[";
  std::vector<std::pair<std::string, std::string>> summary_keys;
  for (const auto &trial : this->trials_) {
    const auto key = std::make_pair(trial.label, trial.variant);
    if (std::find(summary_keys.begin(), summary_keys.end(), key) == summary_keys.end())
      summary_keys.push_back(key);
  }
  for (size_t key_index = 0; key_index < summary_keys.size(); key_index++) {
    const auto &key = summary_keys[key_index];
    std::vector<uint32_t> durations;
    const ActionTrial *shape = nullptr;
    bool stable = true;
    for (const auto &trial : this->trials_) {
      if (trial.label != key.first || trial.variant != key.second)
        continue;
      durations.push_back(trial.duration_ms);
      if (shape == nullptr) {
        shape = &trial;
        continue;
      }
      if (shape->events.size() != trial.events.size()) {
        stable = false;
        continue;
      }
      for (size_t event_index = 0; event_index < trial.events.size(); event_index++) {
        const auto &expected = shape->events[event_index];
        const auto &actual = trial.events[event_index];
        if (expected.report_id != actual.report_id || expected.usage != actual.usage ||
            expected.data != actual.data) {
          stable = false;
          break;
        }
      }
    }
    std::sort(durations.begin(), durations.end());
    uint64_t total = 0;
    for (const auto duration : durations)
      total += duration;
    const float mean = durations.empty() ? 0.0f : static_cast<float>(total) / durations.size();
    float median = 0.0f;
    if (!durations.empty()) {
      const size_t middle = durations.size() / 2;
      median = durations.size() % 2 ? durations[middle]
                                    : (durations[middle - 1] + durations[middle]) / 2.0f;
    }
    const float spread = median <= 0.0f || durations.empty()
                             ? 1.0f
                             : static_cast<float>(durations.back() - durations.front()) / median;
    const float sample_score = std::min(1.0f, durations.size() / 10.0f);
    const float timing_score = std::max(0.0f, 1.0f - std::min(spread, 1.0f));
    const float confidence = std::min(1.0f, (stable ? 0.55f : 0.15f) +
                                                0.25f * sample_score + 0.20f * timing_score);
    if (key_index)
      out << ',';
    out << "{\"label\":\"" << json_escape(key.first) << "\",\"variant\":\""
        << json_escape(key.second) << "\",\"count\":" << durations.size()
        << ",\"mean_ms\":" << static_cast<unsigned>(std::lround(mean))
        << ",\"median_ms\":" << static_cast<unsigned>(std::lround(median))
        << ",\"stable_sequence\":" << (stable ? "true" : "false")
        << ",\"confidence\":" << confidence << '}';
  }
  out << "]}";
  // Moving the string buffer avoids a second large allocation in the HTTP task.
  // That task shares the constrained internal heap with both Bluetooth stacks.
  return std::move(out).str();
}

std::string ESP32RemoteConfig::guided_state_json_(bool include_devices,
                                               bool include_advertisements) {
  const bool target_device_bonded = this->target_device_bonded_.load();
  std::lock_guard<std::mutex> lock(this->mutex_);
  std::ostringstream out;
  out << "{\"csrf_token\":\"" << this->csrf_token_ << "\""
      << ",\"boot_id\":\"" << this->boot_id_ << "\""
      << ",\"compact\":true"
      << ",\"target_device_pairing_known\":"
      << (this->target_device_address_configured_ ? "true" : "false")
      << ",\"target_device_bonded\":" << (target_device_bonded ? "true" : "false")
      << ",\"target_device_address\":\""
      << (this->target_device_address_configured_
              ? address_string(this->target_device_address_)
              : std::string{})
      << "\""
      << ",\"capture_role\":\"" << json_escape(this->capture_role_) << "\""
      << ",\"press_count\":" << this->completed_press_count_
      << ",\"advertisement_count\":" << this->foreground_advertisement_count_
      << ",\"power_sequence_active\":"
      << (this->power_sequence_active_ ? "true" : "false")
      << ",\"power_sequence_elapsed_ms\":"
      << (this->power_sequence_active_ && this->power_capture_started_ms_ != 0
              ? std::min<uint32_t>(POWER_CAPTURE_WINDOW_MS,
                                   millis() - this->power_capture_started_ms_)
              : (this->completed_press_count_ >= 10 ? POWER_CAPTURE_WINDOW_MS : 0))
      << ",\"pairing_signal_capture_active\":"
      << (this->pairing_signal_capture_active_ ? "true" : "false")
      << ",\"pairing_signal_count\":" << this->pairing_advertisements_.size()
      << ",\"power_sequence_press\":" << this->current_press_id_
      << ",\"wake_address\":\"" << json_escape(this->wake_address_) << "\""
      << ",\"wake_candidate_address\":\""
      << json_escape(this->wake_candidate_address_) << "\""
      << ",\"wake_candidate_name\":\"" << json_escape(this->wake_candidate_name_) << "\""
      << ",\"wake_candidate_presses\":" << this->wake_candidate_presses_
      << ",\"wake_candidate_confidence\":"
      << static_cast<unsigned>(this->wake_candidate_confidence_)
      << ",\"wake_candidates\":[";
  for (size_t index = 0; index < this->wake_candidate_options_.size(); index++) {
    const auto &candidate = this->wake_candidate_options_[index];
    if (index)
      out << ',';
    out << "{\"address\":\"" << json_escape(candidate.address)
        << "\",\"name\":\"" << json_escape(candidate.name)
        << "\",\"score\":" << candidate.score
        << ",\"advertisements\":" << candidate.advertisements
        << ",\"bursts\":" << candidate.bursts << '}';
  }
  out << "]"
      << ",\"wake_strategy\":\"" << json_escape(this->wake_strategy_) << "\""
      << ",\"wake_uses_configured_token\":"
      << (this->wake_uses_configured_token_ ? "true" : "false")
      << ",\"known_profile_fast_path\":"
      << (this->known_profile_adopted_without_pair_ ? "true" : "false")
      << ",\"known_profile_name\":\"" << json_escape(this->known_profile_name_) << "\""
      << ",\"hid_connected\":" << (this->hid_connected_ ? "true" : "false")
      << ",\"hid_pair_complete\":" << (this->hid_pair_complete_ ? "true" : "false")
      << ",\"hid_address\":\"" << json_escape(this->pairing_address_) << "\""
      << ",\"hid_transport\":\""
      << transport_name(this->hid_connected_ ? this->hid_transport_
                                             : this->pairing_transport_)
      << "\""
      << ",\"saved_controller_address\":\""
      << json_escape(this->persisted_controller_address_) << "\""
      << ",\"saved_controller_name\":\""
      << json_escape(this->persisted_controller_name_) << "\""
      << ",\"saved_controller_transport\":\""
      << transport_name(this->persisted_controller_transport_) << "\""
      << ",\"saved_target_address\":\""
      << json_escape(this->persisted_target_address_) << "\""
      << ",\"saved_target_name\":\""
      << json_escape(this->persisted_target_name_) << "\""
      << ",\"saved_target_transport\":\""
      << transport_name(this->persisted_target_transport_) << "\""
      << ",\"hid_report_ready\":" << (this->hid_report_ready_ ? "true" : "false")
      << ",\"hid_report_error\":\"" << json_escape(this->hid_report_error_) << "\""
      << ",\"hid_input_count\":" << this->hid_input_count_
      << ",\"last_hid_input_ms\":" << this->last_hid_input_ms_;
  out << "," << this->pairing_state_json_(target_device_bonded);
  this->write_input_observations_(out);
  out << ",\"hid_pairing\":" << (this->hid_pairing_ ? "true" : "false")
      << ",\"pair_forget_pending\":"
      << (this->pair_forget_pending_ ? "true" : "false")
      << ",\"pairing_elapsed_ms\":"
      << ((this->hid_pairing_ && this->pairing_started_ms_ != 0)
              ? millis() - this->pairing_started_ms_
              : 0)
      << ",\"device_refreshing\":"
      << (this->classic_refresh_state_ != ClassicRefreshState::IDLE ? "true" : "false")
      << ",\"device_refresh_elapsed_ms\":"
      << ((this->classic_refresh_state_ != ClassicRefreshState::IDLE &&
           this->classic_refresh_started_ms_ != 0)
              ? millis() - this->classic_refresh_started_ms_
              : 0)
      << ",\"bond_count\":"
      << (esp_bt_gap_get_bond_device_num() + esp_ble_get_bond_device_num())
      << ",\"hid_name\":\"" << json_escape(this->hid_name_) << "\""
      << ",\"capture_name\":\"" << json_escape(this->capture_name_) << "\""
      << ",\"pair_error\":\"" << json_escape(this->pair_error_) << "\""
      << ",\"guided_trial_active\":" << (this->guided_trial_active_ ? "true" : "false")
      << ",\"guided_trial_complete\":" << (this->guided_trial_complete_ ? "true" : "false")
      << ",\"guided_press_seen\":" << (this->guided_press_seen_ ? "true" : "false")
      << ",\"guided_intermediate_release\":"
      << (this->guided_intermediate_release_seen_ ? "true" : "false")
      << ",\"guided_long_signal_seen\":" << (this->guided_long_signal_seen_ ? "true" : "false")
      << ",\"guided_release_requested\":" << (this->guided_release_requested_ ? "true" : "false")
      << ",\"guided_inferred_release\":"
      << ((!this->trials_.empty() && !this->trials_.back().events.empty() &&
           this->trials_.back().events.back().inferred)
              ? "true"
              : "false")
      << ",\"guided_label\":\"" << json_escape(this->current_label_) << "\""
      << ",\"guided_variant\":\"" << json_escape(this->current_variant_) << "\""
      << ",\"guided_error\":\"" << json_escape(this->guided_error_) << "\""
      << ",\"uptime_ms\":" << millis()
      << ",\"reset_reason\":\"" << json_escape(this->reset_reason_) << "\""
      << ",\"free_heap\":" << heap_caps_get_free_size(MALLOC_CAP_8BIT)
      << ",\"minimum_free_heap\":" << esp_get_minimum_free_heap_size()
      << ",\"largest_free_block\":" << heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)
      << ",\"trial_count\":"
      << (this->trials_.size() +
          (this->active_known_profile_ == nullptr
               ? 0
               : this->active_known_profile_->prepared_trial_count))
      << ",\"current_report_count\":" << this->current_reports_.size()
      << ",\"capture_export_ready\":"
      << (this->capture_export_ready_locked_() ? "true" : "false")
      << ",\"known_profile_id\":\"" << json_escape(this->known_profile_id_) << "\""
      << ",\"known_profile_name\":\"" << json_escape(this->known_profile_name_) << "\""
      << ",\"mapping_target_id\":\"" << json_escape(this->mapping_target_id_) << "\""
      << ",\"mapping_target_name\":\"" << json_escape(this->mapping_target_name_) << "\""
      << ",\"mapping_target_actions\":[";
  for (size_t index = 0; index < this->mapping_target_actions_.size(); index++) {
    if (index)
      out << ',';
    out << "\"" << json_escape(this->mapping_target_actions_[index]) << "\"";
  }
  out << "]"
      << ",\"known_actions\":[";
  if (this->active_known_profile_ != nullptr) {
    for (size_t index = 0; index < this->active_known_profile_->actions.size(); index++) {
      if (index)
        out << ',';
      out << "\"" << json_escape(this->active_known_profile_->actions[index].id) << "\"";
    }
  }
  out << "],\"devices\":[";
  // Discovery retains up to 40 candidates, but the browser already merges
  // candidates across polls. Send a small rotating page instead of growing a
  // single JSON string until its next capacity allocation aborts in the
  // fragmented Bluetooth heap.
  if (include_devices && !this->power_sequence_active_ && !this->devices_.empty()) {
    const size_t count = std::min(MAX_COMPACT_DEVICES_PER_POLL, this->devices_.size());
    const size_t start = this->compact_device_cursor_ % this->devices_.size();
    for (size_t offset = 0; offset < count; offset++) {
      const auto &item = this->devices_[(start + offset) % this->devices_.size()];
      if (offset)
        out << ',';
      out << "{\"address\":\"" << item.address << "\",\"name\":\""
          << json_escape(item.name) << "\",\"transport\":\""
          << transport_name(item.transport) << "\",\"rssi\":"
          << static_cast<int>(item.rssi) << '}';
    }
    this->compact_device_cursor_ = (start + count) % this->devices_.size();
  }
  out << "],\"recent_advertisements\":[";
  if (include_advertisements && !this->power_sequence_active_) {
    const size_t advertisement_start =
        this->advertisements_.size() > MAX_COMPACT_ADVERTISEMENTS
            ? this->advertisements_.size() - MAX_COMPACT_ADVERTISEMENTS
            : 0;
    for (size_t index = advertisement_start; index < this->advertisements_.size(); index++) {
      const auto &item = this->advertisements_[index];
      if (index != advertisement_start)
        out << ',';
      out << "{\"press_id\":" << item.press_id
          << ",\"rssi\":" << static_cast<int>(item.rssi)
          << ",\"address\":\"" << item.address
          << "\",\"name\":\"" << json_escape(item.name)
          << "\",\"payload\":\"" << item.payload
          << "\",\"duplicates\":" << item.duplicate_count << '}';
    }
  }
  out << "]}";
  return std::move(out).str();
}

esp_err_t ESP32RemoteConfig::send_capture_json_(httpd_req_t *req) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  if (this->capture_role_ == "target" && this->active_known_profile_ != nullptr) {
    const char *profile_json = this->active_known_profile_->profile_json;
    esp_err_t result = httpd_resp_send_chunk(req, profile_json, std::strlen(profile_json));
    if (result == ESP_OK)
      result = httpd_resp_send_chunk(req, nullptr, 0);
    return result;
  }
  esp_err_t result = ESP_OK;
  const auto send = [&](const std::string &chunk) {
    if (result == ESP_OK)
      result = httpd_resp_send_chunk(req, chunk.data(), chunk.size());
  };
  std::ostringstream chunk;
  chunk << "{\"schema_version\":1,\"kind\":\"capture\",\"id\":\""
        << filename_slug(this->capture_name_) << "\",\"name\":\""
        << json_escape(this->capture_name_) << "\",\"capture_role\":\""
        << json_escape(this->capture_role_) << "\",\"private\":true,\"known_profile_id\":\""
        << json_escape(this->known_profile_id_) << "\",\"transport\":\""
        << transport_name(this->hid_transport_) << "\",\"mapping_target\":{"
           "\"id\":\""
        << json_escape(this->mapping_target_id_) << "\",\"name\":\""
        << json_escape(this->mapping_target_name_) << "\",\"actions\":[";
  for (size_t index = 0; index < this->mapping_target_actions_.size(); index++) {
    if (index)
      chunk << ',';
    chunk << "\"" << json_escape(this->mapping_target_actions_[index]) << "\"";
  }
  chunk << "]},\"action_order\":[";
  const std::vector<std::string> *capture_order = &this->capture_action_order_;
  if (this->capture_role_ == "control" && !this->mapping_target_actions_.empty())
    capture_order = &this->mapping_target_actions_;
  for (size_t index = 0; index < capture_order->size(); index++) {
    if (index)
      chunk << ',';
    chunk << "\"" << json_escape((*capture_order)[index]) << "\"";
  }
  chunk << "],"
           "\"identity\":{\"name\":\""
        << json_escape(this->capture_name_) << "\",\"captured_name\":\""
        << json_escape(this->hid_name_) << "\",\"manufacturer\":\""
        << json_escape(this->identity_manufacturer_) << "\",\"model\":\""
        << json_escape(this->identity_model_) << "\",\"serial_number\":\""
        << json_escape(this->identity_serial_number_) << "\",\"firmware_revision\":\""
        << json_escape(this->identity_firmware_revision_) << "\",\"appearance\":"
        << this->identity_appearance_ << ",\"pnp_id\":{\"vendor_id_source\":"
        << static_cast<unsigned>(this->identity_vendor_id_source_)
        << ",\"vendor_id\":" << this->identity_vendor_id_
        << ",\"product_id\":" << this->identity_product_id_
        << ",\"product_version\":" << this->identity_product_version_ << "}},"
           "\"wake_candidate_address\":\""
        << json_escape(this->wake_address_) << "\",\"hid\":{\"name\":\""
        << json_escape(this->hid_name_) << "\",\"descriptor\":\"" << this->hid_descriptor_
        << "\"}";
  if (this->capture_role_ == "target" &&
      (this->wake_strategy_ == "static" || this->wake_strategy_ == "counter")) {
    chunk << ",\"wake\":{\"strategy\":\"" << this->wake_strategy_
          << "\",\"advertised_name\":\""
          << json_escape(this->wake_candidate_name_.empty() ? this->capture_name_
                                                             : this->wake_candidate_name_)
          << "\"";
    if (this->wake_has_company_id_)
      chunk << ",\"company_id\":" << this->wake_company_id_;
    if (this->wake_strategy_ == "static") {
      chunk << ",\"payload\":\"" << this->wake_payload_ << "\"";
    } else {
      const uint64_t modulus = uint64_t{1} << (8 * this->wake_counter_width_);
      chunk << ",\"template\":\"" << this->wake_payload_ << "\",\"counter\":{"
            << "\"offset\":" << static_cast<unsigned>(this->wake_counter_offset_)
            << ",\"width\":" << static_cast<unsigned>(this->wake_counter_width_)
            << ",\"byte_order\":\""
            << (this->wake_counter_little_endian_ ? "little" : "big") << "\""
            << ",\"step\":" << this->wake_counter_step_
            << ",\"modulus\":" << modulus
            << ",\"last_observed\":" << this->wake_counter_last_ << '}';
    }
    chunk << ",\"dwell_ms\":1500,\"off_air_gap_ms\":500}";
  } else if (this->capture_role_ == "target" && !this->wake_address_.empty()) {
    chunk << ",\"wake_inference\":{\"status\":\"ambiguous\"}";
  }
  if (this->capture_role_ == "target" && !this->pairing_advertisements_.empty()) {
    chunk << ",\"pairing_capture\":{\"status\":\"observed\",\"advertisements\":[";
    for (size_t index = 0; index < this->pairing_advertisements_.size(); index++) {
      const auto &item = this->pairing_advertisements_[index];
      if (index)
        chunk << ',';
      chunk << "{\"at_ms\":" << item.at_ms << ",\"rssi\":"
            << static_cast<int>(item.rssi) << ",\"address_type\":"
            << static_cast<int>(item.address_type) << ",\"address\":\""
            << item.address << "\",\"name\":\"" << json_escape(item.name)
            << "\",\"payload\":\"" << item.payload
            << "\",\"duplicate_count\":" << item.duplicate_count << '}';
    }
    chunk << "]}";
  }
  chunk << ",\"advertisements\":[";
  send(chunk.str());
  for (size_t index = 0; index < this->advertisements_.size(); index++) {
    const auto &item = this->advertisements_[index];
    chunk.str("");
    chunk.clear();
    if (index)
      chunk << ',';
    chunk << "{\"at_ms\":" << item.at_ms << ",\"press_id\":" << item.press_id
          << ",\"rssi\":" << static_cast<int>(item.rssi) << ",\"address_type\":"
          << static_cast<int>(item.address_type) << ",\"address\":\"" << item.address
          << "\",\"name\":\"" << json_escape(item.name) << "\",\"payload\":\""
          << item.payload << "\",\"duplicate_count\":" << item.duplicate_count << '}';
    send(chunk.str());
  }
  send("],\"trials\":[");
  bool wrote_prepared_trials = false;
  if (this->active_known_profile_ != nullptr) {
    const char *prepared = this->active_known_profile_->prepared_trials_json;
    const size_t prepared_length = std::strlen(prepared);
    if (prepared_length > 2 && result == ESP_OK) {
      result = httpd_resp_send_chunk(req, prepared + 1, prepared_length - 2);
      wrote_prepared_trials = true;
    }
  }
  for (size_t index = 0; index < this->trials_.size(); index++) {
    const auto &trial = this->trials_[index];
    chunk.str("");
    chunk.clear();
    if (index || wrote_prepared_trials)
      chunk << ',';
    chunk << "{\"label\":\"" << json_escape(trial.label) << "\",\"variant\":\""
          << json_escape(trial.variant) << "\"";
    if (!trial.target_action.empty())
      chunk << ",\"target_action\":\"" << json_escape(trial.target_action) << "\"";
    chunk << ",\"duration_ms\":" << trial.duration_ms
          << ",\"events\":[";
    send(chunk.str());
    for (size_t event_index = 0; event_index < trial.events.size(); event_index++) {
      const auto &event = trial.events[event_index];
      const char *type = event.usage == ESP_HID_USAGE_KEYBOARD
                             ? "keyboard"
                             : (event.usage == ESP_HID_USAGE_CCONTROL ? "consumer" : "raw");
      chunk.str("");
      chunk.clear();
      if (event_index)
        chunk << ',';
      chunk << "{\"at_ms\":" << event.at_ms << ",\"report_type\":\"" << type
            << "\",\"report_id\":" << event.report_id << ",\"map_index\":"
            << static_cast<int>(event.map_index) << ",\"data\":\"" << event.data
            << "\",\"inferred\":" << (event.inferred ? "true" : "false") << "}";
      send(chunk.str());
    }
    send("]}");
  }
  send("]}");
  if (result == ESP_OK)
    result = httpd_resp_send_chunk(req, nullptr, 0);
  return result;
}

void ESP32RemoteConfig::start_http_server_() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = this->http_port_;
  config.max_uri_handlers = 8;
  config.stack_size = 5632;
  const esp_err_t result = httpd_start(&this->http_server_, &config);
  if (result != ESP_OK) {
    ESP_LOGE(TAG, "Could not start learner web UI on port %u: %s", this->http_port_,
             esp_err_to_name(result));
    this->http_server_ = nullptr;
    this->next_http_attempt_ms_ = millis() + 10000;
    return;
  }
  httpd_uri_t root{.uri = "/", .method = HTTP_GET, .handler = &ESP32RemoteConfig::root_handler_, .user_ctx = this};
  httpd_uri_t state{.uri = "/api/state", .method = HTTP_GET, .handler = &ESP32RemoteConfig::state_handler_, .user_ctx = this};
  httpd_uri_t guided_state{.uri = "/api/guided-state", .method = HTTP_GET, .handler = &ESP32RemoteConfig::guided_state_handler_, .user_ctx = this};
  httpd_uri_t command{.uri = "/api/command", .method = HTTP_POST, .handler = &ESP32RemoteConfig::command_handler_, .user_ctx = this};
  httpd_uri_t capture{.uri = "/capture.esp32-remote.json", .method = HTTP_GET, .handler = &ESP32RemoteConfig::export_handler_, .user_ctx = this};
  httpd_register_uri_handler(this->http_server_, &root);
  httpd_register_uri_handler(this->http_server_, &state);
  httpd_register_uri_handler(this->http_server_, &guided_state);
  httpd_register_uri_handler(this->http_server_, &command);
  httpd_register_uri_handler(this->http_server_, &capture);
  ESP_LOGI(TAG, "Learner web UI listening on port %u", this->http_port_);
}

esp_err_t ESP32RemoteConfig::root_handler_(httpd_req_t *req) {
  auto *self = static_cast<ESP32RemoteConfig *>(req->user_ctx);
  if (!self->authenticated_(req))
    return self->send_unauthorised_(req);
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(LEARNER_UI_GZIP),
                         LEARNER_UI_GZIP_SIZE);
}

esp_err_t ESP32RemoteConfig::state_handler_(httpd_req_t *req) {
  auto *self = static_cast<ESP32RemoteConfig *>(req->user_ctx);
  if (!self->authenticated_(req))
    return self->send_unauthorised_(req);
  if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 12 * 1024) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Retry-After", "1");
    return httpd_resp_sendstr(req, "{\"error\":\"ESP32 REMOTE is temporarily busy\"}");
  }
  // A full state response includes capture histories and can exceed the
  // largest contiguous block while both Bluetooth stacks are active. Return
  // the compact schema instead of letting std::ostringstream abort the device.
  bool radio_scan_active = false;
  bool universal_remote_active = false;
  {
    std::lock_guard<std::mutex> lock(self->mutex_);
    universal_remote_active = self->capture_role_ == "control";
    radio_scan_active = self->power_sequence_active_ ||
                        self->classic_refresh_state_ != ClassicRefreshState::IDLE;
  }
  const bool compact = radio_scan_active || universal_remote_active ||
                       heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 24 * 1024;
  const std::string body =
      compact ? self->guided_state_json_() : self->state_json_();
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, body.c_str(), body.size());
}

esp_err_t ESP32RemoteConfig::guided_state_handler_(httpd_req_t *req) {
  auto *self = static_cast<ESP32RemoteConfig *>(req->user_ctx);
  if (!self->authenticated_(req))
    return self->send_unauthorised_(req);
  if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 12 * 1024) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Retry-After", "1");
    return httpd_resp_sendstr(req, "{\"compact\":true,\"backpressure\":true}");
  }
  char query[64]{};
  char view[24]{};
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK)
    httpd_query_key_value(query, "view", view, sizeof(view));
  const bool include_devices = std::strcmp(view, "devices") == 0;
  const bool include_advertisements = std::strcmp(view, "power") == 0;
  const std::string body =
      self->guided_state_json_(include_devices, include_advertisements);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, body.c_str(), body.size());
}

esp_err_t ESP32RemoteConfig::command_handler_(httpd_req_t *req) {
  return static_cast<ESP32RemoteConfig *>(req->user_ctx)->handle_command_(req);
}

esp_err_t ESP32RemoteConfig::export_handler_(httpd_req_t *req) {
  auto *self = static_cast<ESP32RemoteConfig *>(req->user_ctx);
  if (!self->authenticated_(req))
    return self->send_unauthorised_(req);
  std::string filename;
  bool export_ready = false;
  {
    std::lock_guard<std::mutex> lock(self->mutex_);
    filename = filename_slug(self->capture_name_) + ".json";
    export_ready = self->capture_export_ready_locked_();
  }
  if (!export_ready) {
    httpd_resp_set_status(req, "409 Conflict");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(
        req, "Complete target identification or remote capture before downloading.",
        HTTPD_RESP_USE_STRLEN);
  }
  const std::string disposition = "attachment; filename=\"" + filename + "\"";
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Content-Disposition", disposition.c_str());
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return self->send_capture_json_(req);
}

esp_err_t ESP32RemoteConfig::handle_command_(httpd_req_t *req) {
  if (!this->authenticated_(req))
    return this->send_unauthorised_(req);
  if (!this->csrf_valid_(req)) {
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid CSRF token");
    return ESP_FAIL;
  }
  if (!this->rate_limit_ok_()) {
    httpd_resp_set_status(req, "429 Too Many Requests");
    httpd_resp_set_hdr(req, "Retry-After", "1");
    return httpd_resp_send(req, "ESP32 REMOTE is busy. Wait a moment, then try again.",
                           HTTPD_RESP_USE_STRLEN);
  }
  if (req->content_len <= 0 || req->content_len > 512) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid command body");
    return ESP_FAIL;
  }
  std::string body(req->content_len, '\0');
  if (httpd_req_recv(req, body.data(), body.size()) <= 0)
    return ESP_FAIL;
  char action[64]{};
  char label[192]{};
  char variant[48]{};
  char address[64]{};
  char transport[32]{};
  char name[192]{};
  char role[32]{};
  char order[512]{};
  char target_id[96]{};
  char target_name[192]{};
  char target_action[192]{};
  const esp_err_t action_result = httpd_query_key_value(body.c_str(), "action", action, sizeof(action));
  httpd_query_key_value(body.c_str(), "label", label, sizeof(label));
  httpd_query_key_value(body.c_str(), "variant", variant, sizeof(variant));
  httpd_query_key_value(body.c_str(), "address", address, sizeof(address));
  httpd_query_key_value(body.c_str(), "transport", transport, sizeof(transport));
  httpd_query_key_value(body.c_str(), "name", name, sizeof(name));
  httpd_query_key_value(body.c_str(), "role", role, sizeof(role));
  httpd_query_key_value(body.c_str(), "order", order, sizeof(order));
  httpd_query_key_value(body.c_str(), "target_id", target_id, sizeof(target_id));
  httpd_query_key_value(body.c_str(), "target_name", target_name, sizeof(target_name));
  httpd_query_key_value(body.c_str(), "target_action", target_action,
                        sizeof(target_action));
  if (action_result != ESP_OK || !form_url_decode(action) || !form_url_decode(label) ||
      !form_url_decode(variant) || !form_url_decode(address) || !form_url_decode(name) ||
      !form_url_decode(role) || !form_url_decode(order) || !form_url_decode(transport) ||
      !form_url_decode(target_action)) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid URL-encoded command values");
    return ESP_FAIL;
  }
  bool ok = true;
  bool compact_response = false;
  bool acknowledgement_response = false;
  if (std::strcmp(action, "power-sequence-start") == 0) {
    ok = address[0] != '\0';
    if (ok)
      this->start_power_sequence_(address);
    compact_response = ok;
  }
  else if (std::strcmp(action, "power-sequence-stop") == 0) {
    this->finish_power_sequence_();
    compact_response = true;
  }
  else if (std::strcmp(action, "power-sequence-cancel") == 0) {
    this->cancel_power_sequence_();
    compact_response = true;
  }
  else if (std::strcmp(action, "wake-candidate-select") == 0 && address[0] != '\0') {
    ok = this->select_wake_candidate_(address);
    compact_response = ok;
  }
  else if (std::strcmp(action, "pairing-signal-start") == 0) {
    {
      std::lock_guard<std::mutex> lock(this->mutex_);
      this->pairing_advertisements_.clear();
      this->pairing_signal_capture_active_ = true;
    }
    this->refresh_devices_();
  }
  else if (std::strcmp(action, "pairing-signal-stop") == 0) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->pairing_signal_capture_active_ = false;
  }
  else if (std::strcmp(action, "press-start") == 0)
    this->start_press_();
  else if (std::strcmp(action, "press-stop") == 0)
    this->stop_press_();
  else if (std::strcmp(action, "pair") == 0) {
    if (name[0] != '\0')
      ok = this->set_capture_name_(name);
    if (ok)
      ok = this->pair_(address, transport[0] == '\0' ? "ble_hid" : transport,
                       name, true);
    compact_response = ok;
  } else if (std::strcmp(action, "capture-name") == 0) {
    ok = this->set_capture_name_(name);
    compact_response = ok;
  }
  else if (std::strcmp(action, "capture-role") == 0) {
    ok = this->set_capture_role_(role);
    compact_response = ok;
  }
  else if (std::strcmp(action, "known-target") == 0)
    ok = form_url_decode(target_id) && this->select_known_profile_(target_id);
  else if (std::strcmp(action, "xgimi-controller-start") == 0) {
    // Preserve the generic learner in the firmware, but make the Titan setup
    // transition atomic. The previous browser sequence issued reset, role and
    // mapping mutations separately and could trip the HTTP mutation limiter.
    this->reset_capture_();
    ok = this->set_mapping_target_(
        "xgimi_titan_noir", "XGIMI Titan Noir",
        "mute,shortcut_1,shortcut_2,shortcut_3,shortcut_4,autofocus,manual_focus,"
        "picture,input,cursor_up,cursor_down,cursor_left,cursor_right,cursor_enter,"
        "back,settings_menu,game_menu,home,volume_down,volume_up");
  }
  else if (std::strcmp(action, "capture-order") == 0) {
    ok = this->set_capture_order_(order);
    compact_response = ok;
  } else if (std::strcmp(action, "mapping-target") == 0) {
    ok = form_url_decode(target_id) && form_url_decode(target_name) &&
         this->set_mapping_target_(target_id, target_name, order);
    acknowledgement_response = ok;
  }
  else if (std::strcmp(action, "device-refresh") == 0) {
    this->refresh_devices_();
    // Classic discovery consumes a large part of the shared Bluetooth heap.
    // Never build the full capture JSON while a scan is starting.
    compact_response = true;
  } else if (std::strcmp(action, "device-refresh-stop") == 0) {
    this->stop_device_refresh_();
    compact_response = true;
  }
  else if (std::strcmp(action, "pair-forget") == 0) {
    ok = this->forget_pairing_(address, transport, name);
    compact_response = ok;
  }
  else if (std::strcmp(action, "capture-reset") == 0)
    this->reset_capture_();
  else if (std::strcmp(action, "configuration-reset") == 0) {
    ok = this->reset_configuration_();
    compact_response = ok;
  }
  else if (std::strcmp(action, "mode-bridge") == 0) {
    ok = esp32_remote_mode::save(esp32_remote_mode::FirmwareMode::BRIDGE);
    if (ok) {
      this->bluetooth_reset_at_ms_ = millis() + 1800;
    }
  }
  else if (std::strcmp(action, "trial-start") == 0 && label[0] != '\0')
    this->start_trial_(label, variant[0] == '\0' ? "short" : variant);
  else if (std::strcmp(action, "guided-trial-start") == 0 && label[0] != '\0' &&
           (std::strcmp(variant, "short") == 0 || std::strcmp(variant, "long") == 0)) {
    this->start_guided_trial_(label, variant, target_action);
    compact_response = true;
  }
  else if (std::strcmp(action, "trial-stop") == 0)
    this->stop_trial_();
  else if (std::strcmp(action, "trial-cancel") == 0) {
    this->cancel_trial_();
    compact_response = true;
  }
  else
    ok = false;
  if (!ok) {
    std::string error = "That action is not available right now.";
    if (std::strcmp(action, "pair") == 0 ||
        std::strcmp(action, "pair-forget") == 0) {
      std::lock_guard<std::mutex> lock(this->mutex_);
      if (!this->pair_error_.empty())
        error = this->pair_error_;
    }
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error.c_str());
    return ESP_FAIL;
  }
  if (acknowledgement_response) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "{\"ack\":true}");
  }
  return compact_response ? guided_state_handler_(req) : state_handler_(req);
}

bool ESP32RemoteConfig::authenticated_(httpd_req_t *req) const {
  if (this->basic_authorisation_.empty())
    return true;
  char value[256]{};
  if (httpd_req_get_hdr_value_str(req, "Authorization", value, sizeof(value)) != ESP_OK)
    return false;
  const size_t actual_length = std::strlen(value);
  if (actual_length != this->basic_authorisation_.size())
    return false;
  uint8_t difference = 0;
  for (size_t index = 0; index < actual_length; index++)
    difference |= static_cast<uint8_t>(value[index] ^ this->basic_authorisation_[index]);
  return difference == 0;
}

bool ESP32RemoteConfig::csrf_valid_(httpd_req_t *req) const {
  char token[64]{};
  return httpd_req_get_hdr_value_str(req, "X-CSRF-Token", token, sizeof(token)) == ESP_OK &&
         this->csrf_token_ == token;
}

bool ESP32RemoteConfig::rate_limit_ok_() {
  const uint32_t now = millis();
  if (this->last_mutation_ms_ != 0 && now - this->last_mutation_ms_ < 75)
    return false;
  this->last_mutation_ms_ = now;
  return true;
}

esp_err_t ESP32RemoteConfig::send_unauthorised_(httpd_req_t *req) const {
  httpd_resp_set_status(req, "401 Unauthorized");
  httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"ESP32 REMOTE learner\", charset=\"UTF-8\"");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, "Authentication required", HTTPD_RESP_USE_STRLEN);
}

}  // namespace esphome::esp32_remote_config
