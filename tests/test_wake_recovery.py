import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class RecoveryTests(unittest.TestCase):
    def test_compiled_fallback_wake_binds_to_projector(self):
        source = (ROOT / 'components/target_remote/target_remote.cpp').read_text()
        setter = function(source, 'void TargetRemote::set_wake_token(')
        methods = '\n'.join([setter,
            function(source, 'void TargetRemote::bind_target_address_('),
            function(source, 'std::vector<uint8_t> TargetRemote::make_wake_packet_(')])
        harness = r'''
#include <vector>
#include <string>
#include <cstdint>
#include <cstring>
#include <cassert>
#define ESP_BD_ADDR_LEN 6
#define ESP_LOGI(...)
const uint8_t WAKE_TOKEN_PREF_MAGIC = 0;
const uint8_t WAKE_TOKEN_FINGERPRINT_PREF_MAGIC = 0;
struct SavedWakeTokenFingerprint {uint8_t magic; uint32_t fingerprint;};
struct Preference {bool save(const SavedWakeTokenFingerprint*) {return true;}};
uint32_t wake_token_fingerprint(const std::vector<uint8_t>&) {return 1;}
struct TargetRemote {
 void set_wake_token(const std::vector<uint8_t>&);
 void bind_target_address_(const uint8_t*);
 std::vector<uint8_t> make_wake_packet_(uint32_t) const;
 uint8_t pairing_peer_address_[6]{};
 bool pairing_peer_configured_{false}, preferences_ready_{false};
 bool persisted_wake_token_fingerprint_valid_{false};
 uint32_t persisted_wake_token_fingerprint_{0};
 Preference wake_token_fingerprint_pref_;
 uint8_t wake_strategy_{2}, wake_counter_offset_{0}, wake_counter_width_{1};
 uint16_t wake_company_id_{0x0046};
 bool wake_counter_little_endian_{false};
 std::vector<uint8_t> wake_token_, wake_payload_template_;
};
''' + methods + r'''
int main() {
 const uint8_t projector[6] = {0x0c,0xcd,0xb4,0xb7,0x9a,0x34};
 const std::vector<uint8_t> token = {0,0,0,0,0,0,255,255,255,0x30,0x43,0x52,0x4b,0x54,0x4d};
 for (bool peer_first : {false,true}) {
  TargetRemote remote;
  if (peer_first) remote.bind_target_address_(projector);
  remote.set_wake_token(token);
  if (!peer_first) remote.bind_target_address_(projector);
  auto packet = remote.make_wake_packet_(0x7a);
  assert(packet.size()==18 && packet[0]==0x46 && packet[2]==0x7a);
  for (int i=0;i<6;i++) assert(packet[3+i]==projector[5-i]);
  assert(packet[9]==255 && packet[12]==0x30 && packet[17]==0x4d);
 }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'wake.cpp'
            exe = Path(tmp) / 'wake'
            src.write_text(harness)
            build = subprocess.run(['c++', '-std=c++17', str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
