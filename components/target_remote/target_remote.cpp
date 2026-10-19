#include "target_remote.h"

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <esp_err.h>
#include <cstring>
#include <vector>

namespace esphome::target_remote {

static const char *const TAG = "target_remote";
static constexpr uint16_t IMMEDIATE_POWER_OFF_HOLD_MS = 1500;
static constexpr uint32_t POWER_OFF_RETRY_INTERVAL_MS = 500;
static constexpr uint32_t POWER_ON_AFTER_OFF_SETTLE_MS = 15000;
static constexpr uint32_t STARTUP_OBSERVATION_GRACE_MS = 5000;
static constexpr uint32_t ACTUAL_OFF_DEBOUNCE_MS = 500;
// The bundled XGIMI profile established this conservative directed-reconnect
// window. Other profiles can still use it as a harmless bounded attempt before
// the normal undirected pairing advertisement resumes.
static constexpr uint32_t DIRECTED_PAIRING_FALLBACK_MS = 10000;
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
// The projector-address capture reported the first general packet 1,949 ms
// after the directed report. High-duty directed advertising itself is capped
// at 1.28 s, leaving a short controller-silent gap before the fallback.
static constexpr uint32_t DIAGNOSTIC_HIGH_DUTY_FALLBACK_MS = 1949;
#endif
static constexpr uint32_t WAKE_COUNTER_PREF_KEY = 0x58474331;
static constexpr uint8_t WAKE_COUNTER_PREF_MAGIC = 0xA7;
static constexpr uint32_t WAKE_TOKEN_FINGERPRINT_PREF_KEY = 0x58475431;
static constexpr uint8_t WAKE_TOKEN_FINGERPRINT_PREF_MAGIC = 0xB4;
static constexpr uint32_t HID_SUBSCRIPTION_PREF_KEY = 0x58474831;
// 0xD4 could retain subscription flags across a fresh key exchange. Bump the
// record version so firmware carrying that ambiguous legacy proof starts from
// not-ready and requires genuine CCCD writes once.
static constexpr uint8_t HID_SUBSCRIPTION_PREF_MAGIC = 0xD5;
static constexpr uint32_t TARGET_NAME_PREF_KEY = esp32_remote_identity::TARGET_NAME_PREF_KEY;
static constexpr uint8_t TARGET_NAME_PREF_MAGIC = esp32_remote_identity::TARGET_NAME_PREF_MAGIC;
static constexpr uint16_t TARGET_NAME_GATTC_APP_ID = 0x5243;
static constexpr uint16_t GENERIC_ACCESS_SERVICE_UUID = 0x1800;
static constexpr uint16_t DEVICE_NAME_CHARACTERISTIC_UUID = 0x2A00;
static constexpr uint8_t XGIMI_PAIRING_ADV_FLAGS =
    ESP_BLE_ADV_FLAG_LIMIT_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT;
static constexpr uint16_t XGIMI_PRIMARY_KEYBOARD_APPEARANCE = 0x03C1;
static constexpr uint16_t XGIMI_SCAN_RESPONSE_REMOTE_APPEARANCE = 0x0180;

static uint32_t wake_token_fingerprint(const std::vector<uint8_t> &token) {
  uint32_t hash = 2166136261U;
  for (const uint8_t value : token) {
    hash ^= value;
    hash *= 16777619U;
  }
  return hash;
}

void TargetRemote::set_wake_token(const std::vector<uint8_t> &token) {
  this->wake_token_ = token;
  // The compiled fallback must use the same address-binding path as an
  // installed programme. A token-only fallback otherwise keeps six zeroes
  // where the bundled profile expects the projector address.
  this->wake_payload_template_.assign(1, 0);
  this->wake_payload_template_.insert(this->wake_payload_template_.end(),
                                      token.begin(), token.end());
  if (this->pairing_peer_configured_)
    this->bind_target_address_(this->pairing_peer_address_);
}

void TargetRemote::set_pairing_peer_address(uint8_t a, uint8_t b, uint8_t c,
                                           uint8_t d, uint8_t e, uint8_t f) {
  const uint8_t address[ESP_BD_ADDR_LEN] = {a, b, c, d, e, f};
  this->bind_target_address_(address);
}

void TargetRemote::bind_target_address_(const uint8_t address[ESP_BD_ADDR_LEN]) {
  std::memcpy(this->pairing_peer_address_, address, ESP_BD_ADDR_LEN);
  this->pairing_peer_configured_ = true;
  if (this->wake_strategy_ != 2 || this->wake_company_id_ != 0x0046 ||
      this->wake_counter_offset_ != 0 || this->wake_counter_width_ != 1 ||
      this->wake_payload_template_.size() != 16)
    return;
  for (size_t index = 0; index < ESP_BD_ADDR_LEN; index++)
    this->wake_payload_template_[1 + index] = address[ESP_BD_ADDR_LEN - 1 - index];
  const std::vector<uint8_t> active_token(this->wake_payload_template_.begin() + 1,
                                          this->wake_payload_template_.end());
  const uint32_t fingerprint = wake_token_fingerprint(active_token);
  if (this->preferences_ready_) {
    const SavedWakeTokenFingerprint saved{WAKE_TOKEN_FINGERPRINT_PREF_MAGIC, fingerprint};
    if (this->wake_token_fingerprint_pref_.save(&saved)) {
      this->persisted_wake_token_fingerprint_valid_ = true;
      this->persisted_wake_token_fingerprint_ = fingerprint;
    }
  }
  ESP_LOGI(TAG,
           "Bound the wake packet to target %02X:%02X:%02X:%02X:%02X:%02X",
           address[0], address[1], address[2], address[3], address[4], address[5]);
}

void TargetRemote::configure_wake_program(uint8_t strategy,
                                         const std::string &advertised_name,
                                         uint16_t company_id,
                                         const std::vector<uint8_t> &payload_template,
                                         uint8_t counter_offset, uint8_t counter_width,
                                         bool counter_little_endian, uint32_t counter_step,
                                         uint32_t last_counter, uint16_t dwell_ms,
                                         uint16_t gap_ms) {
  if (strategy < 1 || strategy > 2 || payload_template.empty())
    return;
  this->wake_strategy_ = strategy;
  this->wake_advertised_name_ = advertised_name;
  this->wake_company_id_ = company_id;
  this->wake_payload_template_ = payload_template;
  const bool xgimi_counter_program =
      strategy == 2 && company_id == 0x0046 && counter_offset == 0 &&
      counter_width == 1 && payload_template.size() == 16;
  if (xgimi_counter_program) {
    // This model-level company-0x000D block was captured from the original
    // connectable/pairing advertisement. It is not the installation-specific
    // company-0x0046 wake token and does not require cloning the remote's MAC.
    this->pairing_manufacturer_data_ =
        {0x0D, 0x00, 0x38, 0x38, 0x02, 0x00, 0x00, 0x01};
    if (this->prefer_configured_wake_token_ &&
        this->wake_token_.size() + 1 == payload_template.size()) {
      // Migration builds can carry a previously target-validated token. A
      // freshly installed learner bundle disables this override because its
      // token was captured before the original remote left the target device.
      this->wake_payload_template_.assign(1, 0);
      this->wake_payload_template_.insert(this->wake_payload_template_.end(),
                                          this->wake_token_.begin(), this->wake_token_.end());
      ESP_LOGW(TAG, "Using the saved, target-validated XGIMI wake token instead of the bundled profile suffix");
    }
  }
  this->wake_counter_offset_ = counter_offset;
  this->wake_counter_width_ = counter_width;
  this->wake_counter_little_endian_ = counter_little_endian;
  this->wake_counter_step_ = counter_step == 0 ? 1 : counter_step;
  this->wake_counter_dwell_ms_ = dwell_ms < 100 ? 100 : dwell_ms;
  this->wake_advertisement_gap_ms_ = gap_ms < 20 ? 20 : gap_ms;
  if (xgimi_counter_program && this->pairing_peer_configured_)
    this->bind_target_address_(this->pairing_peer_address_);
  if (xgimi_counter_program) {
    const std::vector<uint8_t> active_token(this->wake_payload_template_.begin() + 1,
                                            this->wake_payload_template_.end());
    const uint32_t fingerprint = wake_token_fingerprint(active_token);
    if (!this->persisted_wake_token_fingerprint_valid_ ||
        this->persisted_wake_token_fingerprint_ != fingerprint) {
      this->last_wake_counter_ = last_counter;
      this->last_wake_counter_valid_ = true;
      this->persisted_wake_counter_valid_ = false;
      this->persist_last_wake_counter_();
      const SavedWakeTokenFingerprint saved{WAKE_TOKEN_FINGERPRINT_PREF_MAGIC, fingerprint};
      if (this->wake_token_fingerprint_pref_.save(&saved)) {
        this->persisted_wake_token_fingerprint_valid_ = true;
        this->persisted_wake_token_fingerprint_ = fingerprint;
      }
      ESP_LOGI(TAG, "Wake token changed; reset the rolling baseline to learned counter %u (0x%02X)",
               static_cast<unsigned>(last_counter), static_cast<unsigned>(last_counter));
    }
  } else if (strategy == 2 && !this->last_wake_counter_valid_) {
    this->last_wake_counter_ = last_counter;
    this->last_wake_counter_valid_ = true;
  }
}

void TargetRemote::setup() {
  this->wake_counter_pref_ =
      global_preferences->make_preference<SavedWakeCounter>(WAKE_COUNTER_PREF_KEY, true);
  this->wake_token_fingerprint_pref_ =
      global_preferences->make_preference<SavedWakeTokenFingerprint>(
          WAKE_TOKEN_FINGERPRINT_PREF_KEY, true);
  this->hid_subscription_pref_ =
      global_preferences->make_preference<SavedHidSubscriptions>(HID_SUBSCRIPTION_PREF_KEY, true);
  this->target_name_pref_ =
      global_preferences->make_preference<SavedTargetName>(TARGET_NAME_PREF_KEY, true);
  this->preferences_ready_ = true;
  SavedWakeCounter saved{};
  if (this->wake_counter_pref_.load(&saved) && saved.magic == WAKE_COUNTER_PREF_MAGIC) {
    this->last_wake_counter_valid_ = true;
    this->last_wake_counter_ = saved.counter;
    this->persisted_wake_counter_valid_ = true;
    this->persisted_wake_counter_ = saved.counter;
    ESP_LOGI(TAG, "Restored last wake counter %u (0x%02X)",
             static_cast<unsigned>(saved.counter), static_cast<unsigned>(saved.counter));
  }
  SavedWakeTokenFingerprint saved_fingerprint{};
  if (this->wake_token_fingerprint_pref_.load(&saved_fingerprint) &&
      saved_fingerprint.magic == WAKE_TOKEN_FINGERPRINT_PREF_MAGIC) {
    this->persisted_wake_token_fingerprint_valid_ = true;
    this->persisted_wake_token_fingerprint_ = saved_fingerprint.fingerprint;
  }
  SavedHidSubscriptions saved_subscriptions{};
  if (this->hid_subscription_pref_.load(&saved_subscriptions) &&
      saved_subscriptions.magic == HID_SUBSCRIPTION_PREF_MAGIC) {
    this->keyboard_subscription_observed_ = (saved_subscriptions.flags & 0x01) != 0;
    this->consumer_subscription_observed_ = (saved_subscriptions.flags & 0x02) != 0;
  }
  SavedTargetName saved_target_name{};
  if (this->target_name_pref_.load(&saved_target_name) &&
      saved_target_name.magic == TARGET_NAME_PREF_MAGIC &&
      saved_target_name.length <= sizeof(saved_target_name.name) &&
      (!this->pairing_peer_configured_ ||
       std::memcmp(saved_target_name.address, this->pairing_peer_address_,
                   ESP_BD_ADDR_LEN) == 0)) {
    std::memcpy(this->target_name_address_, saved_target_name.address,
                ESP_BD_ADDR_LEN);
    static constexpr uint8_t EMPTY_ADDRESS[ESP_BD_ADDR_LEN]{};
    if (!this->pairing_peer_configured_ &&
        std::memcmp(saved_target_name.address, EMPTY_ADDRESS,
                    ESP_BD_ADDR_LEN) != 0)
      this->bind_target_address_(saved_target_name.address);
    this->target_device_name_.assign(saved_target_name.name,
                                     saved_target_name.length);
    if (!this->target_device_name_.empty())
      ESP_LOGI(TAG, "Restored target-supplied device name '%s'",
               this->target_device_name_.c_str());
  }
  if (this->keyboard_report_ != nullptr) {
    this->keyboard_report_->on_notify_configuration(
        [this](uint16_t, bool notify, bool indicate) {
          this->keyboard_subscription_observed_ = notify || indicate;
          this->persist_hid_subscription_state_();
        });
  }
  if (this->consumer_report_ != nullptr) {
    this->consumer_report_->on_notify_configuration(
        [this](uint16_t, bool notify, bool indicate) {
          this->consumer_subscription_observed_ = notify || indicate;
          this->persist_hid_subscription_state_();
        });
  }
  // Configure the native companion identity before BLEServer enters RUNNING.
  // The captured vendor advertisement is retained as a separate experiment;
  // it must not contaminate the normal ESP32 REMOTE bond.
  this->restore_pairing_advertisement_();
  ESP_LOGI(TAG, "Initialising native ESP32 REMOTE target emulation");
}

void TargetRemote::loop() {
  if (!this->ble_ready_ && this->ble_ != nullptr && this->ble_->is_active()) {
    this->ble_ready_ = true;
    this->set_advertised_name_(this->remote_name_.c_str());
    // Native undirected advertising supports first pairing and saved-bond
    // reconnect without claiming the original remote's vendor identity.
    this->automatic_pairing_started_ = true;
    this->automatic_pairing_at_ms_ = 0;
    this->startup_observation_pending_ = true;
    this->startup_observation_at_ms_ = millis() + STARTUP_OBSERVATION_GRACE_MS;
  }
  if (this->ble_ready_ && !this->target_name_registration_requested_ &&
      static_cast<int32_t>(millis() - this->target_name_registration_retry_at_ms_) >= 0)
    this->register_target_name_client_();

#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  // BLEServer cannot begin advertising until its GATT services are running.
  // Starting explicitly here also avoids relying on its normal undirected
  // restart path to preserve our prepared directed parameters.
  if (this->directed_pairing_armed_ && !this->directed_pairing_active_ &&
      !this->directed_pairing_start_requested_ && this->server_ != nullptr &&
      this->server_->is_running()) {
    this->directed_pairing_start_requested_ = true;
    this->ble_->advertising_start();
    ESP_LOGI(TAG, "Requested the prepared high-duty directed XGIMI pairing phase");
  }

  if (this->directed_pairing_active_ && !this->connected_ &&
      static_cast<int32_t>(millis() - this->directed_pairing_fallback_at_ms_) >= 0) {
    this->directed_pairing_active_ = false;
    this->directed_pairing_armed_ = false;
    this->directed_pairing_start_requested_ = false;
    this->ble_->advertising_prepare_undirected();
    this->ble_->advertising_start();
    ESP_LOGI(TAG,
             "Captured high-duty directed phase elapsed; starting the general XGIMI pairing advertisement");
  }
#endif

#ifndef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  if (this->directed_pairing_active_ && !this->connected_ &&
      static_cast<int32_t>(millis() - this->directed_pairing_fallback_at_ms_) >= 0) {
    this->directed_pairing_active_ = false;
    this->directed_pairing_armed_ = false;
    this->directed_pairing_stop_pending_ = true;
    const esp_err_t err = esp_ble_gap_stop_advertising();
    if (err == ESP_OK) {
      ESP_LOGI(TAG,
               "Target did not answer the directed reconnect; stopping it before general pairing advertising");
    } else {
      this->directed_pairing_stop_pending_ = false;
      ESP_LOGE(TAG, "Could not stop directed XGIMI advertising: %s",
               esp_err_to_name(err));
    }
  }
#endif

