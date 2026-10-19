#include "esp32_remote_web.h"
#include "bridge_ui.h"
#include "esphome/components/esp32_ble/esp32_remote_pairing.h"

#include "esphome/components/esp32_ble/esp32_remote_mode.h"
#include "esphome/components/network/util.h"
#include "esphome/core/log.h"

#include <esp_random.h>
#include <esp_system.h>
#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace esphome::esp32_remote_web {

static const char *const TAG = "esp32_remote.web";

static void url_decode(char *value) {
  char *read = value;
  char *write = value;
  while (*read != '\0') {
    if (*read == '+') {
      *write++ = ' ';
      read++;
    } else if (*read == '%' && std::isxdigit(static_cast<unsigned char>(read[1])) &&
               std::isxdigit(static_cast<unsigned char>(read[2]))) {
      char hex[3] = {read[1], read[2], '\0'};
      *write++ = static_cast<char>(std::strtoul(hex, nullptr, 16));
      read += 3;
    } else {
      *write++ = *read++;
    }
  }
  *write = '\0';
}

static std::string json_escape(const std::string &value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (const unsigned char character : value) {
    if (character == '"' || character == '\\') {
      out.push_back('\\');
      out.push_back(static_cast<char>(character));
    } else if (character == '\n') {
      out += "\\n";
    } else if (character >= 0x20) {
      out.push_back(static_cast<char>(character));
    }
  }
  return out;
}

static std::string hex_bytes(const std::vector<uint8_t> &data) {
  static constexpr char digits[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(data.size() * 2);
  for (const uint8_t value : data) {
    out.push_back(digits[value >> 4]);
    out.push_back(digits[value & 0x0F]);
  }
  return out;
}

static std::string editable_command_id(const std::string &target_action) {
  if (target_action == "@power_on" || target_action == "@power_off")
    return target_action.substr(1);
  if (target_action.size() > 6 &&
      target_action.compare(target_action.size() - 6, 6, ":short") == 0)
    return target_action.substr(0, target_action.size() - 6);
  if (target_action.size() > 5 &&
      target_action.compare(target_action.size() - 5, 5, ":long") == 0)
    return target_action.substr(0, target_action.size() - 5) + "_long";
  return target_action;
}

float ESP32RemoteWeb::get_setup_priority() const { return setup_priority::AFTER_BLUETOOTH; }

void ESP32RemoteWeb::setup() {
  this->bridge_mode_ = esp32_remote_mode::load() == esp32_remote_mode::FirmwareMode::BRIDGE;
  if (!this->bridge_mode_)
    return;
  if (this->confirmation_button_pin_ != nullptr)
    this->confirmation_button_pin_->setup();
  char token[33];
  std::snprintf(token, sizeof(token), "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32,
                esp_random(), esp_random(), esp_random(), esp_random());
  this->csrf_token_ = token;
}

void ESP32RemoteWeb::loop() {
  const uint32_t restart_at = this->restart_at_ms_.load();
  if (restart_at != 0 && static_cast<int32_t>(millis() - restart_at) >= 0)
    esp_restart();
  if (!this->bridge_mode_)
    return;
  const bool pressed = this->confirmation_button_pin_ != nullptr &&
                       this->confirmation_button_pin_->digital_read();
  if (pressed && !this->front_button_pressed_ && this->remote_ != nullptr)
    this->remote_->confirm_pending_operation();
  this->front_button_pressed_ = pressed;
  if (this->http_server_ == nullptr && network::is_connected() &&
      static_cast<int32_t>(millis() - this->next_http_attempt_ms_) >= 0)
    this->start_http_server_();
}

void ESP32RemoteWeb::dump_config() {
  ESP_LOGCONFIG(TAG,
                "ESP32 REMOTE bridge web UI:\n"
                "  Mode: %s\n"
                "  Address: http://<device-ip>:%u/\n"
                "  Authentication: disabled",
                this->bridge_mode_ ? "bridge" : "learner (dormant)", this->http_port_);
}

void ESP32RemoteWeb::start_http_server_() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = this->http_port_;
  config.max_uri_handlers = 5;
  config.stack_size = 5632;
  const esp_err_t result = httpd_start(&this->http_server_, &config);
  if (result != ESP_OK) {
    ESP_LOGE(TAG, "Could not start bridge web UI on port %u: %s", this->http_port_,
             esp_err_to_name(result));
    this->next_http_attempt_ms_ = millis() + 10000;
    return;
  }
  httpd_uri_t root{.uri = "/", .method = HTTP_GET, .handler = &ESP32RemoteWeb::root_handler_, .user_ctx = this};
  httpd_uri_t state{.uri = "/api/state", .method = HTTP_GET, .handler = &ESP32RemoteWeb::state_handler_, .user_ctx = this};
  httpd_uri_t configuration{.uri = "/api/configuration", .method = HTTP_GET, .handler = &ESP32RemoteWeb::configuration_handler_, .user_ctx = this};
  httpd_uri_t remote{.uri = "/api/remote", .method = HTTP_POST, .handler = &ESP32RemoteWeb::remote_handler_, .user_ctx = this};
  httpd_uri_t profiles{.uri = "/api/profiles", .method = HTTP_POST, .handler = &ESP32RemoteWeb::profiles_handler_, .user_ctx = this};
  httpd_register_uri_handler(this->http_server_, &root);
  httpd_register_uri_handler(this->http_server_, &state);
  httpd_register_uri_handler(this->http_server_, &configuration);
  httpd_register_uri_handler(this->http_server_, &remote);
  httpd_register_uri_handler(this->http_server_, &profiles);
  ESP_LOGI(TAG, "Bridge web UI listening on port %u", this->http_port_);
}

