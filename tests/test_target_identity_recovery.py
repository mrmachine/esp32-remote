import re
import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class TargetIdentityRecoveryTests(unittest.TestCase):
    def test_configure_checks_the_saved_target_bond(self):
        source=(ROOT/'components/esp32_remote_config/esp32_remote_config.cpp').read_text()
        refresh=function(source,'void ESP32RemoteConfig::refresh_target_device_bond_state_()')
        header=(ROOT/'components/esp32_remote_config/esp32_remote_config.h').read_text()
        pending=re.search(r'std::atomic<bool> target_device_bond_refresh_pending_\{(?:true|false)\};',header).group(0)
        tick=function(source,'if (this->target_device_bond_refresh_pending_')
        harness=r'''
#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdint>
#include <cassert>
#define ESP_BD_ADDR_LEN 6
#define ESP_OK 0
struct esp_ble_bond_dev_t {uint8_t bd_addr[6];};
const uint8_t target[6]={1,2,3,4,5,6};
bool has_identity=true,has_bond=true;
namespace esp32_remote_identity {
bool load_target_address(uint8_t* p){if(!has_identity)return false;std::memcpy(p,target,6);return true;}
}
int esp_ble_get_bond_device_num(){return has_bond?1:0;}
int esp_ble_get_bond_device_list(int*,esp_ble_bond_dev_t* p){std::memcpy(p[0].bd_addr,target,6);return ESP_OK;}
namespace esp32_ble_tracker {enum class ScannerState {IDLE};}
struct Ble {bool is_active(){return true;}} ble;
struct Tracker {esp32_ble_tracker::ScannerState get_scanner_state(){return esp32_ble_tracker::ScannerState::IDLE;}} tracker;
struct ESP32RemoteConfig {
 Ble* ble_=&ble;Tracker* tracker_=&tracker;
''' + pending + r'''
 void tick();
 bool target_device_address_configured_=false,target_device_bonded_=false;
 uint8_t target_device_address_[6]{};
 void refresh_target_device_bond_state_();
};
'''+refresh+'\nvoid ESP32RemoteConfig::tick(){'+tick+'}'+r'''
int main(){
 ESP32RemoteConfig saved;saved.tick();
 assert(saved.target_device_address_configured_ && saved.target_device_bonded_);
 has_bond=false;saved.refresh_target_device_bond_state_();assert(!saved.target_device_bonded_);
 has_identity=false;ESP32RemoteConfig empty;empty.refresh_target_device_bond_state_();
 assert(!empty.target_device_address_configured_ && !empty.target_device_bonded_);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'identity.cpp';exe=Path(tmp)/'identity';src.write_text(harness)
            result=subprocess.run(['c++','-std=c++17',str(src),'-o',str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
