import subprocess
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class MappingConflictTests(unittest.TestCase):
    def test_setup_and_compiler_agree_on_declared_payloads(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        bridge = (ROOT / 'components/esp32_remote_web/bridge_ui.html').read_text()
        helpers = next(line for line in bridge.splitlines() if line.startswith('const nonzero='))
        script = (ROOT / 'components/hid_reports.js').read_text() + '\n' + helpers + '\n'
        script += '\n'.join(function(ui, signature) for signature in (
            'function trialTarget(', 'function mappingConflictDetails(',
            'function previewReportMatches('))
        script += '\n' + '\n'.join(function(bridge, signature) for signature in (
            'function runtimeIdentity(', 'function runtimeWake(',
            'function powerCommandDelayMs(', 'function compileBundle(')) + """
const assert=require('node:assert/strict'),descriptor='8503750895048100',
 event=data=>({at_ms:0,report_type:'consumer',report_id:3,data}),
 trial=(label,data)=>({label,target_action:label+':short',duration_ms:100,events:[event(data)]}),
 target={kind:'capture',id:'tnm',identity:{name:'Projector'},hid:{descriptor:'01'},
 wake:{strategy:'static',payload:'01'},trials:[
 {label:'back',events:[{at_ms:0,report_type:'keyboard',report_id:1,data:'0000290000000000'}]},
 {label:'home',events:[{at_ms:0,report_type:'keyboard',report_id:1,data:'00004A0000000000'}]}]},
 controller={kind:'capture',capture_role:'control',name:'Keyboard',hid:{name:'Keyboard',descriptor},
 mapping_target:{id:'tnm'},trials:[trial('back','B200000012345678'),trial('home','B200000087654321')]};
assert.equal(previewReportMatches(controller.trials[0].events[0],controller.trials[1].events[0],descriptor),true);
assert.equal(mappingConflictDetails(controller).length,1,'Setup missed padding-only conflict');
assert.throws(()=>compileBundle(target,controller,{}),/indistinguishable/);
controller.trials[1]=trial('home','B700000087654321');
assert.equal(mappingConflictDetails(controller).length,0);
assert.ok(compileBundle(target,controller,{}).length>0);
controller.trials[1]=trial('home','B200000087654321');controller.hid.descriptor='01';
assert.equal(mappingConflictDetails(controller).length,0,'Malformed descriptor changed strict matching');
assert.ok(compileBundle(target,controller,{}).length>0);
controller.hid.descriptor=descriptor;controller.trials[1].variant='long';
assert.throws(()=>compileBundle(target,controller,{}),/short and long/,'Padding hid ambiguous hold');
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