  if (this->fresh_pair_retry_pending_ && !this->connected_ &&
      static_cast<int32_t>(millis() - this->fresh_pair_retry_at_ms_) >= 0) {
    this->fresh_pair_retry_pending_ = false;
    this->fresh_pair_retry_at_ms_ = 0;
    ESP_LOGI(TAG, "Retrying XGIMI pairing after clearing the exact stale target bond");
    this->start_pairing_mode();
  }

  if (this->target_ble_suspended_) {
    // The BLE server restarts advertising when its client disconnects. Keep it
    // off-air while Classic HID pairing owns the radio, matching the learner.
    if (static_cast<int32_t>(millis() - this->next_target_advertising_stop_ms_) >= 0) {
      esp_ble_gap_stop_advertising();
      this->next_target_advertising_stop_ms_ = millis() + 250;
    }
    return;
  }

  if (this->target_ble_resume_pending_ && this->connected_) {
    this->target_ble_resume_pending_ = false;
  } else if (this->target_ble_resume_pending_ &&
             static_cast<int32_t>(millis() - this->target_ble_resume_deadline_ms_) >= 0) {
    this->target_ble_resume_pending_ = false;
    if (!this->connected_)
      this->process_actual_power_state_(false);
  }

  if (this->held_keyboard_active_ &&
      static_cast<int32_t>(millis() - this->held_release_ms_) >= 0) {
    this->release_held_keyboard_();
  }