esp_err_t ESP32RemoteWeb::root_handler_(httpd_req_t *req) {
  return static_cast<ESP32RemoteWeb *>(req->user_ctx)->handle_root_(req);
}
esp_err_t ESP32RemoteWeb::state_handler_(httpd_req_t *req) {
  return static_cast<ESP32RemoteWeb *>(req->user_ctx)->handle_state_(req);
}
esp_err_t ESP32RemoteWeb::configuration_handler_(httpd_req_t *req) {
  return static_cast<ESP32RemoteWeb *>(req->user_ctx)->handle_configuration_(req);
}
esp_err_t ESP32RemoteWeb::remote_handler_(httpd_req_t *req) {
  return static_cast<ESP32RemoteWeb *>(req->user_ctx)->handle_remote_(req);
}
esp_err_t ESP32RemoteWeb::profiles_handler_(httpd_req_t *req) {
  return static_cast<ESP32RemoteWeb *>(req->user_ctx)->handle_profiles_(req);
}

esp_err_t ESP32RemoteWeb::handle_root_(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(BRIDGE_UI_GZIP),
                         BRIDGE_UI_GZIP_SIZE);
}

esp_err_t ESP32RemoteWeb::handle_state_(httpd_req_t *req) {
  char query[32]{};
  char value[8]{};
  const bool include_actions =
      httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
      httpd_query_key_value(query, "actions", value, sizeof(value)) == ESP_OK &&
      std::atoi(value) != 0;
  const size_t length = this->state_json_(include_actions);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, this->state_json_buffer_, length);
}

