import unittest
import json
import gzip
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

from esp32_remote.web_ui import (
    compress_web_ui,
    embed_web_ui,
    generated_web_ui,
    render_web_ui_source,
)


ROOT = Path(__file__).resolve().parents[1]


class RuntimeTests(unittest.TestCase):
    def test_pairing_lifecycle_contract_matches_both_page_adapters(self):
        node = shutil.which("node")
        if node is None:
            self.skipTest("Node.js is not installed")
        result = subprocess.run(
            [node, ROOT / "tests/pairing_lifecycle_contract.js", ROOT],
            text=True,
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_universal_remote_guided_mapping_precedes_the_command_list(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        top = ui.index('<div id="guidedCaptureTop">')
        commands = ui.index('<div id="buttonSetup">')
        bottom = ui.index('<div id="guidedCaptureBottom">')
        self.assertLess(top, commands)
        self.assertLess(commands, bottom)
        self.assertIn("onclick=\"beginAll('top')\"", ui)
        self.assertIn("onclick=\"beginAll('bottom')\"", ui)
        self.assertIn("onclick=\"captureOutstanding('top')\"", ui)
        self.assertIn("onclick=\"captureOutstanding('bottom')\"", ui)
        self.assertIn(
            "function placeCaptureRunner(position){if(position==='bottom')guidedCaptureBottom.append(captureRunner);else guidedCaptureTop.insertBefore(captureRunner,mappingWarning)}",
            ui,
        )
        self.assertIn("placeCaptureRunner(position)", ui)
        self.assertIn("captureActionRows().forEach(row=>row.hidden=summaryVisible||guided.running)", ui)
        self.assertIn(
            "function mappingRemotePaired(s=last){return captureRole==='control'&&(!!s.saved_controller_address||!!s.hid_pair_complete)}",
            ui,
        )
        self.assertIn("allCaptureButtons().forEach(button=>button.disabled=disabled)", ui)
        self.assertIn("outstandingCaptureButtons().forEach(button=>button.disabled=disabled)", ui)
        self.assertIn("buttonList.querySelectorAll('.command-icon')", ui)
        self.assertIn("updateMappingControlAvailability(paired)", ui)
        self.assertIn("buttonIntro.hidden=control||summaryVisible", ui)
        self.assertIn("function syncGuidedCompletion()", ui)
        self.assertIn("commandsComplete=learnButtons.length>0&&outstandingTasks().length===0", ui)
        self.assertIn("'Remap Commands':'Map Commands'", ui)
        self.assertIn("Map Outstanding", ui)
        self.assertIn("Map/Remap '+item.name", ui)
        self.assertIn("Clear '+item.name", ui)
        self.assertIn("Delete '+item.name", ui)
        self.assertIn("Relearn Commands", ui)
        self.assertIn("Add Command", ui)
        self.assertIn("Review the configuration.", ui)
        self.assertIn("Clear all configuration and start again.", ui)
        self.assertIn(".icon-button:not(:disabled):hover::after", ui)
        self.assertIn("button.removeAttribute('data-tooltip')", ui)
        self.assertNotIn("Technical details", ui)
        self.assertNotIn("undoLastRemoval", ui)
        self.assertNotIn("undoNotice", ui)

    def test_relearning_resets_progress_before_showing_the_guide(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        start = ui[ui.index("async function startPlan(") :]
        start = start[: start.index("\nasync function beginAll")]

        reset = start.index("buttonProgress.style.transform='scaleX(0)'")
        show = start.index("captureRunner.hidden=false")
        self.assertLess(reset, show)

    def test_selected_original_remote_drives_navigation_and_power_capture(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        learner = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()

        self.assertNotIn("Choose the original remote.", ui)
        self.assertIn(
            "Pair the original remote to the target device, then turn it off at the wall.",
            ui,
        )
        navigation_start = ui.index("async function commitAndNavigate(index)")
        navigation_end = ui.index("\n", navigation_start)
        navigation = ui[navigation_start:navigation_end]
        self.assertIn("index===1&&current===0", navigation)
        self.assertIn("await beginCapture()", navigation)
        self.assertIn("await navigateStep(index)", navigation)
        self.assertIn(
            "post('power-sequence-start',{address:selectedOriginalRemote.address})", ui
        )
        self.assertIn("wake_capture_address_", learner)
        self.assertIn("candidate.address == this->wake_capture_address_", learner)

    def test_recognised_remote_preserves_next_and_direct_navigation_intent(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn("async function beginCapture(destination=null)", ui)
        self.assertIn("await beginCapture(1)", ui)
        self.assertIn("await navigateStep(destination??nextIncompleteJourneyStep())", ui)
        self.assertIn(
            "originalSelectionStatus.hidden=false;originalSelectionStatus.textContent=isXgimiOriginalRemote",
            ui,
        )
        restored = ui[ui.index("if(selectedOriginalRemote?.address)") :]
        restored = restored[: restored.index("\n")]
        self.assertIn("originalSelectionStatus.hidden=false", restored)

    def test_failed_universal_pairing_remains_recoverable(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn("forgetPairButton.disabled=pending||!identity.address", ui)
        self.assertNotIn("forgetPairButton.disabled=pending||!paired", ui)
        self.assertIn(
            "control?(guided.hasRun?'Remap Commands':'Map Commands')", ui
        )
        self.assertNotIn("Map/Remap Commands", ui)

    def test_connected_unconfirmed_universal_remote_can_be_unpaired(self):
        node = shutil.which("node")
        if node is None:
            self.skipTest("Node.js is not installed")
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        shared_pairing = (ROOT / "components/pairing_lifecycle.js").read_text()
        learner = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()

        self.assertEqual(learner.count('<< ",\\\"hid_transport\\\":\\\""'), 2)

        def source(start, end):
            return ui[ui.index(start) : ui.index(end, ui.index(start))]

        pairing_source = "\n".join(
            (
                shared_pairing,
                source(
                    "function installedControllerBundle()",
                    "\nfunction targetActionForRow",
                ),
                source(
                    "function universalRemoteIdentity(",
                    "\nfunction savedPeerAvailable",
                ),
                source(
                    "function selectedPairingPeer(",
                    "\nfunction clearHidFeedback",
                ),
                source(
                    "function currentPairingIdentity(",
                    "\nfunction updatePairRecovery",
                ),
                source("function updatePairRecovery(", "\nlet activeRequests"),
            )
        )
        scenario = r"""
const assert = require('node:assert/strict');
const stagedControllerKey = 'staged-controller';
const installedControllerKey = 'installed-controller';
const stored = new Map([[installedControllerKey, JSON.stringify({
  hid: {name: 'Harmony Keyboard'}
})]]);
const localStorage = {getItem: key => stored.get(key) || null};
let captureRole = 'control';
let last = {};
let hidFeedbackOverride = '';
let hidFeedbackRole = '';
let devicePickerOpen = false;
const peer = {selectedOptions: []};
const remoteName = {value: ''};
const peerPickerRegion = {};
const universalPairingTip = {};
const forgetPairButton = {};
const peerPickerButton = {};
const pairButton = {};
const hidNext = {};
const editCommandsButton = {};
const selectedOriginalRemoteStatus = {};
const hidStatus = {setAttribute() {}};
const pairHint = {};
function currentHidFeedback() { return ''; }
function updateMappingControlAvailability() {}
function showRemoteFilename() {}
function renderRemoteIdentity(element, identity) { element.identity = identity; }

updatePairRecovery({
  hid_connected: true,
  hid_name: 'Remote3',
  hid_address: 'AA:BB:CC:DD:EE:FF',
  hid_transport: 'ble_hid',
  relationships: {universal_remote: {state:'connected',
    peer:{name:'Remote3',address:'AA:BB:CC:DD:EE:FF',transport:'ble_hid'},
    pair_available:false}},
  pairing_operation: {}
});

const failures = [];
if (selectedOriginalRemoteStatus.identity.name !== 'Remote3')
  failures.push('displayed stale Harmony Keyboard instead of connected Remote3');
if (forgetPairButton.disabled)
  failures.push('disabled Unpair while waiting for input');
if (selectedOriginalRemoteStatus.identity.transport !== 'ble_hid')
  failures.push('used the stale transport instead of the live transport');
assert.deepEqual(failures, []);
"""
        result = subprocess.run(
            [node, "-"],
            input=pairing_source + "\n" + scenario,
            text=True,
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_configuration_reset_defers_bond_erasure_until_before_bluetooth_start(self):
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        ble = (ROOT / "components/esp32_ble/ble.cpp").read_text()
        mode = (ROOT / "components/esp32_ble/esp32_remote_mode.h").read_text()

        reset_start = learner.index("bool ESP32RemoteConfig::reset_configuration_()")
        reset_end = learner.index("bool ESP32RemoteConfig::forget_pairing_")
        reset = learner[reset_start:reset_end]
        pre_setup_start = ble.index("bool ESP32BLE::ble_pre_setup_()")
        pre_setup_end = ble.index("bool ESP32BLE::ble_setup_()")
        pre_setup = ble[pre_setup_start:pre_setup_end]

        self.assertIn("request_bluetooth_reset", reset)
        self.assertNotIn("esp_bt_gap_remove_bond_device", reset)
        self.assertNotIn("esp_ble_remove_bond_device", reset)
        self.assertIn("apply_pending_bluetooth_reset", pre_setup)
        self.assertIn('"bt_config.conf"', mode)
        self.assertLess(
            ble.index("apply_pending_bluetooth_reset"),
            ble.index("esp_bt_controller_init(&cfg)"),
        )

    def test_product_scope_is_generic_and_hardware_boundary_is_explicit(self):
        readme = (ROOT / "README.md").read_text()
        architecture = (ROOT / "docs/architecture.md").read_text()
        firmware = (ROOT / "esp32-remote.yaml").read_text()
        target_config = (ROOT / "components/target_remote/__init__.py").read_text()
        target_header = (ROOT / "components/target_remote/target_remote.h").read_text()
        target_source = (ROOT / "components/target_remote/target_remote.cpp").read_text()

        self.assertIn("Bluetooth HID remote learner,\nemulator and translator", readme)
        self.assertIn("Harmony\nHub or another universal remote", readme)
        self.assertIn("XGIMI hardware\nis not required", readme)
        self.assertIn("original dual-mode ESP32", readme)
        self.assertIn("Vendor-specific GATT protocols", readme)
        self.assertIn("eight-byte keyboard report", architecture)
        self.assertIn("six-byte\nconsumer-control report", architecture)
        self.assertIn("board: esp32dev", firmware)
        self.assertIn('value: "ESP32"', firmware)
        self.assertNotIn('value: "M5Stack Atom Lite"', firmware)
        self.assertIn('default="ESP32 REMOTE"', target_config)
        self.assertIn('remote_name_{"ESP32 REMOTE"}', target_header)
        self.assertIn("configure_wake_advertising_layout_", target_source)
        self.assertIn("if (xgimi_counter_program)", target_source)
        self.assertIn("no XGIMI vendor data leaks", target_source)

    def test_embedded_web_page_javascript_parses(self):
        node = shutil.which("node")
        if node is None:
            self.skipTest("Node.js is not installed")
        for path in (
            ROOT / "components/esp32_remote_config/learner_ui.html",
            ROOT / "components/esp32_remote_web/bridge_ui.html",
        ):
            html = path.read_text()
            match = re.search(r"<script>(.*)</script>", html, re.DOTALL)
            self.assertIsNotNone(match, path)
            result = subprocess.run(
                [node, "--check", "-"],
                input=match.group(1),
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_embedded_web_pages_are_current_deterministic_gzip(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for component, stem in (
                ("esp32_remote_config", "learner_ui"),
                ("esp32_remote_web", "bridge_ui"),
            ):
                directory = root / "components" / component
                directory.mkdir(parents=True)
                source = ROOT / "components" / component / f"{stem}.html"
                (directory / f"{stem}.html").write_bytes(source.read_bytes())
            (root / "components/pairing_lifecycle.js").write_bytes(
                (ROOT / "components/pairing_lifecycle.js").read_bytes()
            )
            (root / "components/hid_reports.js").write_bytes(
                (ROOT / "components/hid_reports.js").read_bytes()
            )
            headers = embed_web_ui(root)
            for header in headers:
                source = header.with_suffix(".html").read_bytes()
                rendered = render_web_ui_source(source, root)
                encoded = bytes(
                    int(value, 16)
                    for value in re.findall(r"0x([0-9A-F]{2})", header.read_text())
                )
                self.assertEqual(gzip.decompress(encoded), rendered)
                self.assertEqual(encoded, compress_web_ui(rendered))

    def test_firmware_build_headers_are_temporary(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for component, stem in (
                ("esp32_remote_config", "learner_ui"),
                ("esp32_remote_web", "bridge_ui"),
            ):
                directory = root / "components" / component
                directory.mkdir(parents=True)
                (directory / f"{stem}.html").write_text("<!doctype html>")
            with generated_web_ui(root):
                self.assertTrue(all(path.exists() for path in root.rglob("*_ui.h")))
            self.assertFalse(any(root.rglob("*_ui.h")))

        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        bridge = (ROOT / "components/esp32_remote_web/esp32_remote_web.cpp").read_text()
        self.assertIn('"Content-Encoding", "gzip"', learner)
        self.assertIn('"Content-Encoding", "gzip"', bridge)

    def test_combined_firmware_is_a_no_audio_two_personality_image(self):
        firmware = (ROOT / "esp32-remote.yaml").read_text()
        runtime = (ROOT / "components/esp32_remote/esp32_remote.cpp").read_text()
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        learner_ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        bridge = (ROOT / "components/esp32_remote_web/esp32_remote_web.cpp").read_text()
        bridge_ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()
        mode = (ROOT / "components/esp32_ble/esp32_remote_mode.h").read_text()

        self.assertIn("name: esp32-remote.combined", firmware)
        self.assertIn('ssid: "ESP32 REMOTE"', firmware)
        self.assertIn("captive_portal:", firmware)
        self.assertIn("password: !secret ota_password", firmware)
        self.assertNotIn("\napi:\n", firmware)
        self.assertNotIn("a2dp_sine", firmware)
        self.assertNotIn("screen_shaker", firmware)
        self.assertIn('CONFIG_BTDM_CTRL_BR_EDR_MAX_ACL_CONN: "2"', firmware)
        self.assertIn("continuous: false", firmware)
        self.assertNotIn("bt_address:", firmware)
        self.assertIn("return FirmwareMode::LEARNER", mode)
        self.assertIn('nvs_set_u8(handle, "fw_mode"', mode)
        self.assertIn("this->learner_mode_", runtime)
        self.assertIn("Bluetooth bridge is dormant", runtime)
        self.assertIn("return;\n  }\n  target_remote::TargetRemote::setup();", runtime)
        self.assertIn("Learner is dormant", learner)
        self.assertNotIn("pairing_peer_address:", firmware)
        self.assertNotRegex(firmware, r"(?:[0-9A-F]{2}:){5}[0-9A-F]{2}")
        self.assertIn('"mode-bridge"', learner)
        self.assertIn(">Exit to Web Remote</button>", learner_ui)
        self.assertIn(">Reset</button>", learner_ui)
        self.assertIn('>Download</button>', learner_ui)
        self.assertIn('html{scrollbar-gutter:stable}', learner_ui)
        self.assertIn('html{scrollbar-gutter:stable}', bridge_ui)
        self.assertIn('<h2 hidden>Original remote</h2>', learner_ui)
        self.assertIn('id="powerHeading" hidden>Power On</h2>', learner_ui)
        self.assertIn('id="pairHeading" hidden>Commands</h2>', learner_ui)
        self.assertIn('id="remoteRoleLabel">Original remote</div>', learner_ui)
        self.assertIn('class="state-pill unpaired" id="hidStatus"', learner_ui)
        self.assertIn('Add a command, for example, Channel Up', learner_ui)
        self.assertIn('id="powerPageIntro">Learn how to turn on the target device.</p>', learner_ui)
        self.assertIn('class="completion-summary" id="powerSummary" hidden', learner_ui)
        self.assertIn('id="powerSummaryTitle">Power On</strong>', learner_ui)
        self.assertIn('id="powerSummaryText">The Power On signal is ready.</span>', learner_ui)
        self.assertIn('id="editPowerButton" onclick="editPower()">Change</button>', learner_ui)
        self.assertIn('<p id="powerIntro" class="prerequisite"><strong>Pair the original remote to the target device, then turn it off at the wall.</strong></p>', learner_ui)
        self.assertIn('<p id="powerInstructions" class="section-intro">Start learning, then press power on the original remote ten times, about one second apart.</p>', learner_ui)
        self.assertIn('.summary-item span{display:block;color:var(--accent)', learner_ui)
        self.assertIn('id="powerEditor" class="power-editor dynamic-editor" hidden', learner_ui)
        self.assertNotIn('id="powerCancel"', learner_ui)
        self.assertNotIn('<span>Last restart</span>', learner_ui)
        self.assertNotIn('<span>Free memory</span>', learner_ui)
        self.assertNotIn('<span>Lowest free memory</span>', learner_ui)
        self.assertNotIn('<span>Largest free block</span>', learner_ui)
        self.assertIn("editPowerButton.textContent='Change'", learner_ui)
        self.assertIn("editing=powerEditorOpen||!!merged.power_sequence_active||!configured", learner_ui)
        self.assertIn("powerSummary.hidden=editing||!configured", learner_ui)
        self.assertIn("powerSummaryTitle.textContent=configured?'Power On':'Power On is not known'", learner_ui)
        self.assertIn("powerIntro.innerHTML='<strong>Pair the original remote to the target device, then turn it off at the wall.</strong>'", learner_ui)
        self.assertIn("go(1,false);updatePowerCaptureUI(last);return", learner_ui)
        self.assertIn("if(captureRole==='target'){await navigateStep(1);return}", learner_ui)
        self.assertIn("captureRole='target';updateRoleCopy();await navigateStep(destination??1)", learner_ui)
        self.assertIn('id="editCommandsButton" onclick="editCommands()">Change</button>', learner_ui)
        self.assertIn("editCommandsButton.textContent='Change'", learner_ui)
        self.assertIn("summary=selected&&wake&&commands&&mapping", learner_ui)
        self.assertIn("return[selected,wake,commands,mapping,summary]", learner_ui)
        self.assertIn("function validMappedActions(controller,targetId='')", learner_ui)
        self.assertIn("mapping=mappingIsReady(controller,target)", learner_ui)
        self.assertIn("mappedCount=validMappedActions(controller,targetBundleId(target)).size", learner_ui)
        self.assertIn("if(!commandEditorDirty&&mappingIsReady(saved,target))", learner_ui)
        self.assertIn('id="powerCaptureMetrics" hidden', learner_ui)
        self.assertIn("powerCaptureMetrics.hidden=!powerLearningStarted", learner_ui)
        self.assertNotIn('<details id="powerDiagnostics">', learner_ui)
        self.assertIn("const pageNavigation=document.createElement('div')", learner_ui)
        self.assertIn("for(const row of navigationRows)if(row)row.hidden=row!==navigation", learner_ui)
        self.assertNotIn("summaryReset.hidden=n!==4", learner_ui)
        self.assertNotIn("pageNavigation.replaceChildren", learner_ui)
        self.assertIn('The selected remote is known. Its configuration will be preloaded.', learner_ui)
        self.assertIn("originalChoiceEditing=true;updateRoleCopy()", learner_ui)
        self.assertIn("targetName+' and '+controllerName+' configuration has been uploaded.'", learner_ui)
        self.assertNotIn("XGIMI Titan Noir", learner_ui)
        self.assertIn('<body class="hydrating" aria-busy="true">', learner_ui)
        self.assertIn("applyJourneyResume();updateSteps();document.body.classList.remove('hydrating');document.body.removeAttribute('aria-busy')", learner_ui)
        self.assertIn("initialJourneyStep=Number(localStorage.getItem(journeyStepKey))", learner_ui)
        self.assertIn("initialJourneyStep===3?2:initialJourneyStep", learner_ui)
        self.assertNotIn("queueMicrotask(()=>navigateStep(requested))", learner_ui)
        self.assertIn('uri = "/api/profiles"', bridge)
        self.assertIn('std::strcmp(value, "learner")', bridge)
        self.assertIn(">Configure</button>", bridge_ui)
        self.assertIn('id="originalRemoteHeading">Remote</div>', bridge_ui)
        self.assertIn('<body class="hydrating" aria-busy="true">', bridge_ui)
        self.assertIn("document.body.classList.remove('hydrating')", bridge_ui)
        self.assertIn("r.original_remote_name||r.name||'Remote'", bridge_ui)
        self.assertIn('\\"original_remote_name\\"', bridge)
        self.assertNotIn("Bridge mode", bridge_ui)
        self.assertNotIn('id="steps"', bridge_ui)
        self.assertIn('id="modeOverlay"', bridge_ui)
        self.assertNotIn("Opening guided setup", bridge_ui)
        self.assertIn(">Wait...</strong>", learner_ui)
        self.assertIn(">Wait...</strong>", bridge_ui)
        self.assertNotIn("Restarting ESP32 REMOTE...", learner_ui)
        self.assertNotIn("Restarting ESP32 REMOTE...", bridge_ui)
        self.assertIn("installPendingRemotes", bridge_ui)
        self.assertIn("esp32_remote.v2.staged-target", bridge_ui)
        self.assertIn('id="powerStatus"', bridge_ui)
        self.assertNotIn('id="desiredPower"', bridge_ui)
        self.assertNotIn('id="actualPower"', bridge_ui)
        self.assertIn('id="wakeStatus"', bridge_ui)
        self.assertIn('\\"wake\\":{', bridge)
        self.assertIn('\\"target_hid_ready\\":%s', bridge)
        self.assertIn('\\"target_keyboard_ready\\":%s', bridge)
        self.assertIn("wake_values_sent", bridge)
        self.assertNotIn('id="targetFile"', bridge_ui)
        self.assertNotIn('id="controllerFile"', bridge_ui)
        self.assertNotIn("The original device remote can remain paired", bridge_ui)
        self.assertIn('id="pairTarget">Pair</button>', bridge_ui)
        self.assertIn('id="unpairTarget">Unpair</button>', bridge_ui)
        self.assertIn('id="pairController">Pair</button>', bridge_ui)
        self.assertIn('id="unpairController">Unpair</button>', bridge_ui)
        self.assertIn('class="status bad" id="controllerStatus">Unpaired</span>', bridge_ui)
        self.assertIn("PairingLifecycle.bridgeContract(remoteState,role)", bridge_ui)
        self.assertIn("PairingLifecycle.render", bridge_ui)
        self.assertIn("/*{{PAIRING_LIFECYCLE}}*/", bridge_ui)
        self.assertIn("/*{{PAIRING_LIFECYCLE}}*/", learner_ui)
        self.assertIn("button.danger:not(:disabled):hover", bridge_ui)
        self.assertIn("border:1px solid var(--line);border-radius:10px", bridge_ui)
        self.assertIn("const commandsAvailable=r.actual_power==='on'&&r.target_hid_ready", bridge_ui)
        self.assertIn("button.disabled=!commandsAvailable", bridge_ui)
        self.assertNotIn("targetDeviceNameKey", bridge_ui)
        self.assertNotIn('id="remoteName"', bridge_ui)
        self.assertNotIn("$('remoteName').textContent", bridge_ui)
        self.assertIn('id="targetMetadata"', bridge_ui)
        self.assertIn('id="controllerMetadata"', bridge_ui)
        self.assertIn('.action-row button:first-child{flex:2}', bridge_ui)
        self.assertIn('.action-row .danger{flex:1}', bridge_ui)
        self.assertIn('.relations{display:grid;gap:10px;margin-top:12px}', bridge_ui)
        self.assertIn('<header><div><div class="eyebrow" id="originalRemoteHeading">Remote</div><h1>ESP32 REMOTE</h1></div><span class="status" id="powerStatus">Starting</span></header>', bridge_ui)
        self.assertIn('</section><div class="mode-actions"><button id="learnMode">Configure</button></div>', bridge_ui)
        self.assertIn("metadata:i=>identityMetadata(i.address,i.transport)", bridge_ui)
        self.assertIn(r'\"target_address\":\"%s\",\"target_transport\":\"ble_hid\"', bridge)
        self.assertIn(r'\"target_name\":\"%s\"', bridge)
        self.assertIn(r'\"address\":\"%s\",\"transport\":\"classic_hid\"', bridge)
        self.assertIn("document.querySelector('[data-power=\"on\"]').disabled=r.actual_power==='on'", bridge_ui)
        self.assertIn("document.querySelector('[data-power=\"off\"]').disabled=r.actual_power==='off'", bridge_ui)
        self.assertIn("power='Starting'", bridge_ui)
        self.assertIn("power='Stopping'", bridge_ui)
        self.assertIn("power='Unpaired'", bridge_ui)
        self.assertIn("Waiting for a web button or universal remote button.", bridge_ui)
        self.assertNotIn("Waiting for a web button or universal-remote button.", bridge_ui)
        self.assertNotIn("Pair from the target device's Bluetooth settings", bridge_ui)
        self.assertNotIn("Buttons are mapped to original remote commands", bridge_ui)
        self.assertNotIn('id="saveConfiguration"', bridge_ui)
        self.assertIn("original_device_remote:target", learner_ui)
        self.assertIn("universal_remote:controller", learner_ui)
        self.assertIn('data-power="on">Power On</button>', bridge_ui)
        self.assertIn('data-power="off">Power Off</button>', bridge_ui)
        self.assertNotIn("select Pair ESP32 REMOTE here", bridge_ui)
        self.assertIn("lastRemoteState?.controller?.connected?200:1000", bridge_ui)

    def test_xgimi_wake_template_is_bound_to_the_connected_target_address(self):
        source = (ROOT / "components/target_remote/target_remote.cpp").read_text()

        bind = source[source.index("void TargetRemote::bind_target_address_") :]
        bind = bind[: bind.index("void TargetRemote::configure_wake_program")]
        self.assertIn("address[ESP_BD_ADDR_LEN - 1 - index]", bind)
        self.assertIn("Bound the wake packet to target", bind)
        connect = source[source.index("case ESP_GATTS_CONNECT_EVT") :]
        connect = connect[: connect.index("case ESP_GATTS_DISCONNECT_EVT")]
        self.assertIn("bind_target_address_(param->connect.remote_bda)", connect)
        self.assertIn("bind_target_address_(saved_target_name.address)", source)

    def test_xgimi_pairing_identity_is_set_before_controller_initialisation(self):
        config = (ROOT / "components/esp32_ble/__init__.py").read_text()
        header = (ROOT / "components/esp32_ble/ble.h").read_text()
        source = (ROOT / "components/esp32_ble/ble.cpp").read_text()

        self.assertIn('CONF_BT_ADDRESS = "bt_address"', config)
        self.assertIn("var.set_bt_address(*octets)", config)
        self.assertIn("void set_bt_address(uint8_t a", header)
        set_address = source.index("esp_iface_mac_addr_set(this->bt_address_, ESP_MAC_BT)")
        initialise = source.index("esp_bt_controller_init(&cfg)")
        self.assertLess(set_address, initialise)
        self.assertIn("Bluetooth identity %02X:%02X:%02X:%02X:%02X:%02X", source)

    def test_target_hid_ready_requires_real_subscriptions(self):
        header = (ROOT / "components/target_remote/target_remote.h").read_text()
        source = (ROOT / "components/target_remote/target_remote.cpp").read_text()

        self.assertIn("bool is_hid_ready() const", header)
        self.assertIn("this->is_keyboard_subscribed()", header)
        self.assertIn("this->is_consumer_subscribed()", header)
        self.assertNotIn("restore_hid_subscriptions_", source)
        self.assertNotIn("Restored bonded HID notification subscriptions", source)
        self.assertIn("peer_was_bonded_on_connect_ = this->peer_is_bonded_", source)
        self.assertIn("this->peer_was_bonded_on_connect_ &&", source)
        self.assertIn("!this->fresh_key_exchange_observed_", source)
        self.assertIn("if (!this->fresh_key_exchange_observed_)", source)
        self.assertIn("this->invalidate_hid_subscription_proof_();", source)
        self.assertIn("waiting for real CCCD writes", source)
        self.assertIn("HID_SUBSCRIPTION_PREF_MAGIC = 0xD5", source)
        self.assertIn("restore_bonded_hid_subscriptions_", source)
        self.assertIn("on_notify_configuration", source)
        self.assertIn("persist_hid_subscription_state_", source)
        self.assertIn("ESP_GAP_BLE_KEY_EVT", source)
        self.assertIn("ESP_GAP_BLE_KEY_EVT", (ROOT / "components/esp32_ble/ble.cpp").read_text())
        self.assertIn("ESP_GAP_BLE_KEY_EVT", (ROOT / "components/esp32_ble/ble_event.h").read_text())
        self.assertIn("fresh_key_exchange_observed_", header)
        self.assertIn("ble_evt_type", (ROOT / "components/esp32_ble/ble_scan_result.h").read_text())
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        self.assertIn("event_type=%u", learner)
        self.assertIn("esp_hidh_dev_dump(param->open.dev, stdout)", learner)

        firmware = (ROOT / "esp32-remote.yaml").read_text()
        self.assertIn("appearance: 0x0180", firmware)
        keyboard = firmware.index("id: target_keyboard_report")
        consumer = firmware.index("id: target_consumer_report")
        self.assertLess(firmware.index("uuid: 0x2902", keyboard), firmware.index("uuid: 0x2908", keyboard))
        self.assertLess(firmware.index("uuid: 0x2902", consumer), firmware.index("uuid: 0x2908", consumer))

    def test_generic_firmware_keeps_bundled_profile_fallback(self):
        firmware = (ROOT / "esp32-remote.yaml").read_text()
        component = (ROOT / "components/esp32_remote/__init__.py").read_text()
        self.assertIn("device_name: esp32-remote", firmware)
        self.assertIn("friendly_name: ESP32 REMOTE", firmware)
        self.assertIn("ble_remote_name: ESP32 REMOTE", firmware)
        self.assertIn('default="ESP32 REMOTE"', component)
        # XGIMI assigns vendor actions such as Settings from this exact Device
        # Information identity. A generic VID/PID makes Android interpret those
        # HID usages as ordinary keyboard function keys instead.
        self.assertIn('value: [0x02, 0x0D, 0x00, 0x43, 0x38, 0x03, 0x00]', firmware)
        self.assertNotIn('value: [0x01, 0xE5, 0x02, 0x43, 0x52, 0x00, 0x01]', firmware)

    def test_runtime_ui_is_local_open_and_mutations_remain_protected(self):
        source = (ROOT / "components/esp32_remote_web/esp32_remote_web.cpp").read_text()
        config = (ROOT / "components/esp32_remote_web/__init__.py").read_text()
        ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()
        self.assertIn("X-CSRF-Token", source)
        self.assertIn("429 Too Many Requests", source)
        self.assertNotIn("handle_login_", source)
        self.assertIn("default=80", config)
        self.assertIn('role="status" aria-live="polite"', ui)

    def test_runtime_installs_remote_files_and_exposes_live_translation_state(self):
        source = (ROOT / "components/esp32_remote_web/esp32_remote_web.cpp").read_text()
        runtime = (ROOT / "components/esp32_remote/esp32_remote.cpp").read_text()
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()
        self.assertIn('uri = "/api/profiles"', source)
        self.assertIn('nvs_set_blob(handle, "runtime_cfg"', runtime)
        self.assertIn('play_action(pending, "controller")', runtime)
        self.assertIn('last_action_sequence_', runtime)
        self.assertIn('id="pairTarget"', ui)
        self.assertIn('id="unpairTarget"', ui)
        self.assertIn('id="pairController"', ui)
        self.assertIn("request_classic_input_pairing", runtime)
        self.assertIn("ESP_BT_IO_CAP_OUT", runtime)
        self.assertIn("ESP_BT_PIN_TYPE_VARIABLE", runtime)
        self.assertIn("ESP_BT_GAP_AUTH_CMPL_EVT", runtime)
        self.assertIn("classic_input_reset_bond_pending_", runtime)
        self.assertIn("classic_input_address_is_bonded_", runtime)
        self.assertIn("ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT", runtime)
        self.assertIn("Stale Classic HID universal remote bond cleared", runtime)
        self.assertIn("forget_classic_input", runtime)
        self.assertIn("classic_input_discovering", source)
        self.assertIn("pairing_code", source)
        self.assertIn('classic_input_scan_result_count_', runtime)
        self.assertIn('esp_bt_gap_get_bond_device_list', runtime)
        self.assertIn('ESP_BT_GAP_READ_REMOTE_NAME_EVT', runtime)
        self.assertIn('classic_input_recovered_bond_', runtime)
        self.assertIn('Recovered saved Classic HID universal remote bond', runtime)
        self.assertIn('Recovered the only saved Classic Bluetooth bond', runtime)
        self.assertIn('Could not persist verified %s address', learner)
        self.assertIn('HID connection failed: %s (raw %d; public %s, 0x%08X)', runtime)
        self.assertIn('classic_hidh_status_name(raw_hidh_status)', runtime)
        self.assertIn('classic_input_host_ready()', (ROOT / 'components/esp32_remote/esp32_remote.h').read_text())
        self.assertIn("Mirror the learner's proven Classic HID path", runtime)
        self.assertIn('ESP_BT_INQ_MODE_GENERAL_INQUIRY, 0x08, 0', runtime)
        self.assertIn('opening immediately', runtime)
        self.assertIn('classic_input_open_started_ms_', runtime)
        self.assertIn('millis() - this->classic_input_open_started_ms_.load() >= 20000', runtime)
        self.assertNotIn('classic_input_sdp_retry_count_', runtime)
        self.assertIn('state_json_(bool include_actions)', source)
        self.assertIn("'/api/state?actions=1'", ui)
        self.assertIn("lastRemoteState?.controller?.connected?200:1000", ui)
        self.assertIn('!this->classic_input_discovery_requested_', runtime)
        self.assertIn('ESP_BT_CONNECTABLE', runtime)
        self.assertIn('esp_bt_hid_host_set_info', runtime)
        self.assertNotIn('HARMONY_KEYBOARD_DESCRIPTOR_HEX', runtime)
        self.assertIn("magic_v4[8] = {'E', '3', '2', 'R', 'C', '0', '4', 0}", runtime)
        self.assertNotIn('magic_v1', runtime)
        self.assertNotIn('magic_v2', runtime)
        self.assertNotIn('magic_v3', runtime)
        self.assertIn('classic_input_descriptor_seed_pending_', runtime)
        self.assertIn('live SDP will be skipped', runtime)
        self.assertIn('Booted into exclusive controller-pairing mode', runtime)
        self.assertIn('with live SDP (exclusive pairing mode)', runtime)
        self.assertIn('Universal-remote bond complete; restarting into normal runtime', runtime)
        self.assertIn('set_runtime_enabled(false)', runtime)
        ble_server = (ROOT / 'components/esp32_ble_server/ble_server.cpp').read_text()
        self.assertIn('if (!this->runtime_enabled_)', ble_server)
        self.assertIn('esp_bt_gap_get_cod_major_dev', runtime)
        self.assertIn('ESP_BT_COD_MINOR_PERIPHERAL_KEYBOARD', runtime)
        self.assertIn('unnamed Bluetooth keyboard', runtime)
        self.assertIn('controller.hid?.descriptor', ui)
        xgimi = (ROOT / 'components/target_remote/target_remote.cpp').read_text()
        self.assertIn('Target BLE client disconnected for Classic controller pairing; preserving observed Power', xgimi)
        self.assertIn('target_ble_resume_pending_', (ROOT / 'components/target_remote/target_remote.h').read_text())
        self.assertNotIn('ESP_BT_GENERAL_DISCOVERABLE', runtime)
        runtime_codegen = (ROOT / "components/esp32_remote/__init__.py").read_text()
        self.assertIn('add_idf_sdkconfig_option("CONFIG_BT_HID_ENABLED", True)', runtime_codegen)
        self.assertIn('add_idf_sdkconfig_option("CONFIG_BT_HID_HOST_ENABLED", True)', runtime_codegen)
        self.assertIn('esp32_ble.register_bt_gap_event_handler(ble, var)', runtime_codegen)
        self.assertNotIn('if classic_input_enabled:\n        add_idf_sdkconfig_option', runtime_codegen)

    def test_learner_automatically_correlates_power_advertiser(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        self.assertIn("evaluate_wake_candidate_", source)
        self.assertIn("Power-on behaviour learned", ui)
        self.assertNotIn('id="wakePeer"', ui)
        self.assertIn("r.status===403&&!authRetried", ui)
        self.assertIn(
            "advertisements_.size() < MAX_RETAINED_ADVERTISEMENTS", source
        )
        self.assertIn("active?500:1500", ui)

    def test_learner_captures_power_only_from_the_selected_original_remote(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        self.assertIn('"power-sequence-start"', source)
        self.assertIn('"power-sequence-stop"', source)
        self.assertIn("void ESP32RemoteConfig::finish_power_sequence_()", source)
        self.assertIn("candidate.address == this->wake_capture_address_", source)
        self.assertIn("Restrict Power On", source)
        self.assertIn("this->completed_press_count_ = 10", source)
        self.assertIn("wake_candidate_options_", source)
        self.assertIn("select_wake_candidate_", source)
        self.assertIn('"wake-candidate-select"', source)
        self.assertIn("wake_capture_address_", source)
        self.assertNotIn("known_xgimi_advertisement", source)
        self.assertIn("Start learning", ui)
        self.assertIn("Finish learning", ui)
        self.assertIn("POWER_CAPTURE_WINDOW_MS = 11000", source)
        self.assertIn("Finishing Power capture after the displayed tenth second", source)
        self.assertIn("power_sequence_elapsed_ms", source)
        self.assertIn("Math.floor(Number(merged.power_sequence_elapsed_ms||0)/1000)", ui)
        self.assertIn('id="powerHeading" hidden>Power On', ui)
        self.assertIn("Learning window", ui)
        self.assertIn("Signals found", ui)
        self.assertIn("Power On is not known", ui)
        self.assertIn("Pair the original remote to the target device, then turn it off at the wall", ui)
        self.assertIn("s.compact?applyCompact(s):apply(s)", ui)
        self.assertNotIn("queueMicrotask(()=>loadState().catch(()=>{}))", ui)
        self.assertNotIn("More than one signal may match", ui)
        self.assertNotIn("wakeCandidateSignature", ui)
        self.assertNotIn("Likely original remote", ui)
        self.assertIn("Use Captured Signal", ui)
        self.assertIn("powerEvidenceText", ui)
        self.assertNotIn("no additional learning is required", ui)
        self.assertIn("post('known-target',{target_id:'xgimi_titan_noir'})", ui)
        self.assertNotIn("Start next press", ui)
        self.assertNotIn("Stop press", ui)
        self.assertNotIn("Power advertiser MAC:", ui)
        self.assertIn("fillDevices('peer',items,captureRole==='target'?s.wake_address:'')", ui)
        self.assertIn("best_advertisements >= second_advertisements * 3", source)
        self.assertIn("current_press_id_ = 0", source)
        self.assertNotIn("power_sequence_started_ms_", source)
        self.assertIn("found->last_seen_ms = now", source)
        finish = source[source.index("void ESP32RemoteConfig::finish_power_sequence_()") :]
        finish = finish[: finish.index("void ESP32RemoteConfig::evaluate_wake_candidate_()")]
        unlock = finish.index("if (this->tracker_ != nullptr)")
        self.assertLess(finish.index("sequence_complete = true"), unlock)
        self.assertLess(
            finish.index("this->tracker_->stop_scan()"),
            finish.rindex("std::lock_guard<std::mutex> lock"),
        )
        self.assertIn("if (!this->wake_address_.empty())", finish)

    def test_setup_feedback_pairing_and_complete_configuration_are_durable(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        header = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.h"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        bridge_ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()
        yaml = (ROOT / "esp32-remote.yaml").read_text()

        self.assertNotIn("How would you like to set it up?", ui)
        role_copy = ui[ui.index("function updateRoleCopy") : ui.index("function markDirty")]
        self.assertNotIn("prepareStatus.hidden=true", role_copy)
        self.assertIn("powerFeedbackOverride", ui)
        self.assertIn("applyDurableFeedback", ui)
        self.assertIn("peerOptionsSignature", ui)
        self.assertIn("if(signature===peerOptionsSignature)return", ui)

        self.assertIn("kind:'configuration'", ui)
        self.assertIn("original_device_remote:target", ui)
        self.assertIn("universal_remote:controller", ui)
        complete_configuration = ui[
            ui.index("function completeConfiguration") :
            ui.index("function downloadJson")
        ]
        self.assertNotIn("target_device", complete_configuration)
        self.assertIn("validateImportedController", ui)
        self.assertIn('id="exportButton" onclick="exportConfiguration()" hidden>Download</button>', ui)
        self.assertIn('id="doneButton" onclick="finishConfiguration()" hidden>Exit to Web Remote</button>', ui)
        self.assertIn('id="steps"', ui)
        self.assertNotIn('id="steps"', bridge_ui)
        self.assertIn("journeyStepKey", ui)
        self.assertIn("journeyStepKey", bridge_ui)
        self.assertIn("installConfiguration(false)", ui)
        self.assertIn("pairAfterInstallKey", bridge_ui)

        self.assertIn("set_target_device_address", header)
        self.assertIn("refresh_target_device_bond_state_", source)
        state_json = source[source.index("std::string ESP32RemoteConfig::state_json_()") :]
        self.assertNotIn("esp_ble_get_bond_device_list", state_json)
        self.assertIn('\\"target_device_bonded\\"', source)
        self.assertNotIn("clear_target_ble_bonds_for_bridge_", source)
        self.assertNotIn("target_device_address:", yaml)

        runtime_codegen = (ROOT / "components/esp32_remote/__init__.py").read_text()
        radio = (ROOT / "components/target_remote/target_remote.cpp").read_text()
        self.assertIn("register_gattc_event_handler(ble, var)", runtime_codegen)
        self.assertIn("esp_ble_gattc_search_service", radio)
        self.assertIn("DEVICE_NAME_CHARACTERISTIC_UUID = 0x2A00", radio)
        self.assertIn("persist_target_name_", radio)
        self.assertIn("bind_target_address_(saved_target_name.address)", radio)

    def test_learner_stops_scanning_for_hid_pairing_and_reports_failures(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        header = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.h"
        ).read_text()
        codegen = (
            ROOT / "components/esp32_remote_config/__init__.py"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        self.assertIn("set_tracker", codegen)
        self.assertIn("tracker_->stop_scan()", source)
        self.assertIn("tracker_->set_scan_continuous(true)", source)
        self.assertIn("tracker_->start_scan()", source)
        self.assertIn("pairing_gatt_status_", header)
        self.assertIn('id="pairButton"', ui)
        self.assertIn("s.pair_error", ui)
        self.assertIn("hold Back + Home within 10 cm", ui)
        self.assertNotIn("hidStatus.textContent=e.message", ui)
        self.assertIn("setHidFeedback(e.message)", ui)
        self.assertIn("Remote confirmed", ui)
        self.assertIn("will reconnect when needed", ui)
        self.assertIn("hidNext.disabled=!s.hid_pair_complete", ui)
        self.assertIn("this->hid_pair_complete_ = false", source)
        self.assertIn("An open HID transport is not proof that input reports are usable", source)
        self.assertIn("this->hid_pair_complete_ = false", source)
        self.assertIn("Press any button once to confirm that it works", ui)
        self.assertIn("const compact=page>=1||guided.running", ui)
        self.assertIn('compact_response = ok;', source)
        self.assertIn('\\\"pairing_elapsed_ms\\\"', source)
        self.assertIn("service_pending_bond_removal_", source)
        self.assertIn("Some battery BLE remotes send the key-down report", source)
        self.assertIn("this->infer_guided_release_locked_();", source)
        self.assertIn("this->guided_intermediate_release_seen_ = true", source)
        self.assertIn("this->current_reports_.back().inferred = true", source)
        self.assertIn("pair_forget_pending_", header)
        self.assertIn("asynchronous HID close callback", source)
        self.assertIn("hid_reconnect_pending_", source)
        self.assertIn("hid_pair_complete_", header)
        self.assertIn("Treat Pair for that same peer as an idempotent", source)
        self.assertIn("esp_hidh_dev_bda_get", source)
        self.assertIn("form_url_decode(address)", source)
        self.assertIn("char address[64]", source)
        self.assertIn("ble_->is_active()", source)
        self.assertIn("hidh_init_task_", source)
        self.assertIn("err == ESP_OK", source)
        self.assertNotIn("err == ESP_OK || err == ESP_ERR_INVALID_STATE", source)
        self.assertIn("service_failed_pair_cleanup_", source)
        self.assertIn("esp_hidh_dev_free_inner(device)", source)
        self.assertIn("raw_hidh_status == ESP_HIDH_ERR_SDP", source)
        self.assertIn("Restart the Harmony Hub", source)
        self.assertIn("live SDP can be retried", source)

    def test_learner_guides_one_editable_command_pass(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        self.assertIn("<strong>Commands</strong>", ui)
        self.assertIn("Add Command", ui)
        self.assertIn("deleteLabel='Delete '+item.name", ui)
        self.assertIn("defaultButtons", ui)
        self.assertIn("function variantsFor(){return['short']}", ui)
        self.assertIn("Press this command on the original remote", ui)
        self.assertNotIn("Short command", ui)
        self.assertNotIn("Long command", ui)
        self.assertIn("guided-trial-start", ui)
        self.assertIn("guided-trial-start", source)
        self.assertIn("is_release_report", source)
        self.assertIn("held_ms < 800", source)
        self.assertIn("guided_intermediate_release_seen_", source)
        self.assertIn("guided_long_signal_seen_", source)
        self.assertIn("guided_report_differs_from_short_locked_", source)
        self.assertIn("guided_release_requested_", source)
        self.assertIn("guided_deferred_complete_ms_", source)
        self.assertIn("infer_guided_release_locked_", source)
        self.assertIn("guided_last_report_ms_ >= 500", source)
        self.assertIn("guided_press_started_ms_ >= 2000", source)
        self.assertIn("guided_last_report_ms_ >= 600", source)
        self.assertIn("long_release_missing", source)
        self.assertIn("event.inferred", source)
        self.assertIn("Button received. Finishing…", ui)
        self.assertIn("Preserve that first sequence", source)
        self.assertIn("guided_trial_complete", source)
        self.assertIn("trial-cancel", source)

    def test_learner_prepares_recognised_bundled_profile_actions(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        codegen = (
            ROOT / "components/esp32_remote_config/__init__.py"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        firmware = (ROOT / "esp32-remote.yaml").read_text()
        profile = json.loads(
            (ROOT / "profiles/xgimi-titan-noir.profile.json").read_text()
        )
        expected_order = [
            "mute", "shortcut_1", "shortcut_2", "shortcut_3",
            "shortcut_4", "autofocus", "manual_focus", "picture", "input", "cursor_up",
            "cursor_down", "cursor_left", "cursor_right", "cursor_enter",
            "back", "settings_menu", "game_menu", "home", "volume_down", "volume_up",
        ]
        self.assertEqual(profile["name"], "XGIMI Titan Noir")
        self.assertEqual(profile["action_order"], expected_order)
        self.assertEqual([action["id"] for action in profile["actions"] if action["id"] in expected_order], expected_order)
        self.assertNotIn("power", profile["action_order"])
        self.assertTrue(all([variant["id"] for variant in action["variants"]] == ["short"] for action in profile["actions"]))
        expected_names = {
            action_id: " ".join(word.capitalize() for word in action_id.split("_"))
            for action_id in expected_order
        }
        expected_names["autofocus"] = "Autofocus"
        for action in profile["actions"]:
            self.assertEqual(action["name"], expected_names[action["id"]])
            for variant in action["variants"]:
                self.assertEqual(variant["name"], expected_names[action["id"]])
        self.assertIn("known_profiles:", firmware)
        self.assertIn("xgimi-titan-noir.profile.json", firmware)
        self.assertIn("add_known_profile", codegen)
        self.assertIn('for variant_id in ("short", "long")', codegen)
        self.assertIn("prepared_trials", codegen)
        self.assertNotIn("json.dumps(prepared_trials", codegen)
        self.assertIn('"[]",', codegen)
        self.assertNotIn("add_known_trial(", codegen)
        self.assertNotIn("add_known_trial_event", codegen)
        self.assertIn("prepared_trials_json", source)
        self.assertIn("httpd_resp_send_chunk(req, prepared + 1", source)
        self.assertIn("identify_known_profile_locked_", source)
        self.assertIn("known_profile_id", source)

    def test_profiles_share_one_portable_export_format(self):
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        codegen = (ROOT / "components/esp32_remote_config/__init__.py").read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        bridge_ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()

        self.assertIn("profile_json", learner)
        self.assertIn("json.dumps(profile, separators=", codegen)
        self.assertIn("kind:universal?'input':'target'", ui)
        self.assertIn("function portableProfile", ui)
        self.assertIn("target?.kind==='target'", bridge_ui)
        self.assertIn("controller?.kind==='input'", bridge_ui)

    def test_new_target_flow_captures_pairing_mode_evidence(self):
        source = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        header = (ROOT / "components/esp32_remote_config/esp32_remote_config.h").read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn('value="upload"', ui)
        self.assertIn('value="select" checked', ui)
        self.assertIn("Upload existing configuration", ui)
        self.assertIn("Choose a nearby original remote", ui)
        self.assertIn('id="originalPeerFilter" type="search"', ui)
        self.assertIn('id="originalShowUnnamed" type="checkbox"', ui)
        self.assertIn("No pairing has been attempted", ui)
        self.assertIn("selectedOriginalKey", ui)
        self.assertIn("prepareSelectedOriginalRemote", ui)
        self.assertIn("name==='XGIMI RC'||address.startsWith('60:68:32:')", ui)
        self.assertIn("await post('known-target',{target_id:'xgimi_titan_noir'})", ui)
        self.assertIn("if(isXgimiOriginalRemote(selectedOriginalRemote))", ui)
        self.assertIn("if(!originalPairingCapturePrepared)await post('capture-reset')", ui)
        self.assertIn("await post('capture-role',{role:'target'});captureRole='target';updateRoleCopy();await navigateStep(destination??1)", ui)
        self.assertNotIn("Upload a saved universal remote", ui)
        self.assertNotIn("importControllerCapture", ui)
        self.assertIn("downloadRemoteButton.hidden=true", ui)
        self.assertIn("pairing-signal-start", source)
        self.assertIn("pairing-signal-stop", source)
        self.assertIn("pairing_capture", source)
        self.assertIn("pairing_advertisements_.reserve(12)", source)
        self.assertIn("pairing_signal_capture_active_", header)
        self.assertNotIn("Learn the pairing request", ui)
        self.assertIn("originalPairingCapturePrepared=true", ui)
        self.assertIn('id="commandSummaryTitle"', ui)
        self.assertIn("commands learned'", ui)
        self.assertIn("restoreOriginalRemoteCommands", ui)
        self.assertIn("showStoredOriginalRemote", ui)
        self.assertIn("Relearn commands", ui)
        self.assertIn("applyKnownProfile", ui)
        bundled_flow = ui[ui.index("if(isXgimiOriginalRemote(selectedOriginalRemote))") :]
        bundled_flow = bundled_flow[: bundled_flow.index("return}") + len("return}")]
        self.assertIn("stageKnownTarget(await post('known-target'", bundled_flow)
        self.assertIn("localStorage.setItem(stagedTargetKey,JSON.stringify(bundle))", ui)
        self.assertIn("await navigateStep(destination??nextIncompleteJourneyStep())", bundled_flow)
        self.assertNotIn("go(1)", bundled_flow)
        self.assertNotIn("go(2)", bundled_flow)

    def test_learner_uses_canonical_action_ids_and_compact_guided_polling(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        bridge_ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()
        self.assertIn("'cursor_up'", ui)
        self.assertIn("'volume_up'", ui)
        self.assertNotIn("['cursor_up','Up']", ui)
        self.assertIn("/api/guided-state", source)
        self.assertIn("/api/guided-state", ui)
        self.assertIn("compact_response ? guided_state_handler_", source)
        self.assertIn("\\\"compact\\\":true", source)
        self.assertIn("AbortController", ui)
        self.assertIn("Retry command", ui)
        self.assertIn("page>=1", ui)
        self.assertIn("Learn Outstanding", ui)
        self.assertNotIn("Capture short command", ui)
        self.assertNotIn("Capture long command", ui)
        self.assertIn("completion-mark", ui)
        self.assertIn("delete-icon", ui)
        self.assertIn("command-icon", ui)
        self.assertNotIn("short-icon", ui)
        self.assertNotIn("long-icon", ui)
        self.assertNotIn("redo-actions", ui)
        self.assertIn("learn.dataset.tooltipText=label", ui)
        self.assertIn("remove.dataset.tooltipText=deleteLabel", ui)
        self.assertIn("renderButtons(true)", ui)
        self.assertIn("requestAnimationFrame", ui)
        self.assertIn("if(guided.finished&&!guided.running)captureTarget.textContent", ui)
        self.assertIn("outstandingTasks", ui)
        self.assertNotIn("Hold until the two-second window completes", ui)
        self.assertIn("completed the command automatically", ui)
        self.assertIn("httpd_resp_send_chunk", source)
        self.assertIn("capture-name", source)
        self.assertIn("capture-role", source)
        self.assertIn("capture-reset", source)
        self.assertIn("capture-order", source)
        self.assertIn("mapping-target", source)
        self.assertIn("capture_action_order_", source)
        self.assertIn('id="targetCaptureFile"', ui)
        self.assertIn("importTargetCapture", ui)
        self.assertIn("file.text()", ui)
        self.assertNotIn("The XGIMI Titan Noir original device remote is ready to use", ui)
        self.assertIn("Choose a nearby original remote", ui)
        self.assertIn("Upload existing configuration", ui)
        self.assertNotIn("The original XGIMI RC remote is already included.", ui)
        self.assertNotIn("ESP32 REMOTE will guide you through power, pairing and every command.", ui)
        self.assertNotIn('id="targetImportDisclosure"', ui)
        self.assertIn("targetImportVerified", ui)
        self.assertIn("targetFileSelected", ui)
        self.assertIn("if(!targetFileSelected||!targetImportVerified)", ui)
        self.assertIn("Choose a valid ESP32 REMOTE configuration before continuing.", ui)
        self.assertIn("capture_export_ready", source)
        self.assertIn("409 Conflict", source)
        self.assertIn("std::move(this->current_reports_)", source)
        self.assertIn('id="downloadConfigurationButton" onclick="downloadConfiguration()">Download Configuration</button>', ui)
        self.assertNotIn("Download private capture", ui)
        self.assertIn('id="doneButton" onclick="finishConfiguration()"', ui)
        self.assertIn('id="originalChoiceSummary" hidden', ui)
        self.assertIn('id="commandSummary" hidden', ui)
        self.assertIn("summaryVisible=complete&&!commandEditorOpen", ui)
        self.assertIn("peerPickerRegion.hidden=!control||paired", ui)
        self.assertIn('id="reviewHeading" hidden>Summary</h2>', ui)
        self.assertNotIn('Finish will restart ESP32 REMOTE and open the web remote.', ui)
        self.assertNotIn('Finish restarts ESP32 REMOTE and opens the web remote.', ui)
        self.assertIn('Clear all configuration and start again.', ui)
        self.assertGreater(ui.index('id="resetButton"'), ui.index('id="reviewHeading"'))
        self.assertLess(ui.index('id="resetButton"'), ui.index('id="captureAnotherButton"'))
        self.assertIn('id="captureAnotherButton" onclick="finishConfiguration()">Exit to Web Remote</button>', ui)
        self.assertIn("button.disabled=index!==4&&index>current", ui)
        self.assertIn("if(index===4){await navigateStep(4);return}", ui)
        self.assertIn("if(!complete){await returnToBridge();return}", ui)
        self.assertNotIn("Complete the first four steps before continuing.", ui)
        self.assertIn("const raw=['power_on','power_off']", ui)
        self.assertIn('std::strcmp(action, "power-sequence-cancel")', source)
        self.assertNotIn('id="powerCancel"', ui)
        self.assertNotIn('id="undoNotice"', ui)
        self.assertNotIn("function undoLastRemoval()", ui)
        self.assertIn("option.setAttribute('aria-selected'", ui)
        self.assertIn("event.key==='ArrowDown'", ui)
        self.assertIn("button.primary:not(:disabled):hover{background:#165f9e", ui)
        self.assertIn('class="row pair-actions"', ui)
        self.assertIn('.pair-actions .primary{flex:2}', ui)
        self.assertIn('.pair-actions .danger{flex:1}', ui)
        self.assertIn('.summary-reset{margin-top:24px}', ui)
        self.assertNotIn('.summary-reset{margin-top:24px;padding-top:', ui)
        self.assertIn('class="row compact-action-row"', ui)
        self.assertIn("stepNames=['Original Remote','Power On','Commands','Universal Remote','Summary']", ui)
        self.assertNotIn(".step::before", ui)
        self.assertIn(".steps{display:grid;grid-template-columns:repeat(5,minmax(0,1fr));gap:8px;margin:16px 0}", ui)
        self.assertNotIn(".step::after", ui)
        self.assertIn(".step.complete{color:var(--text)}", ui)
        self.assertIn(".step:disabled{opacity:.5}", ui)
        self.assertIn("button.textContent=name", ui)
        self.assertNotIn("button.innerHTML='<span>'+(index+1)", ui)
        self.assertIn("go(initialPage,false)", ui)
        self.assertIn("installConfiguration(false)", ui)
        self.assertNotIn("Install and return to controls", ui)
        self.assertIn("All commands mapped", ui)
        self.assertIn("control?(guided.hasRun?'Remap Commands':'Map Commands'):guided.hasRun?'Relearn Commands':'Learn Commands'", ui)
        self.assertNotIn("Review the result, or choose a command to capture again.", ui)
        self.assertNotIn("This step is ready to review.", ui)
        self.assertIn('id="modeOverlay"', ui)
        self.assertNotIn("Returning to controls", ui)
        self.assertNotIn("Are you sure? Unsaved configuration will be lost.", ui)
        self.assertIn("localStorage.setItem(stagedTargetKey", ui)
        self.assertIn("localStorage.setItem(stagedControllerKey", ui)
        self.assertIn("response.ok", ui)
        self.assertIn("URL.createObjectURL", ui)
        self.assertIn("boot_id_", source)
        self.assertIn('\\\"boot_id\\\"', source)
        self.assertIn("sessionStorage", ui)
        self.assertIn("sessionStorage.setItem(bootKey,s.boot_id);location.reload();return", ui)
        self.assertIn('id="restartAlert"', ui)
        self.assertIn('onclick="dismissRestartAlert()">Dismiss</button>', ui)
        self.assertIn("dismissedFaultBootKey='esp32_remote.dismissed-fault-boot'", ui)
        self.assertIn("localStorage.setItem(dismissedFaultBootKey,faultBoot)", ui)
        self.assertIn("localStorage.getItem(dismissedFaultBootKey)!==s.boot_id", ui)
        self.assertIn("Firmware fault detected", ui)
        self.assertNotIn("Harmony tips", ui)
        self.assertNotIn('id="universalPairingAdvice"', ui)
        self.assertIn('id="universalPairingTip" class="section-intro pairing-tip" hidden', ui)
        self.assertIn("Tip: Use the Windows PC device profile for Harmony Hub.", ui)
        self.assertIn('class="section-intro pairing-tip"', ui)
        self.assertIn("'esp32-remote-'+fileSlug(originalName)+'-'+fileSlug(universalName)+'.json'", ui)
        self.assertIn("universalPairingTip.hidden=!control||paired", ui)
        self.assertIn("function selectedPairingPeer(s=last)", ui)
        self.assertIn(
            "const selection=selectedPairingPeer(s)||identity.address&&identity", ui
        )
        self.assertIn(
            "pairButton.disabled=pending||paired||pairing||open||!selection", ui
        )
        self.assertIn("choosePeerDevice(address,transport,item.name||'',true)", ui)
        self.assertIn("if(pairImmediately){await pair();return}", ui)
        self.assertIn("const selection=selectedPairingPeer(last)", ui)
        self.assertIn("option.dataset.transport=savedTransport", ui)
        self.assertNotIn("Put the universal remote into pairing mode, then select it from the list.", ui)
        self.assertIn(
            "n===2&&(explicitStep===2||explicitStep===3)?explicitStep:setupStage()",
            ui,
        )
        self.assertIn("localStorage.setItem(journeyStepKey,'3')", ui)
        self.assertIn("captureRole='target';universalFlowOpened=false", ui)
        self.assertIn("mappingWarning.hidden=true;go(2,false);return", ui)
        self.assertIn("localMappingTargetState", ui)
        self.assertIn("if(s.ack!==true)", ui)
        self.assertIn("acknowledgement_response = ok", source)
        self.assertIn('httpd_resp_sendstr(req, "{\\"ack\\":true}")', source)

    def test_controller_mapping_exposes_desired_power_commands(self):
        runtime = (ROOT / "components/esp32_remote/esp32_remote.cpp").read_text()
        learner = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        source = learner
        bridge_ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()

        self.assertIn('push_back("power_on")', learner)
        self.assertIn('push_back("power_off")', learner)
        self.assertNotIn('push_back("power")', learner)
        self.assertIn("function variantsFor(){return['short']}", ui)
        self.assertIn("task.targetId==='power_on'||task.targetId==='power_off'", ui)
        self.assertNotIn("including separate Power On and Power Off commands", ui)
        self.assertIn("value==='power'?['power_on','power_off']", ui)
        self.assertIn("manual_focus", ui)
        self.assertIn("settings_menu", ui)
        self.assertIn("game_menu", ui)
        self.assertIn("xgimiCommandOrder", bridge_ui)
        self.assertNotIn("'focus:short':'autofocus'", bridge_ui)
        self.assertNotIn("'settings:long':'game_menu'", bridge_ui)
        self.assertNotIn("xgimiLegacyCommands", bridge_ui)
        self.assertIn("b.textContent=command.name", bridge_ui)
        self.assertIn("suppliedName&&suppliedName!==action?suppliedName:title(id)", bridge_ui)
        self.assertIn("buildRemote(r.actions,r.id)", bridge_ui)
        self.assertIn("profile.action_order", bridge_ui)
        self.assertIn("learn.textContent=conflict?'!':done?'✓':'•'", ui)
        self.assertIn(".delete-icon{grid-column:4;color", ui)
        self.assertIn("clearLabel='Clear '+item.name", ui)
        self.assertIn("clearedMappingActions.add(targetActionForRow(item))", ui)
        self.assertIn("buttonTotal.textContent=control?(total-outstanding)+' mapped, '+outstanding+' unmapped'", ui)
        self.assertNotIn(".gesture-choice", ui)
        self.assertIn("guided.completed.has('short:'+item.id)", ui)
        self.assertNotIn("Short commands complete", ui)
        self.assertNotIn("Begin long commands", ui)
        self.assertIn('pending == "@power_on"', runtime)
        self.assertIn('pending == "@power_off"', runtime)
        self.assertIn('binding.target_action == "@power_on"', runtime)
        self.assertIn("target_action||''", bridge_ui)
        self.assertIn("targetAction='@'+label", bridge_ui)
        self.assertIn("captureRole==='control'?'short':task.variant", ui)
        self.assertIn("target_action:targetAction(task)", ui)
        self.assertIn("function title(id)", ui)
        self.assertIn("return{id,name:item.name}", ui)
        self.assertIn("const enteredNames=new Map", ui)
        self.assertIn("taskCommandName(task)", ui)
        self.assertNotIn("'Waiting for '+title(task.id)", ui)
        self.assertIn("if(targetId==='power_on')return'Power On'", ui)
        self.assertIn("if(targetId==='power_off')return'Power Off'", ui)
        self.assertIn("try{updateGuidedPrompt();await post('guided-trial-start'", ui)
        self.assertIn("request_power_on", runtime)
        self.assertIn("request_immediate_power_off", runtime)
        self.assertIn("start_power_on_command_queue_", runtime)
        self.assertIn("clear_power_on_command_queue_", runtime)
        self.assertIn("service_power_on_command_queue_", runtime)
        self.assertIn("MAX_QUEUED_ACTIONS = 32", runtime)
        self.assertIn("magic_v5", runtime)
        self.assertIn("runtime_v5", runtime)
        self.assertIn('id="powerOnCommandDelay" type="number"', ui)
        self.assertIn("command_queue_after_on_ms", ui)
        self.assertIn("u16(powerCommandDelayMs(target))", bridge_ui)
        self.assertIn("67,48,53,0", bridge_ui)
        self.assertNotIn("Preparing the universal-remote mapping step", ui)
        self.assertNotIn("do not use the activity Off/Power control", ui)
        self.assertIn("No button received", ui)
        self.assertIn("Put the original remote into pairing mode", ui)
        self.assertIn("Remap Commands", ui)
        self.assertIn("Map Commands", ui)
        self.assertIn("Find nearby remotes", ui)
        self.assertIn('onclick="pair()" disabled>Pair</button>', ui)
        self.assertNotIn('Saved filename:', ui)
        self.assertIn('onclick="backFromPair()"', ui)
        self.assertIn("await post('capture-role',{role:'target'})", ui)
        self.assertIn("Pair the original remote to learn or replace its commands.", ui)
        self.assertNotIn("Pair the original remote if you want to learn or replace its commands.", ui)
        self.assertIn("Pair the universal remote to map its buttons to commands.", ui)
        self.assertNotIn("Map universal remote buttons to original remote commands.", ui)
        self.assertNotIn("Map one universal remote button to each original remote command.", ui)
        self.assertIn("validateUniversalMappings", ui)
        self.assertIn("same universal remote command", ui)
        self.assertIn('id="mappingWarning" role="alert"', ui)
        self.assertIn("showMappingConflicts", ui)
        self.assertIn("mappingConflicts.get(item.id)", ui)
        self.assertIn("if(conflict)row.classList.add('conflict')", ui)
        self.assertIn("Reassign the highlighted commands", ui)
        self.assertIn('onclick="reviewCapture()"', ui)
        self.assertIn("refreshMappingWarnings", ui)
        self.assertNotIn("Checking universal remote assignments", ui)
        self.assertIn("currentCapture(false)", ui)
        self.assertIn("updateReviewAvailability", ui)
        self.assertIn("this->trials_.erase(", learner)
        self.assertIn("trial.target_action == this->current_target_action_", learner)
        self.assertLess(
            learner.index("this->trials_.erase(", learner.index("void ESP32RemoteConfig::finish_trial_locked_")),
            learner.index("this->trials_.push_back(", learner.index("void ESP32RemoteConfig::finish_trial_locked_")),
        )
        self.assertNotIn("Upload a saved universal remote", ui)
        self.assertNotIn("importControllerCapture", ui)
        self.assertIn("mappingConflictDetails", ui)
        self.assertNotIn("canonicalUniversalInput", ui)
        self.assertNotIn("mergeControllerCapture", ui)
        self.assertNotIn("importedReplacementKeys", ui)
        self.assertNotIn("rememberImportedReplacement", ui)
        self.assertNotIn("Recapture only:", ui)
        self.assertNotIn("Use bundled XGIMI Titan Noir", ui)
        self.assertIn("showRemoteFilename", ui)
        self.assertIn("suggestedRemoteName", ui)
        self.assertNotIn("function prefixedRemoteName", ui)
        self.assertIn("option.dataset.name", ui)
        self.assertIn("post('pair',{address:value,transport,name})", ui)

        target = json.loads((ROOT / "profiles/xgimi-titan-noir.profile.json").read_text())
        self.assertEqual(
            target["action_order"],
            [
                "mute", "shortcut_1", "shortcut_2", "shortcut_3",
                "shortcut_4", "autofocus", "manual_focus", "picture", "input", "cursor_up",
                "cursor_down", "cursor_left", "cursor_right", "cursor_enter",
                "back", "settings_menu", "game_menu", "home", "volume_down", "volume_up",
            ],
        )

        self.assertIn("for (const auto &action : this->capture_action_order_)", learner)
        self.assertIn("this->set_capture_name_(name)", source)
        self.assertIn("filename_slug(self->capture_name_)", source)
        self.assertIn("configuredName!==last.capture_name", ui)
        self.assertIn("await post('capture-name',{name:configuredName})", ui)
        self.assertIn('filename=\\\"', source)
        self.assertNotIn("capture_json_()", source)
        self.assertIn("minimum_free_heap", source)

    def test_commands_and_mapping_steps_keep_separate_ui_models(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn(
            "async function backFromCombinedStage(){await leaveGuidedCapture();if(!await persistCurrentPage())return;if(captureRole==='target'){await navigateStep(1);return}await navigateStep(2)}",
            ui,
        )
        self.assertIn("async function persistCurrentPage()", ui)
        self.assertIn("restoreOriginalRemoteCommands();go(2,false)", ui)
        self.assertIn('<button onclick="navigateStep(3)">Back</button>', ui)
        self.assertNotIn("go(reviewBackPage())", ui)
        self.assertIn("mappingWarning.hidden=true;go(2,false);return", ui)
        self.assertIn(
            "if(existing&&!commandEditorDirty){commandEditorOpen=false;mappingWarning.hidden=true;await navigateStep(3);return}",
            ui,
        )
        self.assertIn("if(page!==2||!commandEditorDirty)return true", ui)
        self.assertIn("commandEditorOpen=true;commandEditorDirty=false;mappingWarning.hidden=true", ui)
        self.assertIn("commandEditorDirty=true;markDirty()", ui)
        self.assertIn(
            "targetName=target?storedOriginalRemoteName(target):''",
            ui,
        )
        self.assertIn(
            "originalOrder.length+(originalOrder.includes('power_off')?0:1)",
            ui,
        )
        self.assertIn(
            "mappedCount=validMappedActions(controller,targetBundleId(target)).size",
            ui,
        )
        self.assertNotIn("mappedCount=guided.completed.size||", ui)
        self.assertIn("JSON.parse(text)?.error", ui)
        self.assertNotIn(
            "ESP32 REMOTE could not load the original remote commands for mapping.",
            ui,
        )

    def test_page_navigation_keeps_controls_mounted(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn("button.onclick=()=>commitAndNavigate(index)", ui)
        self.assertIn(
            "async function commitAndNavigate(index){await leaveGuidedCapture();if(index===4){await navigateStep(4);return}if(!await persistCurrentPage())return;let current=setupStage()",
            ui,
        )
        self.assertIn("if(current===0)await beginCapture()", ui)
        self.assertIn("else if(current===1)await continueAfterWake()", ui)
        self.assertIn("else await reviewCapture()", ui)
        self.assertIn(
            "beginCaptureButton=document.getElementById('beginCaptureButton')",
            ui,
        )
        self.assertIn(
            "for(const navigation of navigationRows)if(navigation){navigation.hidden=true;pageNavigation.append(navigation)}",
            ui,
        )
        self.assertIn(
            "for(const row of navigationRows)if(row)row.hidden=row!==navigation",
            ui,
        )
        self.assertNotIn("pageNavigation.replaceChildren", ui)

    def test_pairing_scan_uses_compact_state_with_device_candidates(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        guided = source[source.index("std::string ESP32RemoteConfig::guided_state_json_(") :]
        guided = guided[: guided.index("esp_err_t ESP32RemoteConfig::send_capture_json_")]
        self.assertIn('\\\"device_refreshing\\\"', guided)
        self.assertIn('\\\"devices\\\":[', guided)
        self.assertIn('press_count', guided)
        self.assertIn('power_sequence_active', guided)
        self.assertIn('wake_strategy', guided)
        self.assertIn('mapping_target_actions', guided)
        self.assertIn("return std::move(out).str();", guided)
        self.assertIn(
            "heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 24 * 1024",
            source,
        )
        self.assertIn(
            "compact ? self->guided_state_json_() : self->state_json_()", source
        )
        self.assertGreaterEqual(
            source.count(
                "heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 12 * 1024"
            ),
            2,
        )
        self.assertIn('httpd_resp_set_status(req, "503 Service Unavailable")', source)
        self.assertIn("radio_scan_active ||", source)
        self.assertIn("MAX_COMPACT_DEVICES_PER_POLL = 6", source)
        self.assertIn('std::strcmp(view, "devices") == 0', source)
        self.assertIn("/api/guided-state?view=", ui)
        self.assertNotIn("r.status===503&&attempt<2", ui)
        self.assertIn("r.headers.get('Retry-After')", ui)
        self.assertIn("if(s.backpressure)return last", ui)
        self.assertIn(r'\"backpressure\":true', source)
        self.assertIn("originalDevicePickerOpen", ui[ui.index("async function poll()") :])
        refresh = source[source.index('std::strcmp(action, "device-refresh")') :]
        refresh = refresh[: refresh.index('std::strcmp(action, "pair-forget")')]
        self.assertGreaterEqual(refresh.count("compact_response = true"), 2)
        self.assertIn("Never build the full capture JSON", refresh)
        self.assertIn("Array.isArray(s.devices)", ui)
        self.assertIn("fillDevices('peer',s.devices", ui)

    def test_browser_serialises_mutations_and_backs_off_status_polling(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn("commandQueue=Promise.resolve()", ui)
        self.assertIn("commandQueue.then(execute,execute)", ui)
        self.assertIn("150-(Date.now()-lastCommandFinishedAt)", ui)
        self.assertIn("lastCommandFinishedAt=Date.now()", ui)
        self.assertIn("r.status===429&&!rateRetried", ui)
        self.assertIn("activeRequests===0&&Date.now()>=statusRetryAfter", ui)
        self.assertIn("active?500:1500", ui)
        self.assertIn('httpd_resp_set_hdr(req, "Retry-After", "1")', source)

    def test_status_panels_share_spacing_tokens(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn(
            ".status,.prerequisite,.completion-summary,.summary-item"
            "{padding:var(--space-3)}",
            ui,
        )
        self.assertIn(
            ".status,.prerequisite,.completion-summary,.configuration-summary"
            "{margin-top:var(--space-3);margin-bottom:var(--space-3)}",
            ui,
        )

    def test_target_power_capture_does_not_allocate_from_bluetooth_callbacks(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()

        self.assertIn("MAX_RETAINED_ADVERTISEMENTS = 24", source)
        self.assertIn("MAX_RETAINED_DEVICES = 40", source)
        setup = source[source.index("void ESP32RemoteConfig::setup()") :]
        setup = setup[: setup.index("void ESP32RemoteConfig::loop()")]
        self.assertIn(
            "this->advertisements_.reserve(MAX_RETAINED_ADVERTISEMENTS)", setup
        )
        self.assertIn("this->devices_.reserve(MAX_RETAINED_DEVICES)", setup)
        parse = source[source.index("bool ESP32RemoteConfig::parse_device") :]
        parse = parse[: parse.index("void ESP32RemoteConfig::handle_bt_gap_event_")]
        self.assertIn("item.address == candidate.address && item.payload == raw_payload", parse)
        self.assertIn("records_for_address >= 4", parse)
        self.assertIn("retention_priority", parse)
        self.assertIn("now - found->last_foreground_advertisement_ms >= 600", parse)
        self.assertIn("interval_ms >= 650 && interval_ms <= 1600", parse)
        self.assertNotIn("found->foreground_advertisements >= 3", parse)
        self.assertNotIn("this->advertisements_.size() < 96", parse)
        self.assertIn(
            'this->capture_role_ != "control" && !connected_address_text.empty()',
            source,
        )
        self.assertIn("Closing saved universal remote", source)

        evaluation = source[source.index("void ESP32RemoteConfig::evaluate_wake_candidate_()") :]
        evaluation = evaluation[: evaluation.index("bool ESP32RemoteConfig::select_wake_candidate_")]
        self.assertIn("presses >= 6 && presses <= 13", evaluation)
        self.assertIn("known_packet_evidence", evaluation)
        self.assertIn("known->variants >= 2", evaluation)
        self.assertIn("novel_active_signal", evaluation)

    def test_power_capture_compact_poll_omits_unused_device_picker(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()

        guided = source[source.index("std::string ESP32RemoteConfig::guided_state_json_(") :]
        guided = guided[: guided.index("esp_err_t ESP32RemoteConfig::send_capture_json_")]
        self.assertIn("include_devices && !this->power_sequence_active_", guided)
        self.assertIn("include_advertisements && !this->power_sequence_active_", guided)
        self.assertIn('"],\\\"recent_advertisements\\\":["', guided)
        self.assertIn("MAX_COMPACT_ADVERTISEMENTS", guided)

    def test_learner_exports_static_or_counter_wake_program(self):
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn("infer_wake_program_", source)
        self.assertIn('this->wake_strategy_ = "static"', source)
        self.assertIn('this->wake_strategy_ = "counter"', source)
        self.assertIn('ascii_contains_fold(this->wake_candidate_name_, "XGIMI")', source)
        self.assertIn('this->wake_company_id_ = 0x0046', source)
        self.assertIn("known_xgimi_wake_token_", source)
        self.assertIn("wake_uses_configured_token", source)
        self.assertIn("Power-on behaviour learned from", ui)
        self.assertIn("struct KnownXgimiEvidence", source)
        self.assertIn("this->wake_candidate_confidence_ = 100", source)
        self.assertIn("this->completed_press_count_ >= 10", source)
        self.assertIn("manufacturer[0] == 0x46", source)
        self.assertNotIn("known_xgimi_advertisement", source)
        self.assertNotIn("xgimi_company_advertisement", source)
        self.assertIn("is_xgimi_wake_manufacturer", source)
        self.assertIn("manufacturer.size() == 18", source)
        self.assertIn(
            "{0xFF, 0xFF, 0xFF, 0x30, 0x43, 0x52, 0x4B, 0x54, 0x4D}", source
        )
        self.assertNotIn(
            'if (!ascii_contains_fold(item.name, "XGIMI"))', source
        )
        self.assertNotIn('ascii_contains_fold(found->name, "XGIMI")', source)
        self.assertIn("this->advertisements_.erase(weakest)", source)
        self.assertIn('\\"wake\\":{\\"strategy\\":\\"', source)
        self.assertIn('\\"last_observed\\":', source)
        self.assertNotIn("rolling-counter Power-on token", ui)
        self.assertNotIn("Static Power-on replay", ui)
        self.assertIn("reset_reason", source)
        self.assertIn("repeat only the universal remote step", ui)
        self.assertIn("Start its Power step again", ui)

    def test_classic_hid_controller_is_discovered_captured_and_dispatched(self):
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        learner_header = (ROOT / "components/esp32_remote_config/esp32_remote_config.h").read_text()
        learner_codegen = (ROOT / "components/esp32_remote_config/__init__.py").read_text()
        shared_ble = (ROOT / "components/esp32_ble/ble.cpp").read_text()
        runtime = (ROOT / "components/esp32_remote/esp32_remote.cpp").read_text()
        runtime_codegen = (ROOT / "components/esp32_remote/__init__.py").read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        self.assertIn("esp_bt_gap_start_discovery", learner)
        self.assertIn("ESP_HID_TRANSPORT_BT", learner)
        self.assertIn("bt_gap_event_handler", learner_header)
        self.assertIn("CONFIG_BT_HID_HOST_ENABLED", learner_codegen)
        self.assertIn("Looking for nearby Bluetooth remotes", ui)
        self.assertIn("device-refresh", learner)
        self.assertIn("refresh_devices_", learner_header)
        self.assertIn("ClassicRefreshState", learner_header)
        self.assertIn("device_refreshing", learner)
        self.assertIn("device_refresh_elapsed_ms", learner)
        self.assertIn("WAITING_TO_START", learner)
        self.assertIn("SCANNING", learner)
        self.assertIn("pairing_elapsed_ms", learner)
        self.assertIn("pairing_started_ms_", learner_header)
        self.assertIn("pairing_device_", learner_header)
        self.assertIn("pairing_cancelled_", learner_header)
        self.assertIn("pair_open_pending_", learner_header)
        self.assertIn("service_pending_pair_", learner)
        self.assertIn("pair_open_task_", learner)
        self.assertIn("open_pending_pair_", learner)
        self.assertIn("cancelled = this->pairing_cancelled_;", learner)
        self.assertNotIn("pairing_cancelled_ || !this->hid_pairing_", learner)
        self.assertIn("successful BLE HID session", learner)
        self.assertNotIn('nvs_open("bt_config.conf"', learner)
        self.assertIn('this->capture_role_ == "control"', learner)
        self.assertIn('this->capture_role_ != "control"', learner)
        self.assertIn("millis() - this->pairing_started_ms_ >= 20000", learner)
        self.assertIn("forgetPairButton.textContent=pending?'Unpairing…':'Unpair'", ui)
        self.assertIn("Find nearby remotes", ui)
        self.assertIn("status searching", ui)
        self.assertIn("Looking for nearby Bluetooth remotes", ui)
        self.assertIn("updatePeerOptions", ui)
        self.assertIn("peerOptions.append(option)", ui)
        self.assertNotIn("peerOptions.prepend", ui)
        self.assertIn("device-refresh-stop", ui)
        self.assertIn("device-refresh-stop", learner)
        self.assertNotIn("waitForDeviceRefresh", ui)
        self.assertNotIn("about 11 seconds", ui)
        self.assertNotIn("setTimeout(resolve,1800)", ui)
        self.assertIn("connectionMatches=addressMatches&&(control||!actualName||!identity.name||actualName.localeCompare", ui)
        self.assertIn(
            "relationshipContract.relationship.state!=='unpaired':saved||confirmed",
            ui,
        )
        self.assertIn("connected=open&&!!s.hid_pair_complete", ui)
        self.assertIn("actualAddress=String(s.hid_address||'').toUpperCase()", ui)
        self.assertIn('\\"hid_address\\"', learner)
        self.assertIn("corrupted_harmony_identity", learner)
        self.assertIn("Loading a saved universal remote must not make it the active HID peer", learner)
        self.assertIn("hidStatus.hidden=false", ui)
        self.assertIn("pairing&&!paired?'Pairing…':'Pair'", ui)
        self.assertIn("ESP_BT_IO_CAP_OUT", shared_ble)
        self.assertIn("ESP_BT_PIN_TYPE_VARIABLE", shared_ble)
        self.assertIn("ESP_BT_CONNECTABLE", shared_ble)
        self.assertIn("ESP_BT_GAP_KEY_NOTIF_EVT", learner)
        self.assertNotIn("esp_bt_gap_ssp_confirm_reply", learner)
        self.assertNotIn("esp_bt_gap_pin_reply", learner)
        self.assertIn("pairing_passkey", learner)
        self.assertIn("captureRole==='control'?'Universal remote':'Original remote'", ui)
        self.assertIn("name[0] != '\\0'", learner)
        self.assertIn("pairing_name_", learner)
        self.assertIn('"pair-forget"', learner)
        self.assertIn("esp_bt_gap_remove_bond_device", learner)
        self.assertIn("ESP_BT_GAP_AUTH_CMPL_EVT", learner)
        self.assertIn("classic_discovery_active_", learner_header)
        self.assertNotIn("authenticated_classic_address_", learner_header)
        self.assertIn("this->classic_discovery_active_", learner)
        self.assertIn("classic_address_is_bonded", learner)
        self.assertIn("Cleared stale ESP-side %s bond for selected remote %s after discovery stopped", learner)
        self.assertIn("esp_bt_gap_remove_bond_device(bda)", learner)
        self.assertIn("esp_ble_remove_bond_device(bda)", learner)
        self.assertIn("this->pair_bond_cleanup_pending_ = fresh_pairing", learner)
        self.assertIn("!this->pairing_fresh_", learner)
        self.assertIn("this->pairing_transport_ == ESP_HID_TRANSPORT_BT", learner)
        self.assertIn("ESP_BT_GAP_DISCOVERY_STARTED", learner)
        self.assertIn("ESP_BT_INQ_MODE_GENERAL_INQUIRY, 0x04", learner)
        self.assertIn("HARMONY_KEYBOARD_DESCRIPTOR", learner)
        self.assertIn("esp_bt_hid_host_set_info", learner)
        self.assertIn("CLASSIC_HID_SECURITY_REQUIRED", learner)
        self.assertIn('ascii_contains_fold(this->pairing_name_, "Harmony Keyboard")', learner)
        self.assertIn("classic_descriptor_seed_waiting_", learner_header)
        self.assertIn("failed_pairing_device_", learner_header)
        self.assertIn("param->auth_cmpl.bda", learner)
        self.assertIn("esp_ble_remove_bond_device", learner)
        self.assertIn("bond_count", learner)
        self.assertNotIn("Forget pairing and retry", ui)
        self.assertIn("hidNext.disabled=!s.hid_pair_complete", ui)
        self.assertNotIn("esp_hidh_dev_set_protocol", learner)
        self.assertNotIn("esp_hidh_dev_set_protocol", runtime)
        self.assertIn("Harmony also opens in Report Protocol itself", learner)
        self.assertIn("hid_report_ready", learner)
        self.assertIn("hid_input_count", learner)
        self.assertIn("Tip: Use the Windows PC device profile for Harmony Hub.", ui)
        self.assertIn("applyMappingTarget", ui)
        self.assertIn("profileId==='xgimi_titan_noir'", ui)
        self.assertIn("function originalCommandVariants(){return['short']}", ui)
        self.assertIn("compact_controller_reports_locked_", learner)
        self.assertIn("current_reports_.size(), 12", learner)
        self.assertIn("mapping_target_actions", learner)
        self.assertIn("handle_hidh_event_", runtime)
        self.assertIn("dispatch_input_release_", runtime)
        self.assertIn("add_input_binding", runtime_codegen)

    def test_learner_recovers_and_precisely_forgets_saved_universal_remote(self):
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        header = (ROOT / "components/esp32_remote_config/esp32_remote_config.h").read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        self.assertIn("load_persisted_controller_();", learner)
        self.assertIn('CONTROLLER_ADDRESS_KEY = "ctrl_bda"', learner)
        self.assertIn('CONTROLLER_NAME_KEY = "ctrl_name"', learner)
        self.assertIn('CONTROLLER_TRANSPORT_KEY = "ctrl_xport"', learner)
        self.assertIn("persisted_controller_reconnect_pending_", header)
        self.assertIn('this->capture_role_ == "control"', learner)
        self.assertIn("Reopening saved %s %s %s", learner)
        self.assertIn("classic_address_is_bonded(bda)", learner)
        self.assertIn("ble_address_is_bonded(bda)", learner)
        self.assertIn("clear_persisted_controller_();", learner)
        self.assertIn("address == this->persisted_controller_address_", learner)
        self.assertNotIn("recover_only_bond_for_forget_", learner)
        self.assertNotIn("classic_count + ble_count != 1", learner)
        self.assertIn("Select the universal remote to unpair.", learner)
        self.assertIn("this->pairing_address_ = requested_address;", learner)
        self.assertIn("this->pending_bond_address_ = bond_address;", learner)
        self.assertIn("HID input ready:", learner)
        self.assertIn("HID input report #%u", learner)
        self.assertIn("!this->hid_pair_complete_ && real_input", learner)
        self.assertIn("Neutral HID release observed; still waiting for a real input report", learner)
        self.assertIn("fresh_pairing ? \"live Classic SDP\"", learner)
        self.assertIn("!this->pairing_fresh_", learner)
        self.assertIn("r.status===429&&!rateRetried", ui)
        self.assertIn("commandQueue.then(execute,execute)", ui)
        self.assertIn("const safe={...s,pair_error:''}", ui)
        self.assertIn(
            "if(hidFeedbackRole!==captureRole)return'';return hidFeedbackOverride",
            ui,
        )
        self.assertNotIn(
            "s.saved_controller_name||hid.name||bundle.name||s.hid_name",
            ui,
        )
        self.assertIn("post('pair-forget',{address:identity.address", ui)
        self.assertNotIn("ambiguousLongTargets", ui)
        self.assertIn(
            "showMappingConflicts(mappingConflictDetails(result.bundle))",
            ui,
        )
        self.assertIn("targetVariant:item.targetVariant", ui)
        self.assertIn("Save and open the web remote to manage this target device.", ui)
        self.assertNotIn("different public addresses", ui)

        self.assertGreaterEqual(learner.count('\\"saved_controller_address\\"'), 2)
        self.assertGreaterEqual(learner.count('\\"saved_controller_name\\"'), 2)
        self.assertIn("reconnecting_saved_peer", learner)
        self.assertIn("saved_peer_candidate", learner)
        self.assertIn('TARGET_REMOTE_ADDRESS_KEY = "target_bda"', learner)
        self.assertIn("persisted_target_reconnect_pending_", header)
        self.assertGreaterEqual(learner.count('\\"saved_target_address\\"'), 2)
        self.assertIn("savedControllerAvailable", ui)
        self.assertIn("hidStatus.textContent='Disconnected'", ui)
        self.assertNotIn("is already paired, so it will not appear", ui)
        self.assertIn("forgetPairButton.textContent=pending?'Unpairing…':'Unpair'", ui)

    def test_universal_remote_picker_filters_without_reordering_seen_devices(self):
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()

        self.assertIn('id="peerFilter" type="search"', ui)
        self.assertIn('id="showUnnamed" type="checkbox"', ui)
        self.assertIn("Show unnamed", ui)
        self.assertIn("peerSeenOrder", ui)
        self.assertIn("peerSeenSequence", ui)
        self.assertIn("(b.name?1:0)-(a.name?1:0)", ui)
        self.assertIn("name.toLowerCase().includes(query)", ui)
        self.assertIn("address.toLowerCase().includes(query)", ui)
        self.assertIn("peerFilter.addEventListener('input',renderPeerOptions)", ui)
        self.assertIn("showUnnamed.addEventListener('change',renderPeerOptions)", ui)

    def test_learner_lan_ui_supports_authentication_and_csrf(self):
        firmware = (ROOT / "esp32-remote.yaml").read_text()
        source = (
            ROOT / "components/esp32_remote_config/esp32_remote_config.cpp"
        ).read_text()
        self.assertIn("ap_timeout: 20s", firmware)
        self.assertNotIn("__ESP32_REMOTE_LEARNER_AP_ONLY__", firmware)
        self.assertIn('"Authorization"', source)
        self.assertIn('"WWW-Authenticate"', source)
        self.assertIn('"X-CSRF-Token"', source)
        self.assertIn("429 Too Many Requests", source)

    def test_learned_identity_wake_and_logical_releases_are_installed(self):
        learner = (ROOT / "components/esp32_remote_config/esp32_remote_config.cpp").read_text()
        runtime = (ROOT / "components/esp32_remote/esp32_remote.cpp").read_text()
        radio = (ROOT / "components/target_remote/target_remote.cpp").read_text()
        runtime_header = (ROOT / "components/esp32_remote/esp32_remote.h").read_text()
        bridge_ui = (ROOT / "components/esp32_remote_web/bridge_ui.html").read_text()
        ui = (ROOT / "components/esp32_remote_config/learner_ui.html").read_text()
        target = json.loads((ROOT / "profiles/xgimi-titan-noir.profile.json").read_text())

        self.assertIn('\\"identity\\":{', learner)
        self.assertIn("esp_hidh_dev_manufacturer_get", learner)
        self.assertIn("esp_hidh_dev_serial_get", learner)
        self.assertIn("esp_hidh_dev_vendor_id_get", learner)
        self.assertIn("esp_hidh_dev_product_id_get", learner)
        self.assertIn("esp_hidh_dev_version_get", learner)
        self.assertIn("identity_appearance_ = 0", learner)
        self.assertEqual(target["identity"]["pnp_id"]["product_id"], 0x3843)
        self.assertEqual(target["identity"]["serial_number"], "20260205")

        self.assertIn("67,48,53,0", bridge_ui)
        self.assertIn("runtimeIdentity", bridge_ui)
        self.assertIn("runtimeWake", bridge_ui)
        self.assertIn("str(p.name)", bridge_ui)
        self.assertIn("vec(b.release)", bridge_ui)
        self.assertIn("u8(bindings.length)", bridge_ui)
        self.assertNotIn("const resolved=[]", bridge_ui)
        self.assertIn("magic_v4", runtime)
        self.assertIn("reader.string(action.name, 80)", runtime)
        self.assertIn("action_names() const", runtime_header)
        self.assertIn("this->remote_->action_names()", (ROOT / "components/esp32_remote_web/esp32_remote_web.cpp").read_text())
        self.assertIn("configure_wake_program", runtime)
        self.assertIn("target-validated XGIMI wake token", radio)
        self.assertIn("wake_token_fingerprint", radio)
        self.assertIn("known_xgimi_wake_token_.size() == 15", learner)
        self.assertIn("adopt_known_wake_profile_locked_", learner)
        self.assertIn('\\"known_profile_fast_path\\"', learner)
        self.assertIn("continueAfterWake", ui)
        self.assertNotIn("original XGIMI RC remote can remain paired", ui)
        self.assertNotIn("no additional learning is required", ui)
        self.assertIn('onclick="returnToOriginalDeviceChoice()"', ui)
        return_to_choice = ui[ui.index("function returnToOriginalDeviceChoice") :]
        return_to_choice = return_to_choice[: return_to_choice.index("async function continueAfterWake")]
        self.assertIn("captureRole='target'", return_to_choice)
        self.assertIn("go(0);updateRoleCopy()", return_to_choice)
        self.assertNotIn("updateRoleCopy();go(0)", return_to_choice)
        self.assertNotIn("post('capture-role'", return_to_choice)
        continue_after_wake = ui[ui.index("async function continueAfterWake") :]
        continue_after_wake = continue_after_wake[: continue_after_wake.index("function stagedTargetName")]
        self.assertIn("prepareSelectedOriginalRemote()", continue_after_wake)
        self.assertIn("navigateStep(2)", continue_after_wake)
        self.assertNotIn("go(4)", continue_after_wake)
        self.assertIn("adopt_known_wake_profile_locked_", learner)
        self.assertIn("select_known_profile_", learner)
        self.assertEqual(target["wake"]["template"], "00000000000000FFFFFF3043524B544D")
        self.assertEqual(target["wake"]["target_address_binding"]["offset"], 1)
        self.assertFalse(target["wake"]["requires_private_wake_material"])
        self.assertIn("pairing_manufacturer_data_", radio)
        self.assertIn("{0x0D, 0x00, 0x38, 0x38, 0x02, 0x00, 0x00, 0x01}", radio)
        self.assertIn("ESP_BLE_ADV_FLAG_LIMIT_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT", radio)
        self.assertIn("Experimental XGIMI Back+Home advertisement", radio)
        self.assertLess(radio.index("this->restore_pairing_advertisement_();"),
                        radio.index('ESP_LOGI(TAG, "Initialising native ESP32 REMOTE target emulation")'))
        self.assertIn("must not contaminate the normal ESP32 REMOTE bond", radio)
        self.assertIn("ESP_HCI_ERR_PIN_OR_KEY_MISSING", radio)
        self.assertIn("peer_is_bonded_", radio)
        ble_header = (ROOT / "components/esp32_ble/ble.h").read_text()
        advertising_header = (ROOT / "components/esp32_ble/ble_advertising.h").read_text()
        self.assertIn("advertising_configure_layout", ble_header)
        self.assertIn("set_flags(uint8_t flags)", advertising_header)
        self.assertIn("set_scan_response_appearance", advertising_header)
        self.assertIn("scan_response_manufacturer_data_", advertising_header)
        advertising = (ROOT / "components/esp32_ble/ble_advertising.cpp").read_text()
        self.assertIn("service_uuid_len = 0", advertising)
        self.assertIn("XGIMI_PRIMARY_KEYBOARD_APPEARANCE = 0x03C1", radio)
        self.assertIn("XGIMI_SCAN_RESPONSE_REMOTE_APPEARANCE = 0x0180", radio)
        self.assertIn("0x42, 0x52, 0x56, 0x31, 0x2E, 0x30, 0x30", radio)
        self.assertIn("configure_xgimi_advertising_layout_(bool pairing)", radio)
        self.assertIn("pairing ? 0 : XGIMI_PRIMARY_KEYBOARD_APPEARANCE", radio)
        self.assertIn("false, 0, 0x0020, pairing ? 0x0020 : 0x0040", radio)
        self.assertIn("both Back+Home pairing", radio)
        pairing_start = radio[radio.index("void TargetRemote::start_pairing_mode()"):
                              radio.index("void TargetRemote::suspend_target_ble_for_classic_pairing()")]
        self.assertIn("esp_ble_gap_stop_advertising()", pairing_start)
        self.assertIn("pairing_advertising_restart_pending_ = true", pairing_start)
        self.assertIn("start_native_pairing_advertisement_", pairing_start)
        self.assertNotIn("start_xgimi_pairing_advertisement_", pairing_start)
        pairing_advertisement = radio[
            radio.index("void TargetRemote::start_xgimi_pairing_advertisement_()"):
            radio.index("void TargetRemote::start_native_pairing_advertisement_()")]
        self.assertIn("configure_xgimi_advertising_layout_(true)", pairing_advertisement)
        self.assertIn("pairing_manufacturer_data_", pairing_advertisement)
        self.assertIn("retains the ESP32 address", pairing_advertisement)
        native_pairing = radio[
            radio.index("void TargetRemote::start_native_pairing_advertisement_()"):
            radio.index("void TargetRemote::begin_wake_advertising_gap_()")]
        self.assertIn("restore_pairing_advertisement_", native_pairing)
        self.assertIn("native ESP32 REMOTE pairing identity", native_pairing)
        connect_handler = radio[radio.index("case ESP_GATTS_CONNECT_EVT"):
                                radio.index("case ESP_GATTS_DISCONNECT_EVT")]
        self.assertIn("set_advertised_name_(this->remote_name_.c_str())", connect_handler)
        firmware = (ROOT / "esp32-remote.yaml").read_text()
        ble_source = (ROOT / "components/esp32_ble/ble.cpp").read_text()
        self.assertNotIn("pairing_peer_address:", firmware)
        self.assertIn("bind_target_address_(param->connect.remote_bda)", connect_handler)
        self.assertIn('ble_remote_name: ESP32 REMOTE', firmware)
        self.assertNotIn("bt_address:", firmware)
        self.assertIn('value: "ESP32 REMOTE"', firmware)
        self.assertIn('value: "1.0.0"', firmware)
        self.assertIn('value: [0x02, 0x0D, 0x00, 0x43, 0x38, 0x03, 0x00]', firmware)
        self.assertIn("target PnP tuple", runtime)
        self.assertIn("retained native ESP32 REMOTE address and name", runtime)
        self.assertIn("ADV_TYPE_DIRECT_IND_LOW", advertising_header)
        self.assertIn("adv_int_min = 0x4000", advertising_header)
        self.assertIn("advertising_prepare_directed", ble_header)
        self.assertIn("advertising_prepare_undirected", ble_source)
        self.assertIn("advertising_prepare_undirected", radio)
        self.assertIn("DIRECTED_ADVERTISEMENT_SUMMARY", learner)
        self.assertNotIn("No proven projector bond", radio)
        xgimi_header = (ROOT / "components/target_remote/target_remote.h").read_text()
        self.assertIn("is_keyboard_subscribed()", xgimi_header)
        self.assertIn("is_consumer_subscribed()", xgimi_header)
        self.assertEqual(target["pairing"]["company_id"], 13)
        self.assertEqual(target["identity"]["appearance"], 0x03C0)
        self.assertFalse(target["pairing"]["installation_specific"])
        self.assertIn("hid_descriptor_characteristic_", runtime_header)
        self.assertIn("input_data_matches_(binding.report_id, binding.release_data, data)", runtime)
        self.assertIn("canonical_input_action", runtime)
        self.assertIn("completing it after 5 seconds", runtime)
        self.assertIn("Universal remote mappings are indistinguishable", bridge_ui)
        self.assertIn("could not tell the short and long presses apart", bridge_ui)


if __name__ == "__main__":
    unittest.main()