  if (this->keyboard_tap_active_ &&
      static_cast<int32_t>(millis() - this->keyboard_tap_release_ms_) >= 0) {
    this->release_keyboard_tap_();
  }

  if (this->consumer_tap_active_ &&
      static_cast<int32_t>(millis() - this->consumer_tap_release_ms_) >= 0) {
    this->release_consumer_tap_();
  }

  if (this->actual_off_debounce_pending_ &&
      static_cast<int32_t>(millis() - this->actual_off_debounce_at_ms_) >= 0) {
    this->actual_off_debounce_pending_ = false;
    if (!this->connected_)
      this->process_actual_power_state_(false);
  }

  if (this->startup_observation_pending_ && this->ble_ready_ &&
      static_cast<int32_t>(millis() - this->startup_observation_at_ms_) >= 0) {
    this->startup_observation_pending_ = false;
    if (!this->actual_power_known_) {
      ESP_LOGI(TAG, "Startup observation grace elapsed; target HID link is disconnected");
      this->process_actual_power_state_(false);
    }
  }

  if (this->power_command_ == PowerCommand::POWER_OFF && this->power_command_sent_ &&
      this->power_off_retry_pending_ && this->connected_ &&
      this->authenticated_ && this->is_keyboard_subscribed() && !this->held_keyboard_active_ &&
      static_cast<int32_t>(millis() - this->power_off_retry_at_ms_) >= 0) {
    this->power_off_retry_pending_ = false;
    this->power_off_attempts_++;
    ESP_LOGI(TAG, "Retrying immediate Power Off attempt %u because desired is OFF and actual remains ON",
             static_cast<unsigned>(this->power_off_attempts_));
    this->hold_keyboard(0x7F);
  }

  if (this->power_command_ != PowerCommand::NONE && !this->power_command_sent_ &&
      static_cast<int32_t>(millis() - this->power_command_not_before_ms_) >= 0) {
    if (this->power_command_ == PowerCommand::POWER_ON && !this->connected_ && this->ble_ready_ &&
        this->server_ != nullptr) {
      this->power_command_sent_ = true;
      ESP_LOGI(TAG, "Transmitting queued Power On command");
      this->start_wake_sweep_();
    } else if (this->power_command_ == PowerCommand::POWER_OFF && this->connected_ && this->authenticated_ &&
               this->is_keyboard_subscribed()) {
      this->power_command_sent_ = true;
      this->power_off_attempts_ = 1;
      ESP_LOGI(TAG, "Transmitting immediate Power Off attempt 1");
      this->hold_keyboard(0x7F);
    }
  }

  if (!this->wake_active_ || this->server_ == nullptr)
    return;

  if (this->single_wake_active_) {
    if (static_cast<int32_t>(millis() - this->single_wake_until_ms_) < 0)
      return;

    if (this->single_wake_gap_active_) {
      this->single_wake_gap_active_ = false;
      this->server_->set_manufacturer_data(this->make_wake_packet_(this->single_wake_counter_));
      this->record_last_wake_counter_(this->single_wake_counter_, true);
      this->single_wake_until_ms_ = millis() + this->single_wake_duration_ms_;
      ESP_LOGI(TAG, "Advertising exact wake counter %u (0x%02X) for %u ms after an off-air gap",
               static_cast<unsigned>(this->single_wake_counter_),
               static_cast<unsigned>(this->single_wake_counter_),
               static_cast<unsigned>(this->single_wake_duration_ms_));
      return;
    }

    this->stop_wake_advertising_();
    ESP_LOGI(TAG, "Completed exact-counter wake advertisement");
    return;
  }

  if (static_cast<int32_t>(millis() - this->next_wake_counter_at_ms_) < 0)
    return;

  if (this->wake_advertising_gap_active_) {
    this->wake_advertising_gap_active_ = false;
    this->advertise_next_wake_counter_();
  } else {
    this->begin_wake_advertising_gap_();
  }
}

void TargetRemote::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Profile-driven Bluetooth HID remote:\n"
                "  BLE HID name: %s\n"
                "  Wake advertisement name: %s\n"
                "  Wake token length: %u bytes\n"
                "  Tap duration: %u ms\n"
                "  Immediate power-off hold: %u ms\n"
                "  Power-off retry interval after release: %u ms\n"
                "  Power-on settle after an ON-to-OFF transition: %u ms\n"
                "  Actual-off debounce: %u ms\n"
                "  Power-off retry: once transmitted, continuous until actual becomes OFF\n"
                "  Power-on retry: once transmitted, continuous until HID connects\n"
                "  Wake-counter dwell: %u ms\n"
                "  Off-air gap between wake-counter advertisements: %u ms\n"
                "  Exact-counter advertisement duration: %u ms\n"
                "  Last wake counter: %s\n"
                "  Captured buttons: 19",
                this->remote_name_.c_str(), this->remote_name_.c_str(),
                static_cast<unsigned>(this->wake_token_.size()),
                static_cast<unsigned>(this->tap_duration_ms_),
                static_cast<unsigned>(IMMEDIATE_POWER_OFF_HOLD_MS),
                static_cast<unsigned>(POWER_OFF_RETRY_INTERVAL_MS),
                static_cast<unsigned>(POWER_ON_AFTER_OFF_SETTLE_MS),
                static_cast<unsigned>(ACTUAL_OFF_DEBOUNCE_MS),
                static_cast<unsigned>(this->wake_counter_dwell_ms_),
                static_cast<unsigned>(this->wake_advertisement_gap_ms_),
                static_cast<unsigned>(this->single_wake_duration_ms_),
                this->last_wake_counter_valid_ ? str_sprintf("%u (0x%02X)",
                                                              static_cast<unsigned>(this->last_wake_counter_),
                                                              static_cast<unsigned>(this->last_wake_counter_)).c_str()
                                               : "not yet sent");
}

void TargetRemote::adopt_actual_power_as_desired_() {
  this->desired_power_on_ = this->processed_actual_power_on_;
  this->desired_power_initialised_ = true;
  this->deferred_desired_request_ = false;
  ESP_LOGI(TAG, "Adopted uncommanded actual Power as desired Power: %s", ONOFF(this->desired_power_on_));
}

void TargetRemote::set_desired_power_(bool on) {
  const bool changed = !this->desired_power_initialised_ || this->desired_power_on_ != on;
  this->desired_power_on_ = on;
  this->desired_power_initialised_ = true;

  if (changed) {
    ESP_LOGI(TAG, "Desired Power changed to %s", ONOFF(this->desired_power_on_));
  } else {
    ESP_LOGI(TAG, "Desired Power is already %s", ONOFF(this->desired_power_on_));
  }

  if (!this->actual_power_known_) {
    this->deferred_desired_request_ = true;
    ESP_LOGI(TAG, "Deferring desired Power request until the initial actual state is known");
    return;
  }

  if (this->power_command_ != PowerCommand::NONE && !this->power_command_sent_) {
    if (this->desired_power_on_ == this->processed_actual_power_on_) {
      ESP_LOGI(TAG, "Cancelling unsent Power command because the replacement desired state already matches actual");
      this->clear_power_command_();
      return;
    }

    const PowerCommand replacement = this->desired_power_on_ ? PowerCommand::POWER_ON : PowerCommand::POWER_OFF;
    if (replacement != this->power_command_) {
      ESP_LOGI(TAG, "Replacing unsent Power command with the latest desired state");
      this->queue_power_command_(replacement);
    }
    return;
  }

  if (this->power_command_ != PowerCommand::NONE && this->power_command_sent_) {
    if (this->power_command_ == PowerCommand::POWER_ON && !this->desired_power_on_) {
      ESP_LOGI(TAG, "Cancelling transmitted Power On wake because desired Power changed to OFF");
      if (this->wake_active_)
        this->stop_wake_advertising_();
      this->clear_power_command_();
      this->reconcile_power_state_();
      return;
    }
    ESP_LOGI(TAG, "A transmitted Power command is still awaiting its actual-state acknowledgement; latest desired state retained");
    return;
  }

  this->reconcile_power_state_();
}

