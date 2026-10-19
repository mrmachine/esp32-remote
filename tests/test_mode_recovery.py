import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class ModeRecoveryTests(unittest.TestCase):
    def test_mode_restart_confirms_the_running_update(self):
        source=(ROOT/'components/esp32_ble/esp32_remote_mode.h').read_text()
        save=function(source,'inline bool save(FirmwareMode mode)')
        harness=r'''
#include <cstdint>
#include <cassert>
#define ESP_LOGI(...)
#define ESP_LOGW(...)
using esp_err_t=int;
using nvs_handle_t=int;
using esp_ota_img_states_t=int;
struct esp_partition_t {} partition;
constexpr int ESP_OK=0,NVS_READWRITE=1,ESP_OTA_IMG_PENDING_VERIFY=1,ESP_OTA_IMG_VALID=2;
constexpr const char* NVS_NAMESPACE="esp32_remote";
int state=ESP_OTA_IMG_PENDING_VERIFY,mark_result=0,marks=0,writes=0;
const esp_partition_t* esp_ota_get_running_partition(){return &partition;}
int esp_ota_get_state_partition(const esp_partition_t*,int* p){*p=state;return ESP_OK;}
int esp_ota_mark_app_valid_cancel_rollback(){marks++;return mark_result;}
int nvs_open(const char*,int,int* h){*h=1;return ESP_OK;}
int nvs_set_u8(int,const char*,uint8_t){writes++;return ESP_OK;}
int nvs_commit(int){return ESP_OK;}
void nvs_close(int){}
enum class FirmwareMode:uint8_t {BRIDGE,LEARNER};
'''+save+r'''
int main(){
 assert(save(FirmwareMode::LEARNER));assert(marks==1 && writes==1);
 state=ESP_OTA_IMG_VALID;assert(save(FirmwareMode::BRIDGE));assert(marks==1 && writes==2);
 state=ESP_OTA_IMG_PENDING_VERIFY;mark_result=1;
 assert(!save(FirmwareMode::LEARNER));assert(marks==2 && writes==2);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'mode.cpp';exe=Path(tmp)/'mode';src.write_text(harness)
            result=subprocess.run(['c++','-std=c++17',str(src),'-o',str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)

    def test_configure_is_one_boot_with_an_installed_runtime(self):
        source = (ROOT / 'components/esp32_ble/esp32_remote_mode.h').read_text()
        helpers = '\n'.join(function(source, signature) for signature in (
            'inline bool has_saved_runtime_bundle_(',
            'inline bool disarm_configure_boot_(',
        ))
        boot = function(source, 'inline FirmwareMode load_for_boot_(')
        cached = function(source, 'inline FirmwareMode load(')
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstring>
#define ESP_LOGI(...)
#define ESP_LOGW(...)
using nvs_handle_t=int;
using esp_err_t=int;
constexpr int ESP_OK=0,ESP_ERR_NVS_NOT_FOUND=1,NVS_READONLY=0,NVS_READWRITE=1;
constexpr const char* NVS_NAMESPACE="esp32_remote";
enum class FirmwareMode:uint8_t {BRIDGE,LEARNER};
int stored_mode=1,read_error=0,write_error=0,writes=0;
size_t current_size=2527,legacy_size=0;
int nvs_open(const char* name,int,int* h){*h=std::strcmp(name,"esp32rc")==0?2:1;return ESP_OK;}
int nvs_get_u8(int,const char*,uint8_t* v){if(read_error)return read_error;*v=stored_mode;return ESP_OK;}
int nvs_get_blob(int h,const char*,void*,size_t* n){*n=h==1?current_size:legacy_size;return *n?ESP_OK:ESP_ERR_NVS_NOT_FOUND;}
int nvs_set_u8(int,const char*,uint8_t v){writes++;if(write_error)return write_error;stored_mode=v;return ESP_OK;}
int nvs_commit(int){return ESP_OK;}
void nvs_close(int){}
''' + helpers + boot + cached + r'''
int main(){
 // An explicit Configure request applies to this boot, then returns to Web
 // Remote after a reset, even when that reset interrupts configuration.
 assert(load_for_boot_()==FirmwareMode::LEARNER);
 assert(stored_mode==0 && writes==1 && "Configure request remained sticky across reboots");
 assert(load_for_boot_()==FirmwareMode::BRIDGE);
 // Missing, unreadable and invalid mode values must not hide an installed
 // runtime behind Configure. Legacy installed bundles get the same recovery.
 read_error=ESP_ERR_NVS_NOT_FOUND;assert(load_for_boot_()==FirmwareMode::BRIDGE);
 read_error=7;assert(load_for_boot_()==FirmwareMode::BRIDGE);
 read_error=0;stored_mode=23;assert(load_for_boot_()==FirmwareMode::BRIDGE);
 current_size=0;legacy_size=2527;read_error=1;assert(load_for_boot_()==FirmwareMode::BRIDGE);
 // First-time setup remains Configure, including a malformed bundle size.
 legacy_size=0;assert(load_for_boot_()==FirmwareMode::LEARNER);
 current_size=3;assert(load_for_boot_()==FirmwareMode::LEARNER);
 current_size=24577;assert(load_for_boot_()==FirmwareMode::LEARNER);
 // Refuse a sticky Configure session if the normal boot cannot be persisted.
 current_size=2527;read_error=0;stored_mode=1;write_error=7;
 assert(load_for_boot_()==FirmwareMode::BRIDGE);write_error=0;
 // Every component must see the same mode in one boot, even though its
 // one-shot request has already been consumed in NVS.
 stored_mode=1;assert(load()==FirmwareMode::LEARNER);assert(stored_mode==0);
 assert(load()==FirmwareMode::LEARNER);assert(load()==FirmwareMode::LEARNER);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'mode-boot.cpp'
            exe = Path(tmp) / 'mode-boot'
            src.write_text(harness)
            result = subprocess.run(['c++', '-std=c++17', str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