esp_err_t ESP32RemoteWeb::handle_configuration_(httpd_req_t *req) {
  if (this->remote_ == nullptr)
    return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Configuration unavailable");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t result = ESP_OK;
  const auto send = [&](const std::string &chunk) {
    if (result == ESP_OK)
      result = httpd_resp_send_chunk(req, chunk.data(), chunk.size());
  };
  const std::string controller_name = this->remote_->classic_input_name();
  std::string chunk =
      "{\"schema_version\":1,\"kind\":\"capture\",\"id\":\"installed-universal-remote\","
      "\"name\":\"" + json_escape(controller_name) +
      "\",\"capture_role\":\"control\",\"private\":true,\"transport\":\"classic_hid\","
      "\"mapping_target\":{\"id\":\"" + json_escape(this->remote_->profile_id()) +
      "\",\"name\":\"" + json_escape(this->remote_->profile_name()) + "\",\"actions\":[";
  send(chunk);
  std::vector<std::string> commands;
  for (const auto &action : this->remote_->action_programs()) {
    const std::string command = editable_command_id(action.id);
    if (command == "power" || command == "power_on" || command == "power_off" ||
        std::find(commands.begin(), commands.end(), command) != commands.end())
      continue;
    commands.push_back(command);
  }
  for (size_t index = 0; index < commands.size(); index++)
    send(std::string(index ? ",\"" : "\"") + json_escape(commands[index]) + "\"");
  send("]},\"action_order\":[");
  for (size_t index = 0; index < commands.size(); index++)
    send(std::string(index ? ",\"" : "\"") + json_escape(commands[index]) + "\"");
  chunk = "],\"identity\":{\"name\":\"" + json_escape(controller_name) +
          "\",\"captured_name\":\"" + json_escape(controller_name) +
          "\"},\"hid\":{\"name\":\"" + json_escape(controller_name) +
          "\",\"descriptor\":\"" + hex_bytes(this->remote_->classic_input_descriptor()) +
          "\"},\"trials\":[";
  send(chunk);
  const auto &bindings = this->remote_->input_bindings();
  for (size_t index = 0; index < bindings.size(); index++) {
    const auto &binding = bindings[index];
    const char *type = binding.report_type == esp32_remote::KEYBOARD
                           ? "keyboard"
                           : (binding.report_type == esp32_remote::CONSUMER ? "consumer" : "raw");
    const std::string label = editable_command_id(binding.target_action);
    const std::string target_action = binding.target_action.rfind("@", 0) == 0
                                          ? binding.target_action
                                          : label + ":short";
    chunk = std::string(index ? ",{" : "{") + "\"label\":\"" + json_escape(label) +
            "\",\"variant\":\"" + json_escape(binding.variant) +
            "\",\"target_action\":\"" + json_escape(target_action) +
            "\",\"duration_ms\":100,\"events\":[{\"at_ms\":0,\"report_type\":\"" + type +
            "\",\"report_id\":" + std::to_string(binding.report_id) +
            ",\"data\":\"" + hex_bytes(binding.first_data) + "\",\"inferred\":false}";
    if (!binding.alternate_data.empty())
      chunk += ",{\"at_ms\":50,\"report_type\":\"" + std::string(type) +
               "\",\"report_id\":" + std::to_string(binding.report_id) +
               ",\"data\":\"" + hex_bytes(binding.alternate_data) + "\",\"inferred\":false}";
    if (!binding.release_data.empty())
      chunk += ",{\"at_ms\":100,\"report_type\":\"" + std::string(type) +
               "\",\"report_id\":" + std::to_string(binding.report_id) +
               ",\"data\":\"" + hex_bytes(binding.release_data) + "\",\"inferred\":false}";
    chunk += "]}";
    send(chunk);
  }
  send("]}");
  if (result == ESP_OK)
    result = httpd_resp_send_chunk(req, nullptr, 0);
  return result;
}

bool ESP32RemoteWeb::csrf_valid_(httpd_req_t *req) const {
  char token[64]{};
  return httpd_req_get_hdr_value_str(req, "X-CSRF-Token", token, sizeof(token)) == ESP_OK &&
         this->csrf_token_ == token;
}

bool ESP32RemoteWeb::rate_limit_ok_() {
  const uint32_t now = millis();
  if (this->last_mutation_ms_ != 0 && now - this->last_mutation_ms_ < 75)
    return false;
  this->last_mutation_ms_ = now;
  return true;
}

esp_err_t ESP32RemoteWeb::handle_remote_(httpd_req_t *req) {
  if (!this->csrf_valid_(req))
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid CSRF token");
  if (!this->rate_limit_ok_()) {
    httpd_resp_set_status(req, "429 Too Many Requests");
    return httpd_resp_send(req, "ESP32 REMOTE is busy. Wait a moment, then try again.",
                           HTTPD_RESP_USE_STRLEN);
  }
  if (this->remote_ == nullptr || req->content_len <= 0 || req->content_len > 255)
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                               "The web remote is not ready.");
  char body[256]{};
  if (httpd_req_recv(req, body, req->content_len) <= 0)
    return ESP_FAIL;
  char value[96]{};
  bool ok = false;
  if (httpd_query_key_value(body, "action", value, sizeof(value)) == ESP_OK) {
    url_decode(value);
    ok = this->remote_->play_action(value, "web");
  } else if (httpd_query_key_value(body, "power", value, sizeof(value)) == ESP_OK) {
    if (std::strcmp(value, "on") == 0) {
      this->remote_->request_power_on();
      ok = true;
    } else if (std::strcmp(value, "off") == 0) {
      this->remote_->request_immediate_power_off();
      ok = true;
    } else if (std::strcmp(value, "toggle") == 0 && this->remote_->actual_power_known()) {
      if (this->remote_->actual_power_state())
        this->remote_->request_immediate_power_off();
      else
        this->remote_->request_power_on();
      ok = true;
    }
  } else if (httpd_query_key_value(body, "sensitive", value, sizeof(value)) == ESP_OK) {
    if (std::strcmp(value, "pairing") == 0)
      ok = this->remote_->request_pairing_confirmation();
    else if (std::strcmp(value, "delete_bonds") == 0)
      ok = this->remote_->request_bond_deletion_confirmation();
  } else if (httpd_query_key_value(body, "controller", value, sizeof(value)) == ESP_OK) {
    if (std::strcmp(value, "pair") == 0)
      ok = this->remote_->request_classic_input_pairing();
    else if (std::strcmp(value, "unpair") == 0)
      ok = this->remote_->request_controller_bond_deletion_confirmation();
  } else if (httpd_query_key_value(body, "mode", value, sizeof(value)) == ESP_OK &&
             std::strcmp(value, "learner") == 0) {
    ESP_LOGI(TAG, "Configure requested through the web mode action");
    ok = std::strcmp(this->remote_->pending_operation_name(), "none") == 0 &&
         esp32_remote_mode::save(esp32_remote_mode::FirmwareMode::LEARNER);
    if (ok)
      this->restart_at_ms_ = millis() + 800;
  }
  if (!ok) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_send(req, "That action is not available right now.",
                           HTTPD_RESP_USE_STRLEN);
  }
  return this->handle_state_(req);
}