void TargetRemote::process_actual_power_state_(bool on) {
  this->startup_observation_pending_ = false;

  if (!this->actual_power_known_) {
    this->actual_power_known_ = true;
    this->processed_actual_power_on_ = on;
    ESP_LOGI(TAG, "Initial actual Power state observed: %s", ONOFF(on));
    if (this->deferred_desired_request_) {
      this->deferred_desired_request_ = false;
      this->reconcile_power_state_();
    } else {
      this->adopt_actual_power_as_desired_();
    }
    return;
  }

  if (this->processed_actual_power_on_ == on)
    return;

  this->processed_actual_power_on_ = on;
  if (on) {
    this->actual_off_since_valid_ = false;
  } else {
    this->actual_off_since_valid_ = true;
    this->actual_off_since_ms_ = millis();
  }
  ESP_LOGI(TAG, "Observed Power changed to %s", ONOFF(on));

  if (this->power_command_ == PowerCommand::NONE) {
    ESP_LOGI(TAG, "Observed Power changed without a pending command; treating it as an external change");
    this->adopt_actual_power_as_desired_();
    return;
  }

  const bool expected_on = this->power_command_ == PowerCommand::POWER_ON;
  if (on == expected_on) {
    ESP_LOGI(TAG, "Observed Power acknowledged the pending %s command",
             expected_on ? "Power On" : "Power Off");
    this->clear_power_command_();
    this->reconcile_power_state_();
    return;
  }

  ESP_LOGW(TAG, "Observed Power changed contrary to the pending command; treating the observation as authoritative");
  this->clear_power_command_();
  this->adopt_actual_power_as_desired_();
}

void TargetRemote::reconcile_power_state_() {
  if (!this->desired_power_initialised_ || !this->actual_power_known_ || this->power_command_ != PowerCommand::NONE)
    return;

  if (this->desired_power_on_ == this->processed_actual_power_on_) {
    ESP_LOGI(TAG, "Desired and actual Power already match (%s)", ONOFF(this->processed_actual_power_on_));
    return;
  }

  this->queue_power_command_(this->desired_power_on_ ? PowerCommand::POWER_ON : PowerCommand::POWER_OFF);
}

void TargetRemote::queue_power_command_(PowerCommand command) {
  const uint32_t now = millis();
  this->power_command_ = command;
  this->power_command_sent_ = false;
  this->power_command_not_before_ms_ = now;
  if (command == PowerCommand::POWER_ON && this->actual_off_since_valid_) {
    const uint32_t elapsed = now - this->actual_off_since_ms_;
    if (elapsed < POWER_ON_AFTER_OFF_SETTLE_MS)
      this->power_command_not_before_ms_ = now + (POWER_ON_AFTER_OFF_SETTLE_MS - elapsed);
  }
  this->power_off_retry_pending_ = false;
  this->power_off_retry_at_ms_ = 0;
  this->power_off_attempts_ = 0;
  ESP_LOGI(TAG, "Queued %s to reconcile desired and actual Power%s",
           command == PowerCommand::POWER_ON ? "Power On" : "Power Off",
           this->power_command_not_before_ms_ == now
               ? ""
               : str_sprintf(" after %u ms post-off settling",
                             static_cast<unsigned>(this->power_command_not_before_ms_ - now)).c_str());
}

void TargetRemote::clear_power_command_() {
  this->power_command_ = PowerCommand::NONE;
  this->power_command_sent_ = false;
  this->power_command_not_before_ms_ = 0;
  this->power_off_retry_pending_ = false;
  this->power_off_retry_at_ms_ = 0;
  this->power_off_attempts_ = 0;
}

void TargetRemote::start_wake_sweep_() {
  if (!this->ble_ready_ || this->server_ == nullptr) {
    ESP_LOGW(TAG, "Cannot start wake-counter sweep before BLE is ready");
    return;
  }
  if (this->connected_) {
    ESP_LOGI(TAG, "Target Power On ignored: HID link is already connected");
    return;
  }
  if (this->wake_active_) {
    ESP_LOGI(TAG, "Target Power On ignored: wake advertising is already in progress");
    return;
  }
  const std::string &wake_name = this->wake_advertised_name_.empty()
                                     ? this->remote_name_
                                     : this->wake_advertised_name_;
  this->set_advertised_name_(wake_name.c_str());
  this->single_wake_active_ = false;
  this->single_wake_gap_active_ = false;
  this->wake_advertising_gap_active_ = false;
  this->wake_active_ = true;
  this->wake_values_sent_ = 0;
  this->wake_cycles_completed_ = 0;
  this->configure_wake_advertising_layout_();
  ESP_LOGI(TAG, "Starting learned %s wake programme after %s with %u ms dwell",
           this->wake_strategy_ == 1 ? "static" : "counter",
           this->last_wake_counter_valid_
               ? str_sprintf("%u (0x%02X)", static_cast<unsigned>(this->last_wake_counter_),
                             static_cast<unsigned>(this->last_wake_counter_)).c_str()
               : "no previous counter",
           static_cast<unsigned>(this->wake_counter_dwell_ms_));
  this->advertise_next_wake_counter_();
}

void TargetRemote::clear_wake_advertising_state_() {
  this->single_wake_active_ = false;
  this->single_wake_gap_active_ = false;
  this->wake_advertising_gap_active_ = false;
  this->wake_active_ = false;
  this->next_wake_counter_at_ms_ = 0;
}

void TargetRemote::stop_wake_advertising_() {
  this->restore_pairing_advertisement_();
  this->set_advertised_name_(this->remote_name_.c_str());
  this->clear_wake_advertising_state_();
}

void TargetRemote::restore_pairing_advertisement_() {
  if (this->server_ == nullptr)
    return;
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  this->set_advertised_name_(this->remote_name_.c_str());
  this->configure_xgimi_advertising_layout_(true);
  if (this->ble_ != nullptr)
    this->ble_->advertising_prepare_undirected();
  if (!this->pairing_manufacturer_data_.empty()) {
    this->server_->set_manufacturer_data(this->pairing_manufacturer_data_);
  } else {
    this->server_->set_manufacturer_data(
         {static_cast<uint8_t>(this->wake_company_id_ & 0xFF),
         static_cast<uint8_t>(this->wake_company_id_ >> 8)});
  }
  // ESP32Remote applies the bundled target profile after this component's setup.
  // Arm the directed phase here so that the final profile application cannot
  // overwrite its advertising parameters with the undirected layout.
  this->prepare_directed_pairing_attempt_();
  ESP_LOGW(TAG, "Diagnostic build prepared the captured XGIMI Back+Home identity");
#else
  if (this->ble_ != nullptr) {
    this->ble_->advertising_configure_layout(
        ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT,
        0x0180, 0, {}, true, 0, 0x0020, 0x0040);
    this->ble_->advertising_prepare_undirected();
  }
  this->server_->set_manufacturer_data({});
#endif
}

void TargetRemote::prepare_directed_pairing_attempt_() {
  if (this->ble_ == nullptr || !this->pairing_peer_configured_)
    return;
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  this->ble_->advertising_prepare_directed(this->pairing_peer_address_,
                                           BLE_ADDR_TYPE_PUBLIC, true);
#else
  this->ble_->advertising_prepare_directed(this->pairing_peer_address_,
                                           BLE_ADDR_TYPE_PUBLIC);
#endif
  this->directed_pairing_armed_ = true;
  this->directed_pairing_active_ = false;
  this->directed_pairing_start_requested_ = false;
  ESP_LOGI(TAG,
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
           "Prepared high-duty directed XGIMI pairing phase to %02X:%02X:%02X:%02X:%02X:%02X",
#else
           "Prepared low-duty directed XGIMI pairing knock to %02X:%02X:%02X:%02X:%02X:%02X before the 10-second settling phase",
#endif
           this->pairing_peer_address_[0], this->pairing_peer_address_[1],
           this->pairing_peer_address_[2], this->pairing_peer_address_[3],
           this->pairing_peer_address_[4], this->pairing_peer_address_[5]);
}

void TargetRemote::configure_xgimi_advertising_layout_(bool pairing) {
  if (this->ble_ == nullptr)
    return;
  // Captured from the original Titan Noir remote in both Back+Home pairing
  // mode and ordinary/wake mode: company 0x000D, FFFF and "BRV1.00". Hosts
  // may present this concatenated with the primary company-0x000D field.
  const std::vector<uint8_t> scan_response_manufacturer =
      {0x0D, 0x00, 0xFF, 0xFF, 0x42, 0x52, 0x56, 0x31, 0x2E, 0x30, 0x30};
  this->ble_->advertising_configure_layout(
      XGIMI_PAIRING_ADV_FLAGS, pairing ? 0 : XGIMI_PRIMARY_KEYBOARD_APPEARANCE,
      XGIMI_SCAN_RESPONSE_REMOTE_APPEARANCE, scan_response_manufacturer,
      false, 0, 0x0020, pairing ? 0x0020 : 0x0040);
}

void TargetRemote::configure_wake_advertising_layout_() {
  if (this->ble_ == nullptr)
    return;

  const bool xgimi_counter_program =
      this->wake_strategy_ == 2 && this->wake_company_id_ == 0x0046 &&
      this->wake_counter_offset_ == 0 && this->wake_counter_width_ == 1 &&
      this->wake_payload_template_.size() == 16;
  if (xgimi_counter_program) {
    // This verified profile needs the captured XGIMI scan-response layout as
    // well as its address-bound rolling manufacturer payload.
    this->configure_xgimi_advertising_layout_(false);
    return;
  }

  // Unknown profiles get a standards-based connectable HID advertisement.
  // Their learned manufacturer payload is applied independently by the
  // server, so no XGIMI vendor data leaks into a generic wake programme.
  this->ble_->advertising_configure_layout(
      ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT,
      this->target_appearance_, 0, {}, true, 0, 0x0020, 0x0040);
  this->ble_->advertising_prepare_undirected();
}

