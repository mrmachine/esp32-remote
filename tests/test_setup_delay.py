import subprocess
import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class SetupDelayTests(unittest.TestCase):
    def test_known_target_restage_preserves_saved_delay(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        script = """
const assert=require('node:assert/strict');
let last={},loadedKnownProfile='',targetImportVerified=false;
const stagedTargetKey='staged',installedTargetKey='installed',powerOnCommandDelay={value:'5'},
 data=new Map(),localStorage={setItem:(k,v)=>data.set(k,v)},
 storedBundle=k=>data.has(k)?JSON.parse(data.get(k)):null,
 applyKnownProfile=()=>{},portableProfile=raw=>applyPowerCommandDelay(raw),
 responseError=()=>'',fetch=async()=>({ok:true,json:async()=>({kind:'target',id:'xgimi_titan_noir'})});
""" + '\n'.join(function(ui, name) for name in (
            'function targetBundleId(', 'function powerCommandDelayMs(',
            'function loadPowerCommandDelay(', 'function applyPowerCommandDelay(',
            'async function stageKnownTarget(')) + """
(async()=>{
 data.set(installedTargetKey,JSON.stringify({id:'xgimi_titan_noir',power:{command_queue_after_on_ms:10000}}));
 await stageKnownTarget({});
 assert.equal(powerOnCommandDelay.value,'10');
 assert.equal(JSON.parse(data.get(stagedTargetKey)).power.command_queue_after_on_ms,10000);
 await stageKnownTarget({});assert.equal(powerOnCommandDelay.value,'10');
 await stageKnownTarget({},8000);assert.equal(powerOnCommandDelay.value,'8');
 data.clear();data.set(installedTargetKey,JSON.stringify({id:'different',power:{command_queue_after_on_ms:10000}}));
 await stageKnownTarget({});assert.equal(powerOnCommandDelay.value,'10');
})().catch(e=>{console.error(e);process.exitCode=1});
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
