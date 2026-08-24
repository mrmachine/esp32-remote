# Implementation status

The production configuration is the single `esp32-remote.yaml` image. A fresh
device enters guided setup; an installed configuration enters bridge mode. The
selected mode survives ordinary restarts, and both modes remain available
without reflashing.

## Implemented product behaviour

- captive 2.4 GHz Wi-Fi onboarding and a local port-80 web interface
- USB factory installation and password-protected ESPHome OTA updates
- BLE HID target profiles with captured identity, descriptor, keyboard actions,
  consumer-control actions and static or counter-based Power On advertising
- BLE and Bluetooth Classic HID universal-remote discovery, pairing and mapping
- browser controls and universal-remote input routed through the same action
  engine
- separate `power_on` and `power_off` desired-state mappings
- physical confirmation for disruptive pairing, mode and bond operations
- saved profiles, mappings, target-device and universal-remote bonds and wake
  counter state
- sanitised JSON profile export, import and validation
- bounded capture evidence and runtime configuration suited to original-ESP32
  memory limits
- native `ESP32 REMOTE` address and name so it can coexist with an original
  remote while publishing a target profile's PnP tuple and HID descriptor

The current target service accepts eight-byte keyboard reports and six-byte
consumer-control reports. Unknown BLE HID remotes that use those forms can be
learned. Other report shapes, vendor GATT protocols, non-HID remotes and Classic
Bluetooth target emulation are extension points, not claimed support.

## Bundled XGIMI Titan Noir profile

The repository includes an XGIMI Titan Noir profile because this remote needs a
model-specific Power On programme that cannot be inferred from an ordinary HID
descriptor alone. Its company-`0x0046` payload contains a rolling counter and the
target's address; the firmware binds the installed profile after the first
successful target connection. The XGIMI advertisement and scan-response layout
is enabled only for a matching wake programme.

Hardware verification for that profile established:

- fresh BLE key exchange and authentication
- genuine keyboard and consumer report subscription writes
- Back, Settings, Down and cursor command delivery
- saved-bond reconnect after an ESP32 restart
- native-address coexistence with the original XGIMI RC and a Harmony universal
  remote
- target-specific Android key-layout selection through the profile PnP tuple
- physical standby wake using the address-derived rolling advertisement
- automatic cancellation of wake advertising after the target reconnects

A Bluetooth menu saying “Connected” is not sufficient evidence. ESP32 REMOTE
reports target input as ready only after authentication and the required report
subscriptions are present.

Automatic admission that copies the original XGIMI Back and Home pairing gesture
remains an experimental investigation. The supported fresh-pair path is to select
`ESP32 REMOTE` from the target device's Bluetooth settings. See
[`automatic-pairing.md`](automatic-pairing.md) and
[`xgimi-power-and-pairing.md`](xgimi-power-and-pairing.md) for the evidence.

## Verification still required for a new profile

Learning a syntactically valid profile proves that the ESP32 observed its remote;
it does not prove the target will accept the emulation. Before calling a new
profile verified, test:

1. fresh target pairing and key exchange
2. every required report subscription
3. representative short and long actions
4. restart and bonded reconnect
5. Power On from the target's real standby state
6. repeated universal-remote reconnects and an extended command soak

Record profile-specific results in a separate document so evidence for one model
does not become a product-wide claim.
