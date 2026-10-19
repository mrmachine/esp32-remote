import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class InputOrderTests(unittest.TestCase):
    def test_record_then_shortcut_survive_one_callback_burst(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        handoff = function(source, 'void ESP32Remote::enqueue_input_action_(') + '\n' + function(source, 'std::string ESP32Remote::take_input_action_(')
        harness = r'''
#include <array>
#include <cassert>
#include <cstdint>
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
 std::vector<uint8_t> input_first_data_,input_last_data_;
 int input_report_type_=CONSUMER;uint8_t input_report_id_=3;
 uint32_t input_started_ms_=0;bool input_active_=true;
 std::mutex input_mutex_;
 std::array<std::string,8> pending_input_actions_{};
 size_t pending_input_head_=0,pending_input_count_=0;
 bool input_data_matches_(uint8_t,const std::vector<uint8_t>& a,const std::vector<uint8_t>& b) const{return a==b;}
 void dispatch_input_release_();
 void enqueue_input_action_(const std::string&);
 std::string take_input_action_();
};
''' + function(source, 'static const char *canonical_input_action(') + '\n' + handoff + '\n' + function(source, 'void ESP32Remote::dispatch_input_release_(') + r'''
int main(){
 ESP32Remote remote;
 remote.input_bindings_={
  {"power_on","short",CONSUMER,3,{0xb2,0,0,0},{},{},"@power_on"},
  {"shortcut_3","short",KEYBOARD,1,{2,0,4,0,0,0,0,0},{},{},"shortcut_3:short"}
 };
 // Both HID releases arrive before the main loop next drains the handoff.
 remote.input_first_data_={0xb2,0,0,0};remote.input_last_data_=remote.input_first_data_;
 remote.dispatch_input_release_();
 remote.input_report_type_=KEYBOARD;remote.input_report_id_=1;
 remote.input_first_data_={2,0,4,0,0,0,0,0};remote.input_last_data_=remote.input_first_data_;
 remote.dispatch_input_release_();
 assert(remote.take_input_action_()=="@power_on" && "Shortcut overwrote the pending Power On command");
 assert(remote.take_input_action_()=="shortcut_3:short");
 assert(remote.take_input_action_().empty());
 // Bound a burst and retain older commands when a later report overflows.
 for(int round=0;round<3;round++){
  for(int i=0;i<8;i++)remote.enqueue_input_action_(std::to_string(i));
  remote.enqueue_input_action_("overflow");
  for(int i=0;i<8;i++)assert(remote.take_input_action_()==std::to_string(i));
  assert(remote.take_input_action_().empty());
 }
}
'''
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp) / 'order.cpp'
            exe = Path(temp) / 'order'
            cpp.write_text(harness)
            build = subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
