import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class HidReconnectErrorTests(unittest.TestCase):
    def test_late_bonded_failure_does_not_request_pairing(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        signature = 'void ESP32Remote::handle_classic_input_open_failure_('
        method = function(source, signature)
        harness = r'''
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <string>
#define ESP_LOGI(...)
#define ESP_LOGW(...)
constexpr int ESP_ERR_NO_MEM=2,ESP_OK=0,MALLOC_CAP_8BIT=0;
uint32_t millis(){return 100;}
const char* classic_hidh_status_name(int){return "GENERAL_ERROR";}
const char* esp_err_to_name(int){return "ESP_FAIL";}
unsigned heap_caps_get_free_size(int){return 50000;}
unsigned heap_caps_get_largest_free_block(int){return 30000;}
struct esp_hidh_dev_t {int status=6;} device;
void esp_hidh_dev_lock(esp_hidh_dev_t*){}
void esp_hidh_dev_unlock(esp_hidh_dev_t*){}
struct esp_hidh_event_data_t {struct {int status=-1;esp_hidh_dev_t* dev=&device;} open;};
struct ESP32Remote {
 esp_hidh_dev_t* classic_input_device_=&device;
 bool classic_input_discovery_requested_=false,exclusive_controller_pairing_=false;
 bool classic_input_bda_known_=true,classic_input_descriptor_seeded_=true,bonded=true;
 uint8_t classic_input_bda_[6]{};
 std::mutex classic_input_status_mutex_;
 std::string classic_input_error_="Previous transient error",classic_input_pairing_code_;
 bool classic_input_address_is_bonded_(const uint8_t*) const{return bonded;}
 void handle_classic_input_open_failure_(esp_hidh_event_data_t*);
};
''' + method + r'''
int main(){
 ESP32Remote r;esp_hidh_event_data_t failure;
 // A late failed incoming connection must not invalidate a saved bond.
 r.handle_classic_input_open_failure_(&failure);
 assert(r.classic_input_error_.empty() && "Late reconnect failure requested re-pairing");
 // Real pairing failures must remain visible.
 r.exclusive_controller_pairing_=true;r.handle_classic_input_open_failure_(&failure);
 assert(r.classic_input_error_.find("pairing mode")!=std::string::npos);
 // A missing bond must not silently claim automatic recovery is available.
 r.exclusive_controller_pairing_=false;r.bonded=false;r.handle_classic_input_open_failure_(&failure);
 assert(!r.classic_input_error_.empty());
}
'''
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp) / 'errors.cpp'
            exe = Path(temp) / 'errors'
            cpp.write_text(harness)
            build = subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
