import subprocess
import tempfile
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


def queue_harness(source):
    methods = '\n'.join(function(source, signature) for signature in (
        'ActionProgram *ESP32Remote::find_action_(',
        'bool ESP32Remote::play_action(',
        'bool ESP32Remote::start_action_(',
        'void ESP32Remote::request_power_on(',
        'void ESP32Remote::request_immediate_power_off(',
        'void ESP32Remote::start_power_on_command_queue_(',
        'void ESP32Remote::clear_power_on_command_queue_(',
        'void ESP32Remote::service_power_on_command_queue_(',
    ))
    target_source = (ROOT / 'components/target_remote/target_remote.cpp').read_text()
    power_request = function(target_source, 'void TargetRemote::set_desired_power_(').replace(
        'void TargetRemote::set_desired_power_', 'void set_desired_power_')
    return r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#define ESP_LOGI(...)
#define ESP_LOGW(...)
uint32_t now_ms=0;
uint32_t millis(){return now_ms;}
struct ActionEvent {};
struct ActionProgram {std::string id;std::vector<ActionEvent> events{{}};uint32_t replay_duration_ms=100;};
struct QueuedAction {std::string action_id,source;};
namespace target_remote {
struct TargetRemote {
 bool desired_known=false,desired=false,actual_known=true,actual=false;
 bool desired_power_known()const{return desired_known;}
 bool desired_power_state()const{return desired;}
 bool actual_power_known()const{return actual_known;}
 bool actual_power_state()const{return actual;}
 enum class PowerCommand {NONE,POWER_ON,POWER_OFF};
 PowerCommand power_command_=PowerCommand::NONE;
 bool power_command_sent_=false,wake_active_=false,deferred_desired_request_=false;
 bool &desired_power_initialised_=desired_known,&desired_power_on_=desired;
 bool &actual_power_known_=actual_known,&processed_actual_power_on_=actual;
 void clear_power_command_(){power_command_=PowerCommand::NONE;power_command_sent_=false;}
 void queue_power_command_(PowerCommand command){power_command_=command;power_command_sent_=false;}
 void reconcile_power_state_(){if(power_command_==PowerCommand::NONE && actual_known && desired!=actual)
   queue_power_command_(desired?PowerCommand::POWER_ON:PowerCommand::POWER_OFF);}
 void stop_wake_advertising_(){wake_active_=false;}
 void request_power_on(){set_desired_power_(true);}
 void request_immediate_power_off(){set_desired_power_(false);}
''' + power_request + r'''
};
}
struct ESP32Remote:target_remote::TargetRemote {
 std::mutex power_queue_mutex_;
 uint32_t power_on_command_delay_ms_=1000,power_on_command_queue_release_at_ms_=0;
 bool power_on_command_queue_active_=false,power_on_command_queue_draining_=false;
 bool power_on_command_queue_wait_for_off_=false,power_on_command_queue_actual_on_=false;
 std::vector<QueuedAction> queued_actions_;
 std::vector<ActionProgram> actions_{{"a"},{"b"},{"c"},{"d"}};
 ActionProgram* playing_=nullptr;
 size_t next_event_=0;
 uint32_t action_started_ms_=0,last_action_sequence_=0;
 std::string last_action_id_,last_action_source_;
 bool report_ready_(const ActionEvent&) const{return actual;}
 ActionProgram* find_action_(const std::string&);
 bool play_action(const std::string&,const char* source="web");
 bool start_action_(ActionProgram*,const char*);
 void request_power_on();void request_immediate_power_off();
 void start_power_on_command_queue_();void clear_power_on_command_queue_();
 void service_power_on_command_queue_();
};
''' + methods + r'''
int main(){
 // An unsent Off is cancelled by On; no Off observation will follow.
 ESP32Remote cancelled;cancelled.actual=true;
 cancelled.request_immediate_power_off();
 assert(cancelled.power_command_==target_remote::TargetRemote::PowerCommand::POWER_OFF);
 cancelled.request_power_on();
 assert(cancelled.power_command_==target_remote::TargetRemote::PowerCommand::NONE);
 assert(cancelled.play_action("a"));cancelled.service_power_on_command_queue_();
 now_ms=1000;cancelled.service_power_on_command_queue_();
 assert(cancelled.playing_ && "Cancelled shutdown left commands waiting for Off");
 // A transmitted Off cannot be cancelled: require Off and then a fresh connection.
 now_ms=0;ESP32Remote sent;sent.actual=true;sent.request_immediate_power_off();
 sent.power_command_sent_=true;sent.request_power_on();assert(sent.play_action("a"));
 sent.service_power_on_command_queue_();now_ms=60000;sent.service_power_on_command_queue_();
 assert(!sent.playing_);sent.actual=false;sent.service_power_on_command_queue_();
 sent.actual=true;sent.service_power_on_command_queue_();now_ms=61000;
 sent.service_power_on_command_queue_();assert(sent.playing_);
 // An external Off during replay must cancel remaining startup commands too.
 now_ms=0;ESP32Remote external;external.request_power_on();
 assert(external.play_action("a"));assert(external.play_action("b"));
 external.actual=true;external.service_power_on_command_queue_();
 now_ms=1000;external.service_power_on_command_queue_();
 assert(external.playing_ && external.queued_actions_.size()==1);
 external.actual=false;external.desired=false;external.playing_=nullptr;
 external.service_power_on_command_queue_();
 assert(external.queued_actions_.empty() && "External Off retained the startup backlog");
 assert(!external.power_on_command_queue_draining_);
 external.actual=true;external.desired=true;external.service_power_on_command_queue_();
 assert(!external.playing_ && "A later manual startup replayed stale commands");
 now_ms=0;
 ESP32Remote r;r.request_power_on();
 assert(r.play_action("a"));assert(r.play_action("b"));
 r.actual=true;now_ms=100;r.service_power_on_command_queue_();
 now_ms=1099;r.service_power_on_command_queue_();assert(!r.playing_);
 r.request_power_on(); // Duplicate On must not restart the countdown.
 now_ms=1100;r.service_power_on_command_queue_();assert(r.playing_->id=="a");
 assert(r.play_action("c") && "Arrival during queue drain was dropped");
 r.playing_=nullptr;r.service_power_on_command_queue_();assert(r.playing_->id=="b");
 r.playing_=nullptr;r.service_power_on_command_queue_();assert(r.playing_->id=="c");
 assert(r.play_action("d") && "Arrival during final queued replay was dropped");
 r.playing_=nullptr;r.service_power_on_command_queue_();assert(r.playing_->id=="d");
 r.playing_=nullptr;r.service_power_on_command_queue_();
 assert(!r.power_on_command_queue_draining_ && r.queued_actions_.empty());
 assert(r.play_action("a"));assert(r.playing_->id=="a"); // Normal immediate path restored.
 r.playing_=nullptr;r.request_immediate_power_off();r.actual=false;r.request_power_on();
 // HTTP-style concurrent producers must share one bounded queue safely.
 std::atomic<unsigned> accepted{0};
 auto produce=[&](){for(int i=0;i<100;i++)if(r.play_action("a"))accepted++;};
 std::thread first(produce),second(produce);first.join();second.join();
 assert(accepted==32 && r.queued_actions_.size()==32);
 r.request_immediate_power_off();
 assert(r.queued_actions_.empty() && !r.power_on_command_queue_active_ && !r.power_on_command_queue_draining_);
}
'''


class StartupQueueTests(unittest.TestCase):
    def test_queue_retains_new_arrivals_through_replay(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / 'queue.cpp'
            exe = Path(tmp) / 'queue'
            cpp.write_text(queue_harness(source))
            build = subprocess.run(['c++', '-std=c++17', '-pthread', str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
