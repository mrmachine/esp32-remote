import json
import subprocess
import tempfile
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class PairingStateTests(unittest.TestCase):
    def test_backend_contract_drives_both_panels(self):
        harness = r'''
#include "components/esp32_ble/esp32_remote_pairing.h"
#include <cassert>
#include <iostream>
using namespace esphome::esp32_remote_pairing;
std::string escape(const std::string &s) {
 std::string out;
 for(char c:s){if(c=='"'||c=='\\')out+='\\';out+=c;}
 return out;
}
void emit(const Peer &target,const Peer &universal,const Operation &op){
 std::cout<<'{'<<json(target,universal,op,escape)<<"}\n";
}
int main(){
 Peer target{true,true,"Projector","11:22","ble_hid"};
 Peer universal{true,true,"Harmony \"Keyboard\"","AA:BB","classic_hid"};
 emit(target,universal,{});
 emit(target,universal,{"target_device","pairing",""});
 emit(target,universal,{"universal_remote","unpairing",""});
 universal.connected=false;
 emit(target,universal,input_operation("universal_remote",universal,true,false,false,""));
 emit(target,universal,input_operation("universal_remote",universal,false,false,false,"Unavailable"));
 universal.connected=true;
 emit(target,universal,input_operation("universal_remote",universal,false,false,false,"Stale error"));
 Peer unpaired{false,false,"Stale identity","CC:DD","classic_hid"};
 emit({},unpaired,{});
 emit({},unpaired,input_operation("universal_remote",unpaired,true,false,false,""));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp, exe = Path(tmp) / 'pairing.cpp', Path(tmp) / 'pairing'
            cpp.write_text(harness)
            subprocess.run(['c++', '-std=c++17', '-I', str(ROOT), str(cpp), '-o', str(exe)],
                           capture_output=True, text=True, check=True)
            result = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
        states = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual(states[0]['relationships']['universal_remote']['peer']['name'], 'Harmony "Keyboard"')
        self.assertEqual(states[3]['pairing_operation']['state'], 'connecting')
        self.assertEqual(states[4]['pairing_operation']['state'], 'connection_failed')
        self.assertEqual(states[5]['pairing_operation']['error'], '')
        self.assertEqual(states[6]['relationships']['universal_remote']['state'], 'unpaired')
        self.assertEqual(states[6]['relationships']['universal_remote']['peer']['address'], '')
        self.assertEqual(states[7]['pairing_operation']['state'], 'pairing')
        script = '''
const assert=require('node:assert/strict'),fs=require('node:fs');
eval(fs.readFileSync('components/pairing_lifecycle.js','utf8'));
const states=JSON.parse(fs.readFileSync(0,'utf8'));
for(const source of states){
 for(const role of ['target_device','universal_remote']){
  const bridge=PairingLifecycle.view(PairingLifecycle.bridgeContract(source,role));
  const setup=PairingLifecycle.view(PairingLifecycle.configureContract(source,role,{address:'CC:DD'}));
  assert.equal(bridge.status,setup.status);
  assert.equal(bridge.relationshipState,setup.relationshipState);
  assert.equal(bridge.pairEnabled,setup.pairEnabled);
  assert.equal(bridge.unpairEnabled,setup.unpairEnabled);
  if(['pairing','unpairing'].includes(source.pairing_operation.state)){
   assert.equal(bridge.pairEnabled,false);assert.equal(bridge.unpairEnabled,false);
  }
 }
}
'''
        subprocess.run(['node', '-e', script], input=json.dumps(states), cwd=ROOT,
                       capture_output=True, text=True, check=True)

    def test_pending_operation_keeps_ownership_and_deadline(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        methods = '\n'.join(function(source, 'bool ESP32Remote::' + name + '(') for name in (
            'request_pairing_confirmation', 'request_bond_deletion_confirmation',
            'request_controller_bond_deletion_confirmation'))
        harness = r'''