void TargetRemote::start_xgimi_pairing_advertisement_() {
  const std::string &pairing_name = this->wake_advertised_name_.empty()
                                        ? this->remote_name_
                                        : this->wake_advertised_name_;
  this->set_advertised_name_(pairing_name.c_str());
  this->configure_xgimi_advertising_layout_(true);
  this->ble_->advertising_prepare_undirected();
  if (!this->pairing_manufacturer_data_.empty()) {
    this->server_->set_manufacturer_data(this->pairing_manufacturer_data_);
  } else {
    this->server_->set_manufacturer_data(
        {static_cast<uint8_t>(this->wake_company_id_ & 0xFF),
         static_cast<uint8_t>(this->wake_company_id_ >> 8)});
  }
  ESP_LOGI(TAG,
           "Experimental XGIMI Back+Home advertisement uses captured payload as %s but retains the ESP32 address",
           pairing_name.c_str());
}

void TargetRemote::start_native_pairing_advertisement_() {
  this->set_advertised_name_(this->remote_name_.c_str());
  this->restore_pairing_advertisement_();
  ESP_LOGI(TAG,
           "Advertising native ESP32 REMOTE pairing identity from the ESP32 public address");
}

void TargetRemote::start_diagnostic_pairing_advertisement_() {
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  this->start_xgimi_pairing_advertisement_();
#else
  this->start_native_pairing_advertisement_();
#endif
}

void TargetRemote::begin_wake_advertising_gap_() {
  const esp_err_t err = esp_ble_gap_stop_advertising();
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Could not stop wake advertising for the inter-press gap: %s", esp_err_to_name(err));
  }
  this->wake_advertising_gap_active_ = true;
  this->next_wake_counter_at_ms_ = millis() + this->wake_advertisement_gap_ms_;
}

void TargetRemote::advertise_next_wake_counter_() {
  uint32_t counter = this->last_wake_counter_valid_
                         ? this->last_wake_counter_ + this->wake_counter_step_
                         : 0;
  if (this->wake_strategy_ == 1)
    counter = 0;
  else if (this->wake_counter_width_ < 4)
    counter &= (uint32_t{1} << (this->wake_counter_width_ * 8)) - 1;
  this->server_->set_manufacturer_data(this->make_wake_packet_(counter));
  this->record_last_wake_counter_(counter, true);
  this->wake_values_sent_++;
  if ((this->wake_values_sent_ & 0xFFU) == 0) {
    this->wake_cycles_completed_++;
    ESP_LOGI(TAG, "Completed wake-counter sweep cycle %u; HID remains disconnected",
             static_cast<unsigned>(this->wake_cycles_completed_));
  }
  this->next_wake_counter_at_ms_ = millis() + this->wake_counter_dwell_ms_;
}

void TargetRemote::start_wake_counter(uint32_t counter) {
  if (!this->ble_ready_ || this->server_ == nullptr) {
    ESP_LOGW(TAG, "Cannot send an exact wake counter before BLE is ready");
    return;
  }
  if (this->connected_) {
    ESP_LOGI(TAG, "Exact-counter Power On ignored: HID link is already connected");
    return;
  }
  if (this->wake_active_) {
    ESP_LOGI(TAG, "Exact-counter Power On ignored: wake advertising is already in progress");
    return;
  }

  const std::string &wake_name = this->wake_advertised_name_.empty()
                                     ? this->remote_name_
                                     : this->wake_advertised_name_;
  this->set_advertised_name_(wake_name.c_str());
  this->configure_wake_advertising_layout_();
  const esp_err_t err = esp_ble_gap_stop_advertising();
  if (err != ESP_OK)
    ESP_LOGW(TAG, "Could not stop advertising before the exact-counter press: %s", esp_err_to_name(err));
  this->single_wake_counter_ = counter;
  this->single_wake_active_ = true;
  this->single_wake_gap_active_ = true;
  this->wake_advertising_gap_active_ = false;
  this->single_wake_until_ms_ = millis() + 100;
  this->wake_active_ = true;
  ESP_LOGI(TAG, "Starting exact-counter wake press %u (0x%02X) with a %u ms off-air gap",
           static_cast<unsigned>(counter), static_cast<unsigned>(counter), 100U);
}

void TargetRemote::request_power_on() {
  this->set_desired_power_(true);
}

void TargetRemote::request_immediate_power_off() {
  this->set_desired_power_(false);
}

void TargetRemote::start_pairing_mode() {
  if (!this->ble_ready_ || this->server_ == nullptr) {
    ESP_LOGW(TAG, "Cannot start pairing mode before BLE is ready");
    return;
  }
  if (this->wake_active_)
    this->persist_last_wake_counter_();
  this->clear_wake_advertising_state_();
  this->pairing_advertising_restart_pending_ = false;

  // Wait for GAP stop completion before rebuilding the native pairing packet;
  // changing fields while advertising can leave the previous wake packet on air.
  const esp_err_t stop_result = esp_ble_gap_stop_advertising();
  if (stop_result == ESP_OK) {
    this->pairing_advertising_restart_pending_ = true;
    ESP_LOGI(TAG, "Stopping the current BLE advertisement before target pairing");
    return;
  }
  if (stop_result != ESP_ERR_INVALID_STATE)
    ESP_LOGW(TAG, "Could not stop the current BLE advertisement before pairing: %s",
             esp_err_to_name(stop_result));
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
  this->start_diagnostic_pairing_advertisement_();
#else
  this->start_native_pairing_advertisement_();
#endif
}

void TargetRemote::suspend_target_ble_for_classic_pairing() {
  if (!this->ble_ready_)
    return;
  this->target_ble_suspended_ = true;
  this->target_ble_resume_pending_ = false;
  this->actual_off_debounce_pending_ = false;
  this->stop_wake_advertising_();
  esp_ble_gap_stop_advertising();
  this->next_target_advertising_stop_ms_ = millis() + 250;
  if (this->connected_ && this->peer_known_) {
    const esp_err_t result = esp_ble_gap_disconnect(this->peer_address_);
    ESP_LOGI(TAG, "Suspending target BLE link for Classic controller pairing: %s",
             esp_err_to_name(result));
  } else {
    ESP_LOGI(TAG, "Suspending target BLE advertising for Classic controller pairing");
  }
}

void TargetRemote::resume_target_ble_after_classic_pairing() {
  if (!this->target_ble_suspended_)
    return;
  this->target_ble_suspended_ = false;
  this->target_ble_resume_pending_ = true;
  this->target_ble_resume_deadline_ms_ = millis() + 15000;
  this->set_advertised_name_(this->remote_name_.c_str());
  if (this->ble_ != nullptr)
    this->ble_->advertising_start();
  ESP_LOGI(TAG, "Restoring target BLE advertising after Classic controller pairing");
}

void TargetRemote::notify_keyboard_(const uint8_t data[8]) {
  if (this->server_ == nullptr || this->keyboard_report_ == nullptr ||
      this->server_->get_connected_client_count() == 0) {
    ESP_LOGW(TAG, "Keyboard command ignored: target HID link is not connected");
    return;
  }
  ESP_LOGI(TAG, "Sending keyboard HID report %02X%02X%02X%02X%02X%02X%02X%02X (subscribers=%u)", data[0],
           data[1], data[2], data[3], data[4], data[5], data[6], data[7],
           static_cast<unsigned>(this->keyboard_report_->get_notify_client_count()));
  this->keyboard_report_->set_value(std::vector<uint8_t>(data, data + 8));
  this->keyboard_report_->notify();
}

void TargetRemote::notify_consumer_(const uint8_t data[6]) {
  if (this->server_ == nullptr || this->consumer_report_ == nullptr ||
      this->server_->get_connected_client_count() == 0) {
    ESP_LOGW(TAG, "Consumer command ignored: target HID link is not connected");
    return;
  }
  ESP_LOGI(TAG, "Sending consumer HID report %02X%02X%02X%02X%02X%02X (subscribers=%u)", data[0], data[1],
           data[2], data[3], data[4], data[5],
           static_cast<unsigned>(this->consumer_report_->get_notify_client_count()));
  this->consumer_report_->set_value(std::vector<uint8_t>(data, data + 6));
  this->consumer_report_->notify();
}

