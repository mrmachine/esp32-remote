import subprocess
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class OptionalMappingTests(unittest.TestCase):
    def test_partial_mappings_can_continue_export_and_finish(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        signatures = ('function targetBundleId(', 'function validMappedActions(',
                      'function expectedMappingActions(', 'function mappingIsReady(',
                      'function journeyCompleted(', 'function updateReviewAvailability(',
                      'function mappingConflictDetails(', 'function trialTarget(',
                      'function validateUniversalMappings(', 'function validateImportedController(',
                      'function completeConfiguration(', 'async function downloadConfiguration(',
                      'function withoutClearedMappings(',
                      'function mergeInstalledController(', 'async function reviewCapture(',
                      'async function finishConfiguration(')
        script = (ROOT / 'components/hid_reports.js').read_text() + """
const assert=require('node:assert/strict');
const target={id:'tnm',name:'Projector',wake:{strategy:'counter'},actions:[{id:'back'},{id:'autofocus'}]},
 trial=(label,data)=>({label,target_action:label+':short',events:[{report_type:'keyboard',report_id:1,data}]}),
 saved={kind:'input',name:'Keyboard',mapping_target:{id:'tnm'},trials:[trial('back','0000290000000000'),trial('autofocus','1100120000000000')]},
 clearedMappingActions=new Set(['autofocus:short']);
let controller={...saved,trials:saved.trials.filter(t=>t.label!=='autofocus')},
 captureRole='control',commandEditorDirty=true,universalFlowOpened=true,last={mapping_target_id:'tnm'},
 selectedOriginalRemote=null,guided={finished:false,completed:new Set(['short:back']),running:false},
 mappingCheckPending=false,mappingConflicts=new Map(),page=2,installCount=0,downloaded=null;
const learnButtons=[{id:'back'},{id:'autofocus'}],importedActionOrder=()=>['back','autofocus'],
 stagedTargetKey='target',installedTargetKey='installed-target',stagedControllerKey='controller',installedControllerKey='installed-controller',
 data=new Map(),localStorage={setItem:(k,v)=>data.set(k,v)},
 storedBundle=k=>k==='target'?target:k==='controller'?controller:null,
 installedControllerBundle=()=>data.has('controller')?JSON.parse(data.get('controller')):saved,
 downloadConfigurationButton={},finalStatus={},storedOriginalRemoteName=()=>target.name,fileSlug=s=>s,
 downloadJson=config=>{downloaded=config},
 outstandingTasks=()=>[{id:'autofocus'}],reviewNext={},mappingWarning={},
 showMappingConflicts=groups=>groups.length===0,refreshMappingWarnings=async()=>true,
 currentCapture=async()=>({bundle:controller,text:JSON.stringify(controller)}),
 clearDirty=()=>{},go=n=>{page=n},installConfiguration=async()=>{installCount++},
 returnToBridge=async()=>{throw Error('Partial configuration was discarded')};
""" + '\n'.join(function(ui, signature) for signature in signatures) + """
(async()=>{
 assert.equal(mappingIsReady(controller,target),true,'Autofocus was required');
 assert.equal(mappingIsReady({...controller,mapping_target:{id:'other'}},target),false);
 assert.equal(mappingIsReady({...controller,trials:[]},target),false);
 assert.deepEqual(journeyCompleted(),[true,true,true,true,true]);
 updateReviewAvailability();assert.equal(reviewNext.disabled,false,'Next required all commands');
 mappingConflicts.set('back','conflict');updateReviewAvailability();assert.equal(reviewNext.disabled,true);
 mappingConflicts.clear();guided.running=true;updateReviewAvailability();assert.equal(reviewNext.disabled,true);
 guided.running=false;
 const merged=mergeInstalledController({mapping_target:{id:'tnm'},trials:[]});
 assert.equal(merged.trials.length,1,'Cleared Autofocus was restored from saved mappings');
 assert.equal(merged.trials[0].label,'back');
 assert.equal(validateUniversalMappings(controller),true,'Export rejected partial mappings');
 assert.throws(()=>validateUniversalMappings({...controller,trials:[trial('back','AA'),trial('autofocus','AA')]}));
 await reviewCapture();assert.equal(page,4,'Next did not reach Summary');
 assert.equal(JSON.parse(data.get('controller')).trials.length,1);
 assert.equal(commandEditorDirty,false);
 await downloadConfiguration();
 assert.equal(downloaded.universal_remote.trials.length,1,'Export restored unmapped Autofocus');
 assert.equal(finalStatus.textContent,'Configuration downloaded.');
 assert.equal(validateImportedController(downloaded.universal_remote,'tnm').trials.length,1);
 await finishConfiguration();assert.equal(installCount,1,'Exit did not install partial mappings');
})().catch(e=>{console.error(e);process.exitCode=1});
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_runtime_bundle_accepts_unmapped_original_commands(self):
        bridge = (ROOT / 'components/esp32_remote_web/bridge_ui.html').read_text()
        helpers = next(line for line in bridge.splitlines() if line.startswith('const nonzero='))
        script = (ROOT / 'components/hid_reports.js').read_text() + "const assert=require('node:assert/strict');\n" + helpers + '\n' + '\n'.join(
            function(bridge, signature) for signature in (
                'function runtimeIdentity(', 'function runtimeWake(',
                'function powerCommandDelayMs(', 'function compileBundle(')
        ) + """
const event={at_ms:0,report_type:'keyboard',report_id:1,data:'0000290000000000'},
 target={kind:'capture',id:'tnm',identity:{name:'Projector'},hid:{descriptor:'01'},wake:{strategy:'static',payload:'01'},trials:[
 {label:'back',events:[event]},{label:'autofocus',events:[event]}]},
 controller={kind:'capture',capture_role:'control',name:'Keyboard',hid:{name:'Keyboard',descriptor:'01'},mapping_target:{id:'tnm'},trials:[
 {label:'back',target_action:'back:short',events:[event]}]};
assert.ok(compileBundle(target,controller,{}).length>0);
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