#include <cassert>
#include <cstdint>
#define ESP_LOGW(...)
uint32_t clock_ms=0;uint32_t millis(){return clock_ms;}
struct ESP32Remote {
 enum class PendingOperation {NONE,PAIRING,DELETE_BONDS,DELETE_CONTROLLER_BOND};
 PendingOperation pending_operation_=PendingOperation::NONE;
 uint32_t pending_until_ms_=0;
 bool classic_input_connecting_=false,classic_input_bda_known_=true;
 void *classic_input_device_=nullptr;
 bool classic_input_known()const{return classic_input_bda_known_;}
 bool request_pairing_confirmation();bool request_bond_deletion_confirmation();
 bool request_controller_bond_deletion_confirmation();
};
''' + methods + r'''
int main(){
 ESP32Remote r;assert(r.request_pairing_confirmation());
 const auto deadline=r.pending_until_ms_;clock_ms=1000;
 assert(r.request_pairing_confirmation() && r.pending_until_ms_==deadline);
 assert(!r.request_controller_bond_deletion_confirmation());
 assert(!r.request_bond_deletion_confirmation());
 assert(r.pending_operation_==ESP32Remote::PendingOperation::PAIRING);
 r.pending_operation_=ESP32Remote::PendingOperation::NONE;
 assert(r.request_controller_bond_deletion_confirmation());
 assert(!r.request_pairing_confirmation());assert(!r.request_bond_deletion_confirmation());
 r.pending_operation_=ESP32Remote::PendingOperation::NONE;
 r.classic_input_bda_known_=false;r.classic_input_connecting_=true;
 assert(!r.request_pairing_confirmation());assert(!r.request_bond_deletion_confirmation());
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp, exe = Path(tmp) / 'owner.cpp', Path(tmp) / 'owner'
            cpp.write_text(harness)
            subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(exe)],
                           capture_output=True, text=True, check=True)
            subprocess.run([str(exe)], capture_output=True, text=True, check=True)

    def test_original_remote_controls_ignore_universal_relationship(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        shared = (ROOT / 'components/pairing_lifecycle.js').read_text()
        script = shared + r'''
const assert=require('node:assert/strict');
let captureRole='target',devicePickerOpen=false;
const currentPairingIdentity=()=>({name:'Original remote',address:'11:22'}),
 selectedPairingPeer=()=>null,currentHidFeedback=()=>'',updateMappingControlAvailability=()=>{},
 peerPickerRegion={},universalPairingTip={},forgetPairButton={},peerPickerButton={},pairButton={},
 hidNext={},editCommandsButton={},hidStatus={},pairHint={};
''' + function(ui, 'function updatePairRecovery(') + r'''
const state={hid_connected:true,hid_pair_complete:true,hid_name:'Original remote',hid_address:'11:22',
 saved_target_address:'11:22',relationships:{universal_remote:{state:'unpaired',peer:{}}},pairing_operation:{}};
updatePairRecovery(state);
assert.equal(editCommandsButton.disabled,false,'An unpaired universal remote blocked original command editing');
assert.equal(hidNext.disabled,false);
state.hid_connected=false;state.hid_pair_complete=false;state.saved_target_address='';
state.relationships.universal_remote={state:'disconnected',peer:{address:'AA:BB'}};
updatePairRecovery(state);
assert.equal(pairButton.disabled,false,'A paired universal remote blocked pairing the original remote');
assert.equal(hidNext.disabled,true);
state.hid_pairing=true;
state.pairing_operation={role:'original_remote',state:'pairing'};
updatePairRecovery(state);assert.equal(pairButton.disabled,true);
assert.equal(hidStatus.textContent,'Pairing…');
state.hid_pairing=false;
state.pairing_operation={role:'universal_remote',state:'unpairing'};
updatePairRecovery(state);assert.equal(pairButton.disabled,true);
'''
        subprocess.run(['node', '-e', script], cwd=ROOT,
                       capture_output=True, text=True, check=True)
