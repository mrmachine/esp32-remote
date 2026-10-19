import json
import subprocess
import tempfile
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class MappingPreviewTests(unittest.TestCase):
    def test_preview_matches_saved_and_edited_mappings_without_mutation(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        signatures = ('function previewReportMatches(', 'function previewMappings(',
                      'function invalidateMappingPreview(', 'function previewReportIsRelease(', 'function paintMappingPreview(',
                      'function previewObservation(', 'function updateMappingPreview(', 'function mergeInstalledController(',
                      'function trialTarget(')
        script = (ROOT / "components/hid_reports.js").read_text() + """
const assert=require('node:assert/strict');
let mappingPreviewSequence=0,mappingPreviewBoot='boot',mappingPreviewRows=new Set(),
 mappingPreviewMessage='',mappingPreviewLive=null,mappingPreviewCaptureKey='',mappingPreviewEpoch=0;
let page=2,captureRole='control',commandEditorOpen=true,guided={running:false};
const press=data=>({report_type:'consumer',report_id:3,data}),
 trial=(label,data)=>({label,target_action:label+':short',events:[press(data),press('0000000076487E3F')]}),
 saved={mapping_target:{id:'tnm'},hid:{name:'Harmony Keyboard'},trials:[trial('back','2402000076487E3F'),trial('home','9D00000076487E3F')]};
const installedControllerBundle=()=>saved,clearedMappingActions=new Set(),
 withoutClearedMappings=b=>({...b,trials:b.trials.filter(t=>!clearedMappingActions.has(t.target_action))}),
 targetActionForRow=item=>item.id+':short',refreshMappingPreview=async()=>{},
 learnButtons=[{id:'back',name:'Back'},{id:'home',name:'Home'}],last={mapping_target_id:'tnm'},
 mappingPreview={},rows=learnButtons.map(item=>({dataset:{id:item.id},active:false,classList:{toggle(k,v){rows.find(r=>r.dataset.id===item.id).active=v}}})),
 buttonList={querySelectorAll:()=>rows};
const original=JSON.stringify(saved);
""" + '\n'.join(function(ui, signature) for signature in signatures) + """
const state=(sequence,reports)=>({boot_id:'boot',hid_connected:true,input_observation_sequence:sequence,input_observations:reports});
updateMappingPreview(state(2,[[1,2,3,0,'2402000076487E3F'],[2,2,3,0,'0000000076487E1F']]));
assert.equal(mappingPreviewMessage,'Received: Back.');
assert.equal(rows[0].active,true,'Matched row was not highlighted');
assert.equal(rows[1].active,false);
updateMappingPreview(state(3,[[3,2,3,0,'AB00000076487E3F']]));
assert.equal(mappingPreviewMessage,'No saved mapping for this button.');
assert.ok(rows.every(r=>!r.active));
// An edit replaces the previous Back mapping rather than matching both.
mappingPreviewLive={mapping_target:{id:'tnm'},trials:[trial('back','B400000076487E3F')]};
updateMappingPreview(state(4,[{...press('B400000076487E3F'),sequence:4}]));
assert.equal(mappingPreviewMessage,'Received: Back.');
updateMappingPreview(state(5,[{...press('2402000076487E3F'),sequence:5}]));
assert.equal(mappingPreviewMessage,'No saved mapping for this button.');
clearedMappingActions.add('back:short');
updateMappingPreview(state(6,[{...press('B400000076487E3F'),sequence:6}]));
assert.equal(mappingPreviewMessage,'No saved mapping for this button.');
assert.equal(JSON.stringify(saved),original,'Verification changed saved mappings');
const descriptor='050C0901A1018503751095028160C0';
assert.equal(previewReportMatches(press('B200000076487E1F'),press('B200000076487E3F'),descriptor),true);
assert.equal(previewReportMatches(press('B200000076487E1F'),press('B700000076487E3F'),descriptor),false);
assert.equal(previewReportMatches(press('B200000076487E1F'),press('B200000076487E3F'),descriptor.replace('9502','9504')),false);
assert.equal(previewReportMatches(press('B200000076487E1F'),press('B200000076487E3F'),'050C75'),false);
assert.equal(previewReportMatches(press('AA'),{...press('aa'),report_id:1}),false);
assert.equal(previewReportMatches({...press('AA'),map_index:0},{...press('AA'),map_index:1}),false);
guided.running=true;
updateMappingPreview(state(7,[{...press('9D00000076487E3F'),sequence:7}]));
assert.equal(mappingPreview.hidden,true,'Preview remained active during remapping');
guided.running=false;
updateMappingPreview(state(7,[]));
assert.ok(rows.every(r=>!r.active),'Capture input was replayed into preview');
commandEditorOpen=false;
updateMappingPreview(state(8,[{...press('9D00000076487E3F'),sequence:8}]));
commandEditorOpen=true;
updateMappingPreview(state(8,[]));
assert.ok(rows.every(r=>!r.active),'Input before opening the editor was replayed');
assert.equal(JSON.stringify(saved),original);
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_preview_refreshes_replaced_trials_and_ignores_stale_fetch(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        script = """
const assert=require('node:assert/strict');
let mappingPreviewEpoch=0,mappingPreviewCaptureKey='',mappingPreviewLive=null,mappingPreviewLoading=false;
let requests=0,reply={mapping_target:{id:'tnm'},trials:[{label:'old'}]},resolve;
let fetch=async()=>{requests++;return {ok:true,json:async()=>reply}};
""" + function(ui, 'function invalidateMappingPreview(') + '\n' + function(ui, 'async function refreshMappingPreview(') + """
(async()=>{
 const state={boot_id:'boot',mapping_target_id:'tnm',trial_count:1};
 await refreshMappingPreview(state);assert.equal(requests,1);
 await refreshMappingPreview(state);assert.equal(requests,1);
 invalidateMappingPreview();reply={mapping_target:{id:'tnm'},trials:[{label:'replacement'}]};
 await refreshMappingPreview(state);assert.equal(requests,2);
 assert.equal(mappingPreviewLive.trials[0].label,'replacement');
 invalidateMappingPreview();fetch=()=>new Promise(r=>resolve=r);
 const pending=refreshMappingPreview(state);invalidateMappingPreview();
 resolve({ok:true,json:async()=>reply});await pending;
 assert.equal(mappingPreviewLive,null,'A previous capture overwrote the new preview');
})().catch(e=>{console.error(e);process.exitCode=1});
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_observations_are_bounded_and_separate_from_capture(self):
        source = (ROOT / 'components/esp32_remote_config/esp32_remote_config.cpp').read_text()
        methods = '\n'.join(function(source, signature) for signature in (
            'void ESP32RemoteConfig::observe_input_(',
            'void ESP32RemoteConfig::write_input_observations_('))
        harness = r'''
#include <cstdint>
#include <string>
#include <vector>
#include <sstream>
#include <iostream>
using esp_hid_usage_t=int;
constexpr int ESP_HID_USAGE_KEYBOARD=1,ESP_HID_USAGE_CCONTROL=2;
struct InputObservation {uint32_t sequence;uint16_t report_id;uint8_t map_index;int usage;std::string data;};
std::string hex_bytes(const uint8_t *data,size_t length){const char *hex="0123456789ABCDEF";std::string out;for(size_t i=0;i<length;i++){out+=hex[data[i]>>4];out+=hex[data[i]&15];}return out;}
class ESP32RemoteConfig {public:
 std::string capture_role_="target";bool trial_active_=false;uint32_t input_observation_sequence_=0;
 std::vector<InputObservation> input_observations_;
 void observe_input_(uint16_t,uint8_t,int,const uint8_t*,size_t);
 void write_input_observations_(std::ostream &) const;
};
''' + methods + r'''
int main(int argc,char **argv){
 ESP32RemoteConfig c;uint8_t data[65]={0x24,2};
 c.observe_input_(3,0,2,data,8);if(!c.input_observations_.empty())return 1;
 c.capture_role_="control";c.trial_active_=true;c.observe_input_(3,0,2,data,8);
 if(!c.input_observations_.empty())return 2;
 c.trial_active_=false;c.observe_input_(3,0,2,data,65);c.observe_input_(3,0,2,nullptr,8);
 if(!c.input_observations_.empty())return 3;
 for(int i=0;i<20;i++)c.observe_input_(3,0,2,data,argc>1?64:8);
 std::ostringstream out;c.write_input_observations_(out);std::cout<<"{"<<out.str().substr(1)<<"}";
}
'''
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp) / 'preview.cpp'
            exe = Path(temp) / 'preview'
            cpp.write_text(harness)
            result = subprocess.run(['c++', '-std=c++17', str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertLessEqual(len(run.stdout), 1100, 'Preview history exceeds the status memory budget')
            state = json.loads(run.stdout)
            large = subprocess.run([str(exe), 'large'], capture_output=True, text=True)
            self.assertEqual(large.returncode, 0, large.stderr)
            self.assertLessEqual(len(large.stdout), 1100)
            large_state = json.loads(large.stdout)
            self.assertEqual(large_state['input_observations'][-1][0], 20)
            self.assertLess(len(large_state['input_observations']), 16)
        self.assertEqual(state['input_observation_sequence'], 20)
        self.assertEqual(len(state['input_observations']), 16)
        self.assertEqual(state['input_observations'][0][0], 5)
        self.assertEqual(state['input_observations'][-1][4], '2402000000000000')
        self.assertEqual(source.count('this->write_input_observations_(out)'), 2)
        self.assertNotIn('ostringstream', methods)
        self.assertIn('radio_scan_active || universal_remote_active ||', source)
        callback = function(source, 'void ESP32RemoteConfig::handle_hidh_event_(')
        self.assertLess(callback.index('this->observe_input_('), callback.index('if (!this->trial_active_)'))