void TargetRemote::press_keyboard(uint8_t usage) {
  if (this->held_keyboard_active_) {
    ESP_LOGI(TAG, "Keyboard tap 0x%02X ignored while held key 0x%02X is active", usage,
             this->held_keyboard_usage_);
    return;
  }
  uint8_t press[8] = {0x00, 0x00, usage, 0x00, 0x00, 0x00, 0x00, 0x00};
  if (this->keyboard_tap_active_)
    this->release_keyboard_tap_();
  this->notify_keyboard_(press);
  this->keyboard_tap_active_ = true;
  this->keyboard_tap_release_ms_ = millis() + this->tap_duration_ms_;
  ESP_LOGI(TAG, "Holding keyboard tap 0x%02X for %u ms", usage,
           static_cast<unsigned>(this->tap_duration_ms_));
}

void TargetRemote::hold_keyboard(uint8_t usage) {
  if (!this->connected_ || !this->authenticated_ || !this->is_keyboard_subscribed()) {
    ESP_LOGI(TAG, "Held keyboard command ignored: authenticated HID link is not ready");
    return;
  }
  if (this->held_keyboard_active_) {
    ESP_LOGI(TAG, "Held keyboard command 0x%02X ignored while key 0x%02X is active", usage,
             this->held_keyboard_usage_);
    return;
  }
  if (this->keyboard_tap_active_)
    this->release_keyboard_tap_();

  uint8_t press[8] = {0x00, 0x00, usage, 0x00, 0x00, 0x00, 0x00, 0x00};
  this->notify_keyboard_(press);
  this->held_keyboard_usage_ = usage;
  this->held_keyboard_active_ = true;
  this->held_release_ms_ = millis() + IMMEDIATE_POWER_OFF_HOLD_MS;
  ESP_LOGI(TAG, "Holding keyboard usage 0x%02X for %u ms", usage,
           static_cast<unsigned>(IMMEDIATE_POWER_OFF_HOLD_MS));
}

void TargetRemote::release_keyboard_tap_() {
  uint8_t release[8] = {};
  this->notify_keyboard_(release);
  this->keyboard_tap_active_ = false;
}

void TargetRemote::release_held_keyboard_() {
  uint8_t release[8] = {};
  this->notify_keyboard_(release);
  ESP_LOGI(TAG, "Released held keyboard usage 0x%02X", this->held_keyboard_usage_);
  this->held_keyboard_active_ = false;
  this->held_keyboard_usage_ = 0;
  if (this->power_command_ == PowerCommand::POWER_OFF && this->power_command_sent_ &&
      this->processed_actual_power_on_ && this->connected_) {
    this->power_off_retry_pending_ = true;
    this->power_off_retry_at_ms_ = millis() + POWER_OFF_RETRY_INTERVAL_MS;
    ESP_LOGI(TAG, "Actual Power remains ON; next immediate Power Off attempt is due in %u ms",
             static_cast<unsigned>(POWER_OFF_RETRY_INTERVAL_MS));
  }
}

void TargetRemote::press_consumer(uint16_t usage) {
  if (this->held_keyboard_active_) {
    ESP_LOGI(TAG, "Consumer tap 0x%04X ignored while held keyboard key 0x%02X is active", usage,
             this->held_keyboard_usage_);
    return;
  }
  uint8_t press[6] = {static_cast<uint8_t>(usage & 0xFF), static_cast<uint8_t>((usage >> 8) & 0xFF),
                      0x00, 0x00, 0x00, 0x00};
  if (this->consumer_tap_active_)
    this->release_consumer_tap_();
  this->notify_consumer_(press);
  this->consumer_tap_active_ = true;
  this->consumer_tap_release_ms_ = millis() + this->tap_duration_ms_;
  ESP_LOGI(TAG, "Holding consumer tap 0x%04X for %u ms", usage,
           static_cast<unsigned>(this->tap_duration_ms_));
}

void TargetRemote::release_consumer_tap_() {
  uint8_t release[6] = {};
  this->notify_consumer_(release);
  this->consumer_tap_active_ = false;
}

std::vector<uint8_t> TargetRemote::make_wake_packet_(uint32_t counter) const {
  std::vector<uint8_t> packet;
  packet.push_back(static_cast<uint8_t>(this->wake_company_id_ & 0xFF));
  packet.push_back(static_cast<uint8_t>(this->wake_company_id_ >> 8));
  if (this->wake_payload_template_.empty()) {
    packet.push_back(static_cast<uint8_t>(counter));
    packet.insert(packet.end(), this->wake_token_.begin(), this->wake_token_.end());
    return packet;
  }
  packet.insert(packet.end(), this->wake_payload_template_.begin(),
                this->wake_payload_template_.end());
  if (this->wake_strategy_ == 2 && this->wake_counter_width_ > 0 &&
      this->wake_counter_width_ <= 4 &&
      this->wake_counter_offset_ + this->wake_counter_width_ <=
          this->wake_payload_template_.size()) {
    for (uint8_t index = 0; index < this->wake_counter_width_; index++) {
      const uint8_t shift_index = this->wake_counter_little_endian_
                                      ? index
                                      : this->wake_counter_width_ - 1 - index;
      packet[2 + this->wake_counter_offset_ + index] =
          static_cast<uint8_t>(counter >> (shift_index * 8));
    }
  }
  return packet;
}

void TargetRemote::record_last_wake_counter_(uint32_t counter, bool persist) {
  this->last_wake_counter_ = counter;
  this->last_wake_counter_valid_ = true;
  if (persist)
    this->persist_last_wake_counter_();
}

void TargetRemote::persist_last_wake_counter_() {
  if (!this->last_wake_counter_valid_ ||
      (this->persisted_wake_counter_valid_ && this->persisted_wake_counter_ == this->last_wake_counter_))
    return;

  const SavedWakeCounter saved{WAKE_COUNTER_PREF_MAGIC, this->last_wake_counter_};
  if (this->wake_counter_pref_.save(&saved)) {
    this->persisted_wake_counter_valid_ = true;
    this->persisted_wake_counter_ = this->last_wake_counter_;
  } else {
    ESP_LOGW(TAG, "Could not queue last wake counter for persistent storage");
  }
}

void TargetRemote::persist_hid_subscription_state_() {
  const uint8_t flags = (this->keyboard_subscription_observed_ ? 0x01 : 0x00) |
                        (this->consumer_subscription_observed_ ? 0x02 : 0x00);
  const SavedHidSubscriptions saved{HID_SUBSCRIPTION_PREF_MAGIC, flags};
  if (!this->hid_subscription_pref_.save(&saved))
    ESP_LOGW(TAG, "Could not persist target HID subscription state");
}

void TargetRemote::register_target_name_client_() {
  const esp_err_t result = esp_ble_gattc_app_register(TARGET_NAME_GATTC_APP_ID);
  if (result == ESP_OK) {
    this->target_name_registration_requested_ = true;
  } else {
    this->target_name_registration_retry_at_ms_ = millis() + 1000;
    ESP_LOGW(TAG, "Could not register target-name GATT client: %s",
             esp_err_to_name(result));
  }
}

void TargetRemote::begin_target_name_read_() {
  if (!this->connected_ || !this->authenticated_ ||
      !this->target_name_gattc_connected_ ||
      this->target_name_gattc_if_ == ESP_GATT_IF_NONE)
    return;

  this->target_name_service_start_ = 0;
  this->target_name_service_end_ = 0;
  this->target_name_value_handle_ = 0;
  esp_bt_uuid_t service_uuid{};
  service_uuid.len = ESP_UUID_LEN_16;
  service_uuid.uuid.uuid16 = GENERIC_ACCESS_SERVICE_UUID;
  const esp_err_t result = esp_ble_gattc_search_service(
      this->target_name_gattc_if_, this->target_name_conn_id_, &service_uuid);
  if (result != ESP_OK) {
    ESP_LOGD(TAG, "Target does not permit Device Name discovery: %s",
             esp_err_to_name(result));
  }
}

void TargetRemote::use_target_name_(const uint8_t *value, size_t length) {
  if (value == nullptr || length == 0)
    return;
  length = std::min(length, sizeof(SavedTargetName::name));
  while (length > 0 && (value[length - 1] == 0 || value[length - 1] == ' '))
    length--;
  size_t start = 0;
  while (start < length && value[start] == ' ')
    start++;
  if (start == length)
    return;
  for (size_t index = start; index < length; index++) {
    if (value[index] < 0x20 || value[index] == 0x7F)
      return;
  }
  const std::string supplied(reinterpret_cast<const char *>(value + start),
                             length - start);
  if (supplied == this->target_device_name_ &&
      std::memcmp(this->target_name_address_, this->peer_address_,
                  ESP_BD_ADDR_LEN) == 0)
    return;
  this->target_device_name_ = supplied;
  std::memcpy(this->target_name_address_, this->peer_address_, ESP_BD_ADDR_LEN);
  this->persist_target_name_();
  ESP_LOGI(TAG, "Target supplied Device Name '%s'", this->target_device_name_.c_str());
}

