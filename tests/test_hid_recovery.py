import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class HidRecoveryTests(unittest.TestCase):
    def test_registration_callback_completes_hid_initialisation(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        method = function(source, 'void ESP32Remote::gattc_event_handler(')
        shared = (ROOT / 'components/esp32_ble/esp32_remote_hid_client.h').read_text()
        shared = shared.replace('#pragma once', '').replace('#include <esp_gattc_api.h>', '')
        harness = r'''
#include <cassert>
using esp_gattc_cb_event_t=int;
using esp_gatt_if_t=int;
constexpr int ESP_GATTC_REG_EVT=0,ESP_GATT_IF_NONE=255,ESP_GATT_OK=0;
struct esp_ble_gattc_cb_param_t {struct {int app_id=0,status=0;} reg;};
''' + shared + r'''
namespace esp32_remote_hid_client=esphome::esp32_remote_hid_client;
bool registration_delivered=false;
int target_events=0,host_events=0;
void esp_hidh_gattc_event_handler(int,int,esp_ble_gattc_cb_param_t*){
 registration_delivered=true;host_events++;
}
namespace target_remote {struct TargetRemote {
 void gattc_event_handler(int,int,esp_ble_gattc_cb_param_t*){target_events++;}
};}
struct ESP32Remote:target_remote::TargetRemote {
 bool learner_mode_=false,hidh_initialised_=false,hidh_initialising_=false;
 int hidh_gattc_if_=ESP_GATT_IF_NONE;
 void gattc_event_handler(int,int,esp_ble_gattc_cb_param_t*);
};
''' + method + r'''
int main(){
 ESP32Remote r;esp_ble_gattc_cb_param_t event;
 r.hidh_initialising_=true;
 event.reg.app_id=42;
 r.gattc_event_handler(ESP_GATTC_REG_EVT,7,&event);
 assert(host_events==0 && "Unrelated registration reached the HID semaphore");
 event.reg.app_id=0;
 r.gattc_event_handler(0,1,&event);
 assert(registration_delivered && target_events==2 && host_events==1);
 r.hidh_initialising_=false;r.hidh_initialised_=true;
 r.gattc_event_handler(1,1,&event);assert(host_events==2 && target_events==3);
 r.gattc_event_handler(1,7,&event);
 assert(host_events==2 && target_events==4 && "Unrelated read reached the HID client");
 r.gattc_event_handler(1,ESP_GATT_IF_NONE,&event);
 assert(host_events==3 && target_events==5);
 r.learner_mode_=true;r.gattc_event_handler(0,0,&event);
 assert(host_events==3 && target_events==5);
 r.learner_mode_=false;r.hidh_initialised_=false;
 r.gattc_event_handler(0,0,&event);assert(host_events==3 && target_events==6);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'callback.cpp';exe=Path(tmp)/'callback';src.write_text(harness)
            result=subprocess.run(['c++','-std=c++17',str(src),'-o',str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
