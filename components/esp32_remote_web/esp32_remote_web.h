#pragma once

#include "esphome/components/esp32_remote/esp32_remote.h"
#include "esphome/core/component.h"
#include "esphome/core/gpio.h"

#include <esp_http_server.h>
#include <atomic>
#include <string>

namespace esphome::esp32_remote_web {

class ESP32RemoteWeb final : public Component {
 public:
  void set_remote(esp32_remote::ESP32Remote *remote) { this->remote_ = remote; }
  void set_http_port(uint16_t port) { this->http_port_ = port; }
  void set_confirmation_button_pin(GPIOPin *pin) { this->confirmation_button_pin_ = pin; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override;

 protected:
  void start_http_server_();
  esp_err_t handle_root_(httpd_req_t *req);
  esp_err_t handle_state_(httpd_req_t *req);
  esp_err_t handle_configuration_(httpd_req_t *req);
  esp_err_t handle_remote_(httpd_req_t *req);
  esp_err_t handle_profiles_(httpd_req_t *req);
  static esp_err_t root_handler_(httpd_req_t *req);
  static esp_err_t state_handler_(httpd_req_t *req);
  static esp_err_t configuration_handler_(httpd_req_t *req);
  static esp_err_t remote_handler_(httpd_req_t *req);
  static esp_err_t profiles_handler_(httpd_req_t *req);
  bool csrf_valid_(httpd_req_t *req) const;
  bool rate_limit_ok_();
  size_t state_json_(bool include_actions = false);

  esp32_remote::ESP32Remote *remote_{nullptr};
  GPIOPin *confirmation_button_pin_{nullptr};
  uint16_t http_port_{80};
  httpd_handle_t http_server_{nullptr};
  uint32_t next_http_attempt_ms_{0};
  uint32_t last_mutation_ms_{0};
  bool front_button_pressed_{false};
  bool bridge_mode_{false};
  std::atomic<uint32_t> restart_at_ms_{0};
  std::string csrf_token_{};
  char state_json_buffer_[4096]{};
};

}  // namespace esphome::esp32_remote_web
