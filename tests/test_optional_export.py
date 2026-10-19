import json
import subprocess
import unittest
from pathlib import Path

from esp32_remote.profile import validate_profile
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class OptionalExportTests(unittest.TestCase):
    def test_exported_partial_profile_passes_public_validator(self):
        ui = (ROOT / 'components/esp32_remote_config/learner_ui.html').read_text()
        script = "const learnButtons=[];\n" + '\n'.join(function(ui, name) for name in (
            'function portableActions(', 'function portableProfile(')) + """
const capture={schema_version:1,kind:'capture',capture_role:'control',id:'harmony',name:'Harmony',
 transport:'classic_hid',hid:{descriptor:'0501',name:'Harmony'},mapping_target:{id:'tnm',actions:['back:short','autofocus:short']},
 action_order:['autofocus','back','back'],trials:[{label:'back',target_action:'back:short',duration_ms:100,
 events:[{at_ms:0,report_type:'keyboard',report_id:1,data:'0000290000000000'}]}]};
console.log(JSON.stringify(portableProfile(capture)));
"""
        result = subprocess.run(['node', '-e', script], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        profile = json.loads(result.stdout)
        self.assertEqual(profile['action_order'], ['back'])
        self.assertEqual(profile['mapping_target']['actions'], ['back:short', 'autofocus:short'])
        validate_profile(profile)