void TargetRemote::persist_target_name_() {
  SavedTargetName saved{};
  saved.magic = TARGET_NAME_PREF_MAGIC;
  std::memcpy(saved.address, this->target_name_address_, ESP_BD_ADDR_LEN);
  saved.length = static_cast<uint8_t>(
      std::min(this->target_device_name_.size(), sizeof(saved.name)));
  if (saved.length > 0)
    std::memcpy(saved.name, this->target_device_name_.data(), saved.length);
  if (!this->target_name_pref_.save(&saved))
    ESP_LOGW(TAG, "Could not persist target-supplied device name");
}

void TargetRemote::clear_target_name_() {
  this->target_device_name_.clear();
  std::memset(this->target_name_address_, 0, ESP_BD_ADDR_LEN);
  std::memset(this->pairing_peer_address_, 0, ESP_BD_ADDR_LEN);
  this->pairing_peer_configured_ = false;
  if (this->wake_strategy_ == 2 && this->wake_company_id_ == 0x0046 &&
      this->wake_counter_offset_ == 0 && this->wake_counter_width_ == 1 &&
      this->wake_payload_template_.size() == 16)
    std::fill(this->wake_payload_template_.begin() + 1,
              this->wake_payload_template_.begin() + 7, 0);
  this->persist_target_name_();
}

void TargetRemote::set_advertised_name_(const char *name) {
  const esp_err_t err = esp_ble_gap_set_device_name(name);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Could not set BLE device name to %s: %s", name, esp_err_to_name(err));
  }
}

bool TargetRemote::matches_peer_(const esp_bd_addr_t address) const {
  return this->peer_known_ && memcmp(address, this->peer_address_, sizeof(esp_bd_addr_t)) == 0;
}

bool TargetRemote::peer_is_bonded_(const esp_bd_addr_t address) const {
  const int count = esp_ble_get_bond_device_num();
  if (count <= 0)
    return false;
  std::vector<esp_ble_bond_dev_t> devices(count);
  int actual = count;
  if (esp_ble_get_bond_device_list(&actual, devices.data()) != ESP_OK)
    return false;
  for (int index = 0; index < actual; index++) {
    if (memcmp(devices[index].bd_addr, address, sizeof(esp_bd_addr_t)) == 0)
      return true;
  }
  return false;
}

void TargetRemote::invalidate_hid_subscription_proof_() {
  // CCCDs survive an ordinary reconnect to the same bond, but a fresh key
  // exchange creates a new security relationship. Values observed under the
  // previous keys no longer prove that this client subscribed on the new bond.
  if (this->peer_known_) {
    if (this->keyboard_report_ != nullptr)
      this->keyboard_report_->set_notify_for_client(this->peer_conn_id_, false);
    if (this->consumer_report_ != nullptr)
      this->consumer_report_->set_notify_for_client(this->peer_conn_id_, false);
  }
  this->keyboard_subscription_observed_ = false;
  this->consumer_subscription_observed_ = false;
  this->persist_hid_subscription_state_();
  ESP_LOGI(TAG, "Fresh target bond invalidated saved HID subscriptions; waiting for real CCCD writes");
}

void TargetRemote::restore_bonded_hid_subscriptions_() {
  if (this->keyboard_report_ == nullptr || this->consumer_report_ == nullptr)
    return;

  // CCCDs are persistent for bonded clients. Restore only values that were
  // previously observed in real writes and saved; a bond alone proves nothing.
  this->keyboard_report_->set_notify_for_client(this->peer_conn_id_,
                                                 this->keyboard_subscription_observed_);
  this->consumer_report_->set_notify_for_client(this->peer_conn_id_,
                                                 this->consumer_subscription_observed_);
  ESP_LOGI(TAG, "Restored authenticated bonded HID subscriptions for client %u",
           this->peer_conn_id_);
}

void TargetRemote::clear_bonds() {
  this->clear_target_name_();
  const int count = esp_ble_get_bond_device_num();
  if (count <= 0) {
    ESP_LOGI(TAG, "No Bluetooth bonds to clear");
    return;
  }

  std::vector<esp_ble_bond_dev_t> devices(count);
  int actual = count;
  if (esp_ble_get_bond_device_list(&actual, devices.data()) != ESP_OK) {
    ESP_LOGW(TAG, "Could not read Bluetooth bond list");
    return;
  }

  for (int i = 0; i < actual; i++)
    esp_ble_remove_bond_device(devices[i].bd_addr);

  this->authenticated_ = false;
  this->keyboard_subscription_observed_ = false;
  this->consumer_subscription_observed_ = false;
  this->persist_hid_subscription_state_();
  ESP_LOGI(TAG, "Cleared %d Bluetooth bond(s)", actual);
  this->start_pairing_mode();
}

void TargetRemote::gattc_event_handler(esp_gattc_cb_event_t event,
                                      esp_gatt_if_t gattc_if,
                                      esp_ble_gattc_cb_param_t *param) {
  if (event == ESP_GATTC_REG_EVT &&
      param->reg.app_id == TARGET_NAME_GATTC_APP_ID) {
    if (param->reg.status == ESP_GATT_OK) {
      this->target_name_gattc_if_ = gattc_if;
      ESP_LOGD(TAG, "Target-name GATT client registered");
    } else {
      this->target_name_registration_requested_ = false;
      this->target_name_registration_retry_at_ms_ = millis() + 1000;
      ESP_LOGW(TAG, "Target-name GATT client registration failed: %u",
               static_cast<unsigned>(param->reg.status));
    }
    return;
  }
  if (gattc_if != this->target_name_gattc_if_)
    return;

  switch (event) {
    case ESP_GATTC_CONNECT_EVT:
      if (!this->target_ble_suspended_) {
        this->target_name_gattc_connected_ = true;
        this->target_name_conn_id_ = param->connect.conn_id;
        this->begin_target_name_read_();
      }
      break;
    case ESP_GATTC_SEARCH_RES_EVT:
      if (param->search_res.conn_id == this->target_name_conn_id_ &&
          param->search_res.srvc_id.uuid.len == ESP_UUID_LEN_16 &&
          param->search_res.srvc_id.uuid.uuid.uuid16 ==
              GENERIC_ACCESS_SERVICE_UUID) {
        this->target_name_service_start_ = param->search_res.start_handle;
        this->target_name_service_end_ = param->search_res.end_handle;
      }
      break;
    case ESP_GATTC_SEARCH_CMPL_EVT:
      if (param->search_cmpl.conn_id != this->target_name_conn_id_ ||
          param->search_cmpl.status != ESP_GATT_OK ||
          this->target_name_service_start_ == 0 ||
          this->target_name_service_end_ == 0)
        break;
      {
        esp_bt_uuid_t name_uuid{};
        name_uuid.len = ESP_UUID_LEN_16;
        name_uuid.uuid.uuid16 = DEVICE_NAME_CHARACTERISTIC_UUID;
        esp_gattc_char_elem_t result{};
        uint16_t count = 1;
        const esp_gatt_status_t status = esp_ble_gattc_get_char_by_uuid(
            gattc_if, this->target_name_conn_id_,
            this->target_name_service_start_, this->target_name_service_end_,
            name_uuid, &result, &count);
        if (status != ESP_GATT_OK || count == 0)
          break;
        this->target_name_value_handle_ = result.char_handle;
        const esp_err_t read_result = esp_ble_gattc_read_char(
            gattc_if, this->target_name_conn_id_, result.char_handle,
            ESP_GATT_AUTH_REQ_NONE);
        if (read_result != ESP_OK) {
          ESP_LOGD(TAG, "Target Device Name is not readable: %s",
                   esp_err_to_name(read_result));
        }
      }
      break;
    case ESP_GATTC_READ_CHAR_EVT:
      if (param->read.conn_id == this->target_name_conn_id_ &&
          param->read.handle == this->target_name_value_handle_ &&
          param->read.status == ESP_GATT_OK)
        this->use_target_name_(param->read.value, param->read.value_len);
      break;
    case ESP_GATTC_DISCONNECT_EVT:
      this->target_name_gattc_connected_ = false;
      this->target_name_conn_id_ = 0;
      this->target_name_service_start_ = 0;
      this->target_name_service_end_ = 0;
      this->target_name_value_handle_ = 0;
      break;
    default:
      break;
  }
}

