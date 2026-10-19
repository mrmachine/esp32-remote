import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class StorageRecoveryTests(unittest.TestCase):
    def test_reset_clears_legacy_configuration_too(self):
        source = (ROOT / 'components/esp32_remote_config/esp32_remote_config.cpp').read_text()
        reset = function(source, 'bool ESP32RemoteConfig::reset_configuration_()')
        self.assertIn('{CONTROLLER_NVS_NAMESPACE, "esp32rc"}', reset)
        self.assertIn('nvs_open(name, NVS_READWRITE', reset)
        self.assertIn('nvs_erase_key(handle, "runtime_cfg")', reset)
        self.assertIn('esp32_remote_mode::save(esp32_remote_mode::FirmwareMode::LEARNER)', reset)

    def test_legacy_runtime_migrates_without_overwriting_current_config(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        loader = function(source, 'void ESP32Remote::load_runtime_config_()')
        harness = r'''
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <cstring>
#include <cassert>
using nvs_handle_t = std::string;
using esp_err_t = int;
constexpr int ESP_OK=0, ESP_ERR_NVS_NOT_FOUND=1, NVS_READONLY=0, NVS_READWRITE=1;
#define ESP_LOGE(...)
#define ESP_LOGW(...)
#define ESP_LOGI(...)
std::map<std::string,std::vector<uint8_t>> store;
int nvs_open(const char* ns, int mode, nvs_handle_t* h) {
 *h=ns;return store.count(ns)||mode==NVS_READWRITE?ESP_OK:ESP_ERR_NVS_NOT_FOUND;
}
int nvs_get_blob(nvs_handle_t h,const char*,void* out,size_t* n) {
 if(!store.count(h))return ESP_ERR_NVS_NOT_FOUND;
 *n=store[h].size();if(out)std::memcpy(out,store[h].data(),*n);return ESP_OK;
}
int nvs_erase_key(nvs_handle_t h,const char*){store.erase(h);return ESP_OK;}
int nvs_commit(nvs_handle_t){return ESP_OK;}
void nvs_close(nvs_handle_t){}
const char* esp_err_to_name(int){return "error";}
struct ESP32Remote {
 std::vector<uint8_t> loaded;
 bool reject=false;
 void load_runtime_config_();
 bool apply_runtime_config_(const uint8_t* p,size_t n,std::string&,bool persist){
  if(reject)return false;
  loaded.assign(p,p+n);if(persist)store["esp32_remote"]=loaded;return true;
 }
};
''' + loader + r'''
int main(){
 std::vector<uint8_t> legacy(32,4),modern(32,5);
 store={{"esp32rc",legacy}};
 ESP32Remote first;first.load_runtime_config_();
 assert(first.loaded==legacy && store["esp32_remote"]==legacy);
 assert(!store.count("esp32rc"));
 store={{"esp32rc",legacy},{"esp32_remote",modern}};
 ESP32Remote second;second.load_runtime_config_();assert(second.loaded==modern);
 store={{"esp32rc",legacy}};
 ESP32Remote failed;failed.reject=true;failed.load_runtime_config_();
 assert(store.count("esp32rc") && !store.count("esp32_remote"));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'storage.cpp'; exe = Path(tmp) / 'storage'
            src.write_text(harness)
            result = subprocess.run(['c++','-std=c++17',str(src),'-o',str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            result = subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
