import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class RecoveryTests(unittest.TestCase):
    def test_exit_preserves_pending_profiles_and_installs_saved_pair(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        script = """
const assert = require('node:assert/strict');
const vm = require('node:vm');
const data = new Map([['target', '{"id":"target"}'], ['controller', '{"trials":[1]}']]);
let installs = 0;
const context = {
 localStorage: {getItem:k=>data.get(k)||null, setItem:(k,v)=>data.set(k,v), removeItem:k=>data.delete(k)},
 stagedTargetKey:'target', stagedControllerKey:'controller',
 installedTargetKey:'installed-target', installedControllerKey:'installed-controller',
 storedBundle:k=>JSON.parse(data.get(k)||'null'),
 hasUnsavedConfiguration:()=>true, confirm:()=>true, clearDirty:()=>{},
 clearCaptureActive:()=>{}, showModeSwitch:()=>{}, post:async()=>{}, setTimeout:()=>{},
 location:{reload:()=>{}}, journeyCompleted:()=>[true,true,true,true], captureRole:'target', last:{},
 openStagedWebRemote:async()=>{installs++}, installConfiguration:async()=>{throw Error('unexpected capture')}
};
vm.createContext(context);
""" + function(ui, 'async function returnToBridge()') + '\n' + function(ui, 'async function finishConfiguration()') + """
vm.runInContext(returnToBridge.toString()+';'+finishConfiguration.toString(),context);
(async()=>{
 await context.returnToBridge();
 assert.ok(data.has('target'), 'Exit discarded the pending original profile');
 assert.ok(data.has('controller'), 'Exit discarded the pending mappings');
 data.clear();
 data.set('installed-target','{"id":"target"}');
 data.set('installed-controller','{"trials":[1]}');
 await context.finishConfiguration();
 assert.equal(installs,1,'Saved profiles were not handed to Web Remote');
 assert.equal(data.get('target'),data.get('installed-target'));
 assert.equal(data.get('controller'),data.get('installed-controller'));
})().catch(e=>{console.error(e);process.exitCode=1});
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)


    def test_universal_page_connects_without_opening_mapping_editor(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        script = """
const assert = require('node:assert/strict');
let requests=[], deviceRole='target', fail=false, target={id:'projector',name:'Projector'};
let captureRole='target', universalFlowOpened=false, last={capture_role:'target'},
 commandEditorOpen=false, powerEditorOpen=false, originalChoiceEditing=false;
const localStorage={setItem:()=>{}}, journeyStepKey='step', stagedTargetKey='target',
 installedTargetKey='installed', mappingWarning={hidden:true};
const storedBundle=()=>target, importedActionOrder=()=>['back'],
 applyMappingTarget=()=>{}, updateRoleCopy=()=>{}, updatePairRecovery=()=>{}, go=()=>{};
const post=async(action,values)=>{
 requests.push({action,values});
 if(fail)throw Error('Connection request failed');
 deviceRole='control';return {};
};
""" + '\n'.join(function(ui, signature) for signature in (
            'function localMappingTargetState(', 'function showJourneyStep(',
            'async function syncCaptureContext(')) + """
(async()=>{
 await showJourneyStep(3);
 assert.equal(deviceRole,'control','Opening Universal Remote left ESP32 in original-remote mode');
 assert.deepEqual(requests,[{action:'mapping-target',values:{target_id:'projector',target_name:'Projector',order:'back'}}]);
 assert.equal(commandEditorOpen,false,'Connection required opening the mapping editor');
 assert.equal(mappingWarning.hidden,true);
 requests=[];target=null;
 await showJourneyStep(3);
 assert.deepEqual(requests,[],'Missing original profile triggered a connection');
 target={id:'projector',name:'Projector'};fail=true;
 await showJourneyStep(3);
 assert.equal(mappingWarning.hidden,false,'Connection failure was hidden');
 assert.equal(mappingWarning.textContent,'Connection request failed');
})().catch(e=>{console.error(e);process.exitCode=1});
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