void TargetRemote::gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                                      esp_ble_gatts_cb_param_t *param) {
  switch (event) {
    case ESP_GATTS_CONNECT_EVT: {
      if (this->target_ble_suspended_) {
        ESP_LOGI(TAG, "Rejecting target BLE reconnect while Classic controller pairing is active");
        esp_ble_gap_disconnect(param->connect.remote_bda);
        esp_ble_gap_stop_advertising();
        break;
      }
      memcpy(this->peer_address_, param->connect.remote_bda, sizeof(esp_bd_addr_t));
      if (!this->pairing_peer_configured_)
        this->bind_target_address_(param->connect.remote_bda);
      if (std::memcmp(this->target_name_address_, param->connect.remote_bda,
                      ESP_BD_ADDR_LEN) != 0) {
        this->target_device_name_.clear();
        std::memcpy(this->target_name_address_, param->connect.remote_bda,
                    ESP_BD_ADDR_LEN);
        this->persist_target_name_();
      }
      this->set_advertised_name_(this->remote_name_.c_str());
      this->peer_conn_id_ = param->connect.conn_id;
      this->peer_known_ = true;
      this->peer_was_bonded_on_connect_ = this->peer_is_bonded_(param->connect.remote_bda);
      this->fresh_key_exchange_observed_ = false;
      this->connected_ = true;
      if (this->directed_pairing_armed_ || this->directed_pairing_active_) {
        this->directed_pairing_armed_ = false;
        this->directed_pairing_active_ = false;
        this->directed_pairing_stop_pending_ = false;
        this->ble_->advertising_prepare_undirected();
      ESP_LOGI(TAG, "Target answered the directed reconnect");
      }
      this->authenticated_ = false;
      this->actual_off_debounce_pending_ = false;
      this->startup_observation_pending_ = false;
      if (this->wake_active_) {
        this->persist_last_wake_counter_();
        this->stop_wake_advertising_();
      ESP_LOGI(TAG, "Stopped wake-counter advertising because the target connected after %u values and %u full cycles",
                 static_cast<unsigned>(this->wake_values_sent_),
                 static_cast<unsigned>(this->wake_cycles_completed_));
      }
      ESP_LOGI(TAG, "Target HID client connected; requesting bonded encryption");
      const esp_err_t err = esp_ble_set_encryption(this->peer_address_, ESP_BLE_SEC_ENCRYPT);
      if (err != ESP_OK)
        ESP_LOGW(TAG, "Could not request BLE encryption: %s", esp_err_to_name(err));
      this->process_actual_power_state_(true);
      break;
    }
    case ESP_GATTS_DISCONNECT_EVT:
      if (this->matches_peer_(param->disconnect.remote_bda)) {
        if (this->keyboard_report_ != nullptr)
          this->keyboard_report_->set_notify_for_client(param->disconnect.conn_id, false);
        if (this->consumer_report_ != nullptr)
          this->consumer_report_->set_notify_for_client(param->disconnect.conn_id, false);
        this->connected_ = false;
        this->authenticated_ = false;
        this->peer_known_ = false;
        this->peer_was_bonded_on_connect_ = false;
        this->fresh_key_exchange_observed_ = false;
        this->held_keyboard_active_ = false;
        this->held_keyboard_usage_ = 0;
        this->keyboard_tap_active_ = false;
        this->consumer_tap_active_ = false;
        if (this->target_ble_suspended_) {
          this->actual_off_debounce_pending_ = false;
          esp_ble_gap_stop_advertising();
          ESP_LOGI(TAG, "Target BLE client disconnected for Classic controller pairing; preserving observed Power");
        } else {
          this->actual_off_debounce_pending_ = true;
          this->actual_off_debounce_at_ms_ = millis() + ACTUAL_OFF_DEBOUNCE_MS;
          ESP_LOGI(TAG, "Target HID client disconnected; debouncing actual Power off for %u ms",
                   static_cast<unsigned>(ACTUAL_OFF_DEBOUNCE_MS));
        }
      }
      break;
    default:
      break;
  }
}

void TargetRemote::gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  switch (event) {
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
      if (this->directed_pairing_armed_) {
        if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
          ESP_LOGE(TAG, "Directed target advertising failed to start (ESP-IDF status %u)",
                   static_cast<unsigned>(param->adv_start_cmpl.status));
          break;
        }
        this->directed_pairing_active_ = true;
        this->directed_pairing_start_requested_ = true;
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
        this->directed_pairing_fallback_at_ms_ =
            millis() + DIAGNOSTIC_HIGH_DUTY_FALLBACK_MS;
        ESP_LOGI(TAG, "High-duty directed XGIMI pairing phase started (controller-limited to 1.28 seconds)");
#else
        this->directed_pairing_fallback_at_ms_ = millis() + DIRECTED_PAIRING_FALLBACK_MS;
        ESP_LOGI(TAG, "Low-duty directed target reconnect started (10-second bounded phase)");
#endif
      }
      break;
    case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
      if (this->pairing_advertising_restart_pending_) {
        this->pairing_advertising_restart_pending_ = false;
        if (param->adv_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
          ESP_LOGE(TAG, "BLE advertisement stop before target pairing failed (status %u)",
                   static_cast<unsigned>(param->adv_stop_cmpl.status));
          break;
        }
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
        this->start_diagnostic_pairing_advertisement_();
#else
        this->start_native_pairing_advertisement_();
#endif
        break;
      }
      if (this->directed_pairing_stop_pending_) {
        this->directed_pairing_stop_pending_ = false;
        if (param->adv_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
          ESP_LOGE(TAG, "Directed target advertising stop failed (status %u)",
                   static_cast<unsigned>(param->adv_stop_cmpl.status));
          break;
        }
        this->ble_->advertising_prepare_undirected();
        this->ble_->advertising_start();
        ESP_LOGI(TAG,
                 "Directed target advertising stopped; starting the general pairing advertisement");
        break;
      }
#ifdef ESP32_REMOTE_DIAGNOSTIC_XGIMI_PAIRING
      if (this->directed_pairing_active_) {
        this->directed_pairing_active_ = false;
        this->directed_pairing_armed_ = false;
        this->directed_pairing_start_requested_ = false;
        this->ble_->advertising_prepare_undirected();
        this->ble_->advertising_start();
        ESP_LOGI(TAG,
                 "High-duty directed XGIMI phase completed; starting the captured general pairing advertisement");
      }
#endif
      break;
    case ESP_GAP_BLE_KEY_EVT:
      if (this->matches_peer_(param->ble_security.ble_key.bd_addr)) {
        if (!this->fresh_key_exchange_observed_)
          this->invalidate_hid_subscription_proof_();
        this->fresh_key_exchange_observed_ = true;
        ESP_LOGI(TAG, "Target exchanged fresh BLE pairing keys (type %u)",
                 static_cast<unsigned>(param->ble_security.ble_key.key_type));
      }
      break;
    case ESP_GAP_BLE_SEC_REQ_EVT:
      ESP_LOGI(TAG, "Accepting BLE security request");
      esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
      break;
    case ESP_GAP_BLE_AUTH_CMPL_EVT:
      if (this->matches_peer_(param->ble_security.auth_cmpl.bd_addr)) {
        this->authenticated_ = param->ble_security.auth_cmpl.success;
        if (this->authenticated_) {
          if (this->peer_was_bonded_on_connect_ &&
              !this->fresh_key_exchange_observed_)
            this->restore_bonded_hid_subscriptions_();
          else if (this->fresh_key_exchange_observed_)
            ESP_LOGI(TAG, "Fresh target bond authenticated; waiting for real HID subscription writes");
          ESP_LOGI(TAG, "Target BLE bond authenticated successfully");
          this->begin_target_name_read_();
        } else {
          ESP_LOGW(TAG, "Target BLE authentication failed, reason 0x%02X",
                   param->ble_security.auth_cmpl.fail_reason);
          // HCI 0x06 is PIN or Key Missing. When this exact peer is still in
          // the ESP32 bond table, the target has forgotten its half of the
          // bond and rejected our old LTK. Remove only that peer, disconnect,
          // then advertise the fresh-pairing gesture again.
          if (param->ble_security.auth_cmpl.fail_reason ==
                  ESP_HCI_ERR_PIN_OR_KEY_MISSING &&
              this->peer_is_bonded_(param->ble_security.auth_cmpl.bd_addr)) {
            const esp_err_t remove_result = esp_ble_remove_bond_device(
                param->ble_security.auth_cmpl.bd_addr);
            if (remove_result == ESP_OK) {
              this->keyboard_subscription_observed_ = false;
              this->consumer_subscription_observed_ = false;
              this->persist_hid_subscription_state_();
              this->fresh_pair_retry_pending_ = true;
              this->fresh_pair_retry_at_ms_ = millis() + 500;
              ESP_LOGW(TAG, "Target rejected its saved key; cleared only that stale ESP32 bond");
              esp_ble_gap_disconnect(param->ble_security.auth_cmpl.bd_addr);
            } else {
              ESP_LOGW(TAG, "Could not clear the stale target bond: %s",
                       esp_err_to_name(remove_result));
            }
          }
        }
      }
      break;
    default:
      break;
  }
}

}  // namespace esphome::target_remote