esp_err_t ESP32RemoteWeb::handle_profiles_(httpd_req_t *req) {
  if (!this->csrf_valid_(req))
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid CSRF token");
  if (!this->rate_limit_ok_()) {
    httpd_resp_set_status(req, "429 Too Many Requests");
    return httpd_resp_send(req, "ESP32 REMOTE is busy. Wait a moment, then try again.",
                           HTTPD_RESP_USE_STRLEN);
  }
  if (this->remote_ == nullptr || req->content_len < 16 || req->content_len > 24576)
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                               "Remote bundle must be between 16 bytes and 24 KiB");
  std::vector<uint8_t> body(static_cast<size_t>(req->content_len));
  size_t received = 0;
  while (received < body.size()) {
    const int result = httpd_req_recv(req, reinterpret_cast<char *>(body.data() + received),
                                      body.size() - received);
    if (result <= 0)
      return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                 "Could not read remote bundle");
    received += static_cast<size_t>(result);
  }
  std::string error;
  if (!this->remote_->install_runtime_config(body.data(), body.size(), error)) {
    httpd_resp_set_status(req, "422 Unprocessable Content");
    return httpd_resp_send(req, error.c_str(), error.size());
  }
  return this->handle_state_(req);
}

size_t ESP32RemoteWeb::state_json_(bool include_actions) {
  size_t length = 0;
  const auto append = [&](const char *format, auto... values) {
    if (length >= sizeof(this->state_json_buffer_) - 1)
      return;
    const int written = std::snprintf(this->state_json_buffer_ + length,
                                      sizeof(this->state_json_buffer_) - length,
                                      format, values...);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(this->state_json_buffer_) - length) {
      length = sizeof(this->state_json_buffer_);
      return;
    }
    length += static_cast<size_t>(written);
  };
  append("{\"mode\":\"bridge\",\"csrf\":\"%s\"", this->csrf_token_.c_str());
  if (this->remote_ != nullptr) {
    const char *actual_power = !this->remote_->actual_power_known()
                                   ? "unknown"
                                   : (this->remote_->actual_power_state() ? "on" : "off");
    const char *desired_power = !this->remote_->desired_power_known()
                                    ? "unknown"
                                    : (this->remote_->desired_power_state() ? "on" : "off");
    const std::string controller_error = json_escape(this->remote_->classic_input_error());
    const std::string controller_code = json_escape(this->remote_->classic_input_pairing_code());
    const std::string target_name = json_escape(this->remote_->target_device_name());
    const std::string target_address = json_escape(this->remote_->target_peer_address());
    const std::string controller_address = json_escape(this->remote_->classic_input_address());
    append(",\"remote\":{\"id\":\"%s\",\"name\":\"%s\",\"original_remote_name\":\"%s\",\"desired_power\":\"%s\",\"actual_power\":\"%s\","
           "\"wake\":{\"active\":%s,\"strategy\":\"%s\",\"last_counter\":%u,\"values_sent\":%u,"
           "\"cycles_completed\":%u,\"dwell_ms\":%u,\"gap_ms\":%u},"
           "\"target_paired\":%s,\"target_connected\":%s,\"target_authenticated\":%s,\"target_hid_ready\":%s,"
           "\"target_name\":\"%s\",\"target_address\":\"%s\",\"target_transport\":\"ble_hid\","
           "\"target_keyboard_ready\":%s,\"target_consumer_ready\":%s,"
           "\"pending\":\"%s\",\"pending_seconds\":%u,"
           "\"uploaded_config\":%s,\"controller\":{\"name\":\"%s\",\"address\":\"%s\",\"transport\":\"classic_hid\",\"connected\":%s,"
           "\"connecting\":%s,\"searching\":%s,\"known\":%s,\"pairing_code\":\"%s\",\"error\":\"%s\"},"
           "\"last_action\":{\"id\":\"%s\",\"source\":\"%s\",\"sequence\":%u},\"actions\":[",
           this->remote_->profile_id().c_str(), json_escape(this->remote_->profile_name()).c_str(),
           json_escape(this->remote_->original_remote_name()).c_str(), desired_power, actual_power,
           this->remote_->is_waking() ? "true" : "false",
           this->remote_->wake_strategy() == 2 ? "counter" : "static",
           static_cast<unsigned>(this->remote_->last_wake_counter()),
           static_cast<unsigned>(this->remote_->wake_values_sent()),
           static_cast<unsigned>(this->remote_->wake_cycles_completed()),
           static_cast<unsigned>(this->remote_->wake_counter_dwell_ms()),
           static_cast<unsigned>(this->remote_->wake_advertisement_gap_ms()),
           this->remote_->has_target_pairing() ? "true" : "false",
           this->remote_->is_connected() ? "true" : "false",
           this->remote_->is_authenticated() ? "true" : "false",
           this->remote_->is_hid_ready() ? "true" : "false",
           target_name.c_str(), target_address.c_str(),
           this->remote_->is_keyboard_subscribed() ? "true" : "false",
           this->remote_->is_consumer_subscribed() ? "true" : "false",
           this->remote_->pending_operation_name(),
           static_cast<unsigned>(this->remote_->pending_seconds_remaining()),
           this->remote_->has_uploaded_config() ? "true" : "false",
           json_escape(this->remote_->classic_input_name()).c_str(),
           controller_address.c_str(),
           this->remote_->classic_input_connected() ? "true" : "false",
           this->remote_->classic_input_connecting() ? "true" : "false",
           this->remote_->classic_input_discovering() ? "true" : "false",
           this->remote_->classic_input_known() ? "true" : "false", controller_code.c_str(),
           controller_error.c_str(), json_escape(this->remote_->last_action_id()).c_str(),
           json_escape(this->remote_->last_action_source()).c_str(),
           static_cast<unsigned>(this->remote_->last_action_sequence()));
    if (include_actions) {
      const auto actions = this->remote_->action_ids();
      const auto names = this->remote_->action_names();
      for (size_t index = 0; index < actions.size(); index++)
        append("%s{\"id\":\"%s\",\"name\":\"%s\"}", index == 0 ? "" : ",",
               json_escape(actions[index]).c_str(), json_escape(names[index]).c_str());
    }
    const esp32_remote_pairing::Peer target{this->remote_->has_target_pairing(),
        this->remote_->is_connected(), this->remote_->target_device_name(),
        this->remote_->target_peer_address(), "ble_hid"};
    const esp32_remote_pairing::Peer universal{this->remote_->classic_input_known(),
        this->remote_->classic_input_connected(), this->remote_->classic_input_name(),
        this->remote_->classic_input_address(), "classic_hid"};
    auto operation = esp32_remote_pairing::input_operation("universal_remote", universal,
        this->remote_->classic_input_connecting(), false,
        this->remote_->classic_input_discovering(), this->remote_->classic_input_error());
    const std::string pending = this->remote_->pending_operation_name();
    if (pending == "pairing")
      operation = {"target_device", "pairing", ""};
    else if (pending == "bond deletion")
      operation = {"target_device", "unpairing", ""};
    else if (pending == "universal-remote unpair")
      operation = {"universal_remote", "unpairing", ""};
    const auto pairing = esp32_remote_pairing::json(target, universal, operation, json_escape);
    append("],%s}", pairing.c_str());
  } else {
    append(",\"remote\":null");
  }
  append("}");
  if (length >= sizeof(this->state_json_buffer_)) {
    static constexpr char error[] = "{\"error\":\"Runtime state exceeds response budget\"}";
    std::memcpy(this->state_json_buffer_, error, sizeof(error));
    return sizeof(error) - 1;
  }
  return length;
}

}  // namespace esphome::esp32_remote_web
