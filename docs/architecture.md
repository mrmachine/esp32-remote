# Architecture and support boundary

ESP32 REMOTE is a profile-driven Bluetooth HID bridge. It learns one remote as
the target personality, learns a universal remote for daily input, and
translates universal-remote input into target reports. The browser remote is a
third input source for the same target actions.

## Roles

- The **target device** is the television, projector, media player or other host
  that should accept the emulated remote.
- The **original remote** supplies the target BLE identity, report descriptor,
  button reports and, where observable, Power On advertising behaviour.
- The **universal remote** supplies daily button input. A Harmony Hub presenting
  `Harmony Keyboard` is one example, not a product requirement.
- **ESP32 REMOTE** acts as a BLE HID peripheral towards the target and as a BLE
  or Bluetooth Classic HID host towards the universal remote.

## Runtime flow

1. Guided setup captures or selects a target profile.
2. It captures a universal-remote HID descriptor and maps its input reports to
   named target actions.
3. The browser compiles both sanitised profiles into a bounded binary bundle.
4. The firmware validates every length, type and mapping before saving the
   bundle to NVS.
5. Bridge mode advertises the target-side BLE HID service, receives
   universal-remote input and replays the corresponding target action.

Target events currently use the two report forms common to the remotes this
project was designed around: an eight-byte keyboard report and a six-byte
consumer-control report. The target GATT service is allocated once at boot so a
profile upload does not require dynamic service construction on a memory-limited
device. Supporting other report sizes or vendor-specific services requires a new
target adapter rather than weakening validation.

## Power On profiles

Some devices listen for a BLE manufacturer advertisement while asleep rather
than maintaining the HID connection. A profile can describe a static payload or
a rolling counter, including its byte offset, width, order, step, dwell and
off-air gap. Counter state persists so a restart does not silently reuse an old
value.

The bundled XGIMI Titan Noir profile adds two verified specialisations:

- the target address is inserted into its company-`0x0046` wake payload
- its captured advertisement and scan-response layout is used while waking

Other profiles use a standards-based connectable HID advertisement with their
own learned manufacturer payload. Capturing an advertisement does not prove that
an unknown device will accept it; the UI distinguishes captured evidence from
hardware-verified support.

## Hardware boundary

The production build uses ESP-IDF's dual-mode Bluedroid stack: BLE for the
target side and BLE or Bluetooth Classic for universal-remote input. The
generic `esp32dev` build therefore targets the original ESP32 with at least 4
MB flash. Boards that provide only BLE cannot run the present Classic HID input
path unchanged.

GPIO39 is the default physical confirmation input. It is configurable at build
time and does not otherwise tie the firmware to the M5Stack Atom Lite.

## Resource strategy

- BLE scanning is stopped outside explicit discovery and capture windows.
- Device lists, capture trials, reports, action programmes and mappings have
  hard upper bounds.
- Bluetooth callbacks copy into bounded state and defer work to the main loop.
- The target GATT skeleton is static; runtime profiles replace descriptor and
  identity values without rebuilding the service graph.
- Setup and bridge interfaces are pre-compressed into flash.
- Classic pairing can temporarily suspend target BLE advertising to preserve
  universal-remote and heap capacity.
- Build checks enforce OTA, IRAM and DRAM headroom.

These constraints are part of the supported behaviour. A profile that exceeds
them is rejected with a specific error instead of risking an unstable bridge.

## Extending support

New remotes that fit the existing HID and wake formats can be learned without a
firmware change. A shareable profile contains sanitised identity, descriptor,
action and wake data; installation-specific addresses and captures are removed.

Protocols outside the current boundary should be added as explicit adapters.
Likely examples are another target report shape, a vendor GATT service, a
non-HID universal remote or Bluetooth Classic target emulation. This keeps the
common runtime small and makes unsupported behaviour visible.

See [`pairing-lifecycle.md`](pairing-lifecycle.md) for the accepted Pair and
Unpair behaviour shared by both web modes.

## Boot mode recovery

For an installed runtime configuration, Web Remote is the normal boot mode.
An explicit Configure request applies to one boot. The firmware stores the
return to Web Remote before starting the Configure session, so a later reset
or power interruption restores normal remote operation. The selected mode is
cached for the whole boot so all Bluetooth components use the same personality.
If the return mode cannot be stored, the firmware keeps Web Remote active.

A missing or invalid mode setting also selects Web Remote when an installed
runtime bundle is present. Bundle presence is a bounded size probe; the runtime
loader still validates the complete bundle before applying it. Current and
legacy storage namespaces follow the runtime loader's precedence.
First-time setup and an explicit configuration reset retain Configure mode.
These safeguards do not prevent an unexpected initial Configure request.
Mode reads and changes are logged to distinguish explicit requests from
storage fallback.
