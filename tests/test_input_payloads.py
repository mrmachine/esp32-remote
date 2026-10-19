import subprocess
import tempfile
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class InputPayloadTests(unittest.TestCase):
    def test_dispatch_ignores_only_descriptor_undeclared_padding(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        helper_path = ROOT / 'components/esp32_ble/esp32_remote_input.h'
        helper = function(source, 'bool ESP32Remote::input_data_matches_(')
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_LOGD(...)
using ReportType=int;
constexpr int KEYBOARD=1,CONSUMER=2,RAW=3;
uint32_t millis(){return 100;}
struct InputBinding {std::string action,variant;int report_type;uint8_t report_id;std::vector<uint8_t> first_data,alternate_data,release_data;std::string target_action;};
struct ESP32Remote {
 std::vector<InputBinding> input_bindings_;
 std::vector<uint8_t> input_first_data_,input_last_data_,classic_input_descriptor_;
 int input_report_type_=CONSUMER;uint8_t input_report_id_=3;
 uint32_t input_started_ms_=0;bool input_active_=true;
 std::mutex input_mutex_;std::string pending_input_action_;
 bool input_data_matches_(uint8_t,const std::vector<uint8_t>&,const std::vector<uint8_t>&) const;
 void enqueue_input_action_(const std::string& action){pending_input_action_=action;}
 void dispatch_input_release_();
};
'''
        harness = '#include "' + str(helper_path) + '"\n' + harness
        harness += function(source, 'static const char *canonical_input_action(') + '\n' + helper + '\n' + function(source, 'void ESP32Remote::dispatch_input_release_(')
        harness += r'''
int main(){
 using esphome::esp32_remote_input::report_size;
 assert(report_size({},3)==0);
 assert(report_size({0x85},3)==0);
 assert(report_size({0xb4},3)==0);
 // Padding bits count; Output and Feature fields do not.
 assert(report_size({0x85,1,0x75,1,0x95,3,0x81,0,0x95,5,0x81,1,0x91,0,0xb1,0},1)==1);
 // Global Push/Pop restores the selected report and its field dimensions.
 assert(report_size({0x85,1,0x75,8,0x95,2,0xa4,0x85,3,0x95,4,0x81,0,0xb4,0x81,0},1)==2);
 assert(report_size({0x85,1,0x75,8,0x95,2,0xa4,0x85,3,0x95,4,0x81,0,0xb4,0x81,0},3)==4);
 assert(report_size({0x85,3,0x75,32,0x96,0xff,0xff,0x81,0},3)==0);
 ESP32Remote remote;
 // Two 16-bit Consumer selectors, with four extra captured padding bytes.
 remote.classic_input_descriptor_={0x05,0x0c,0x09,0x01,0xa1,0x01,0x85,0x03,0x75,0x10,0x95,0x02,0x81,0x60,0xc0};
 InputBinding power={"power_on","short",CONSUMER,3,{0xb2,0,0,0,0x76,0x48,0x7e,0x1f},{},{},"@power_on"};
 remote.input_bindings_.push_back(power);
 remote.input_first_data_={0xb2,0,0,0,0x76,0x48,0x7e,0x3f};
 remote.input_last_data_=remote.input_first_data_;
 remote.dispatch_input_release_();
 assert(remote.pending_input_action_=="@power_on" && "Undeclared padding prevented Power On");
 remote.pending_input_action_.clear();remote.input_bindings_[0].action="power_off";
 remote.input_bindings_[0].target_action="@power_off";remote.input_bindings_[0].first_data[0]=0xb7;
 remote.input_first_data_={0xb7,0,0,0,0x76,0x48,0x7e,0x3f};remote.input_last_data_=remote.input_first_data_;
 remote.dispatch_input_release_();assert(remote.pending_input_action_=="@power_off");
 // A declared selector byte must still match.
 remote.pending_input_action_.clear();remote.input_first_data_={0xb2,0,0,0,0x76,0x48,0x7e,0x3f};
 remote.dispatch_input_release_();assert(remote.pending_input_action_.empty());
 // If all eight bytes are declared, differences in the last byte matter.
 remote.classic_input_descriptor_[11]=4;
 assert(!remote.input_data_matches_(3,{0xb7,0,0,0,0,0,0,1},{0xb7,0,0,0,0,0,0,2}));
 remote.classic_input_descriptor_.clear();
 assert(!remote.input_data_matches_(3,{0xb7,0,0,0,0,0,0,1},{0xb7,0,0,0,0,0,0,2}));
}
'''
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp) / 'input.cpp'
            exe = Path(temp) / 'input'
            cpp.write_text(harness)
            build = subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
