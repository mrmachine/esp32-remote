# XGIMI power-on and pairing evidence

This document separates observed facts from hypotheses. Concrete Bluetooth
addresses belong to one installation. The Titan Noir wake layout is now
hardware-confirmed as model data plus a target-address field, not an opaque
installation secret.

## Known devices in the development installation

- projector: `0C:CD:B4:B7:9A:34`
- original XGIMI remote: `60:68:32:8B:51:9A`
- ESP32 Wi-Fi/base address: `F8:B3:B7:1C:15:A8`
- ESP32 Bluetooth address: `F8:B3:B7:1C:15:AA`
- Harmony Keyboard: `00:04:20:F4:32:AD`

Production firmware uses the ESP32 board's factory public address and
advertises as `ESP32 REMOTE`. The original remote and the bridge are therefore
separate Bluetooth devices and can be powered, paired and connected
concurrently. The normal pairing
advertisement is a native HID advertisement; the captured vendor pairing
layout is retained as an isolated experiment and is not used by the normal Pair
button.

The GATT Device Information strings remain native to ESP32 REMOTE. The deliberate
exception is the captured PnP tuple: source `0x02`, vendor `0x000D`, product
`0x3843`, version `0x0003`. The projector's Android input stack uses that tuple
to select its XGIMI key-layout file. The report descriptor and input reports are
the captured XGIMI values.

After real keyboard and consumer CCCD writes have proved a usable projector
bond, reboot starts one low-duty directed reconnect attempt to
`0C:CD:B4:B7:9A:34`. If the projector does not answer within ten seconds, the
firmware stops directed advertising and falls back to its native general HID
advertisement. Saved CCCD flags are only permission to try the bonded reconnect;
they are not substituted for live subscription state after a fresh key
exchange.

## Two independent Bluetooth mechanisms

Power-on and HID pairing are related in the product workflow but they are not
the same protocol.

### Standby wake advertisement

The original remote emits BLE manufacturer data with company ID `0x0046` when
Power is pressed. The hardware-confirmed value is 16 bytes:

```text
rolling counter (1 byte)
|| reverse(target Bluetooth address) (6 bytes)
|| FF FF FF
|| 30 43 52 4B 54 4D
```

The final six bytes are ASCII `0CRKTM` and are constant in the observed Titan
Noir format. The company ID and payload are BLE advertising data and are not
encrypted. Replay persists the last counter, sends successive values with a
dwell, and inserts genuine off-air gaps. The bundled profile stores zeroes in
the six-byte target field; bridge mode inserts the configured projector address
in reverse byte order before advertising.

This wake data can make a projector in standby listen or wake. It does not prove
that the advertiser owns an HID bond and it is not used as the production
firmware's normal pairing manufacturer data.

### How the address binding was proved

The first successful raw capture was made while the original XGIMI remote was
bonded to the ESP32 learner. Its counter template was:

```text
00 AA 15 1C B7 B3 F8 FF FF FF 30 43 52 4B 54 4D
```

Bytes 1–6 are exactly the ESP32 Bluetooth address
`F8:B3:B7:1C:15:AA` in reverse order. Observed counter values progressed from
`0x77` through `0x79`; no other suffix byte changed.

A later clean scan kept the original remote bonded to the projector. Across ten
Power presses the ESP32 received 217 nearby advertisements, but none from the
original remote address, none with XGIMI company ID `0x0046`, and no directed
advertisement callback. A continuously advertising device named
`Remote3 C41391` correlated with all ten time slots and was rejected as a false
candidate. This result is consistent with the ESP32 controller filtering
directed advertisements whose target is the projector rather than the ESP32;
it also explains why the earlier ESP32-bound capture was visible.

For the projector address `0C:CD:B4:B7:9A:34`, the derived template is:

```text
00 34 9A B7 B4 CD 0C FF FF FF 30 43 52 4B 54 4D
```

On 18 August 2026, the projector was placed in standby and the bridge started
after captured counter `0x79`. The first transmitted value, `0x7A`, used the
derived address field. The projector physically powered on within about
1.4 seconds, connected after exactly one advertised value, authenticated its
saved bond and restored both keyboard and consumer HID subscriptions. This is
the decisive hardware test: no encrypted or unknowable token is required for
this Titan Noir installation.

The rolling counter remains stateful. Firmware persists its last transmitted
value and can sweep the one-byte space if its baseline is stale. No timing tweak
was needed for the successful address-binding test.

### HID-over-GATT pairing

Once connected, the remote is a conventional BLE HID peripheral. The observed
sequence is:

1. connect/ACL establishment
2. encryption and bond authentication
3. HID service and report discovery
4. projector writes the keyboard-report CCCD
5. projector writes the consumer-report CCCD
6. input-ready; only now may commands be called successful

The captured descriptor has keyboard report ID 1 and consumer-control report ID
2. Ordinary input is a press report followed by an all-zero release of the same
type. Exact reports are listed in `docs/xgimi-titan-noir-profile.md`.

Fresh key exchange invalidates any old persisted claim that the projector had
subscribed. Bonded reconnect may restore persisted subscription evidence only
for that same still-valid bond. This distinction fixed an experimental false
“connected” state in which the menu showed a remote but cursor reports were not
accepted.

## What Battery and Device Information mean

Battery Level and version strings are GATT characteristics. The projector can
read them only after establishing a BLE connection, so their absence cannot be
the signal that opens a pairing window for an otherwise unconnected remote.
They can still affect how a connected accessory is presented in the projector
UI. Production firmware exposes a Battery Service and native strings such as
manufacturer `ESP32 REMOTE`, model `ESP32 REMOTE`, serial `ESP32REMOTE` and
firmware `1.0.0`. Only its PnP tuple uses the captured XGIMI values. The normal
advertising appearance is the
generic remote-control value `0x0180`.

The original remote's battery level is not a pairing credential. Production
firmware reports a static 100 percent value because no physical battery monitor
exists on a USB-powered ESP32 board.

The PnP tuple is not a pairing credential either, but it is operationally
important after pairing. Before the captured PnP tuple was published, the
projector accepted the correct Settings keyboard report
(`00 00 41 00 00 00 00 00`) but Android's generic layout interpreted it as
`Microphone: Minions`. Updating the PnP value alone did not alter that existing
bond because Android cached the selected key
layout. Unpairing and re-pairing only `ESP32 REMOTE` made Settings map correctly.

The third-party `XGIMI_ALEXA_INTEGRATION` implementation exposes a fuller clone:
Battery Service, Device Information values such as `Realtek BT`, and several
vendor services. Its documented setup nevertheless tells the user to select the
ESP device in the projector Bluetooth page, sometimes retrying after a timeout.
Its source uses normal NimBLE bonding and contains no secret pre-pair encryption
exchange:

- https://github.com/synapse-2/XGIMI_ALEXA_INTEGRATION

That project is evidence that ESP32 HID emulation is possible, but not proof
that the device name alone reliably opens a projector pairing window.

## Original pairing advertisements

Hardware traces of the original remote showed combinations of:

- general/discoverable BLE flags
- HID service UUID
- keyboard and remote-control appearance values
- manufacturer company ID `0x000D`
- scan-response bytes containing `BRV1.00`
- in one trace, an initial directed advertisement followed by general
  advertising after roughly ten seconds

### Clean bonded-remote Back+Home trace

On 18 August 2026, the projector was disconnected from mains while the original
`XGIMI RC` remained bonded to it. The Atom learner and a macOS Bleak active scan
were started before one uninterrupted Back+Home attempt. The user released the
buttons when the indicator began flashing and did not touch the remote again.

Neither scanner reported the initial projector-directed phase. The first
general packet appeared approximately ten seconds after Back+Home, then the
same general advertisement continued for about 30 seconds until the indicator
stopped flashing. The Atom resolved the advertiser's public address as
`60:68:32:8B:51:9A`; CoreBluetooth exposed an opaque per-host identifier.

The primary advertisement was stable:

```text
02 01 05
03 03 12 18
09 FF 0D 00 38 38 02 00 00 01
```

This decodes as limited discoverable plus BR/EDR-not-supported flags, HID
service UUID `0x1812`, and company-`0x000D` data `38 38 02 00 00 01`.
The complete scan response was also stable:

```text
09 09 58 47 49 4D 49 20 52 43
03 19 80 01
0C FF 0D 00 FF FF 42 52 56 31 2E 30 30
```

It contains the name `XGIMI RC`, appearance `0x0180`, and a second
company-`0x000D` block containing `FF FF` followed by `BRV1.00`. macOS merged
the two same-company blocks when presenting the result:

```text
0D 00 38 38 02 00 00 01 FF FF 42 52 56 31 2E 30 30
```

The production implementation emits all of these visible fields. Legacy
directed advertising does not carry a separate manufacturer payload: its
material information is the advertiser and target address pair. The remaining
auto-pair question is therefore projector policy around the initial directed
attempt and recognised source identity, not an uncaptured secret in the
general fallback packet.

The installed ESP-IDF 5.5.5 headers also expose the vendor legacy
`SCAN_REQ` event mask. A diagnostic build enabled it to try to record the
projector scanner address while ESP32 REMOTE advertised. On the original ESP32,
controller command `0xFD16` completed with HCI status `0x01` (unknown/illegal
command), so the public host API is not implemented by this controller
firmware. The diagnostic was removed. This Atom therefore cannot expose legacy
scan-request source addresses through Bluedroid; that observation requires a
supported over-the-air sniffer.

### Projector-address directed-advertisement capture

On 18 August 2026 a passive diagnostic build temporarily assigned the Atom the
projector's public Bluetooth address, `0C:CD:B4:B7:9A:34`, while the projector
was physically disconnected from mains. The boot log verified that exact live
controller identity before the original, bonded `XGIMI RC` entered Back+Home
pairing mode. The learner then received the packet that normal scanners had
filtered:

```text
DIRECTED_ADVERTISEMENT
advertiser: 60:68:32:8B:51:9A (public)
target:     0C:CD:B4:B7:9A:34 (public, inferred from the scanner identity)
event type: 1 (legacy connectable directed advertisement)
adv length: 0
scan response length: 0
```

The first ordinary connectable XGIMI advertisement was reported 1,949 ms after
the directed report. It contained the same advertisement and scan-response
bytes documented above. Duplicate filtering means the single host report does
not establish how many directed packets were transmitted or the precise length
of that phase.

This establishes that the initial bonded-remote phase is a standard directed
connection attempt, not a carrier for an additional XGIMI manufacturer
payload. If the projector replies with a Link Layer `CONNECT_IND`, the remote's
controller becomes connected and advertising stops. If no connection arrives,
the remote falls back to general connectable advertising.

It does **not** establish how a projector with no usable remote decides to
accept a fresh remote. That decision can occur only after the projector sees
the general advertisement and may depend on projector policy, source address,
the advertised identity, SMP state, or GATT Device Information, PnP and HID
attributes read after connection. Resolving that question requires a powered
projector connection trace; repeating advertisement-only captures cannot do
so.

The firmware can reproduce these ordinary fields, and a diagnostic build did
so. No single field was conclusively shown to make an unpaired projector
open its acceptance window. Strict microsecond timing is not a credible primary
explanation: advertising and scan-response exchange are asynchronous by design.

The unresolved part may be projector policy triggered by a recognised original
remote, a scan request/response detail, a directed attempt associated with old
bond state, or another vendor field. A controller-side Bluetooth sniffer would
be required to correlate projector scan requests with every original-remote
transition conclusively.

## Experimental clone results

The following observations rule out several stronger hypotheses:

- The ESP32 completed real key exchange, authentication, both CCCD writes and
  working button input while the original remote's identity was cloned.
- With the original remote batteries removed, the projector disconnected and
  then reconnected to the ESP32 bond after an ESP32 power cycle.
- Back, Settings, Down and cursor input worked through the ESP32.
- Re-pairing the original remote could replace or confuse the single cloned
  `XGIMI RC` entry. This is a safety constraint of the chosen full-clone design,
  not evidence that command emulation is impossible.
- An advertisement alone sometimes produced a `Connected` label without usable
  cursor input; the label is therefore not a valid success criterion.

On 18 August 2026 an exact-address diagnostic clone was restored over OTA while
preserving the current NVS and partition table. With the
original remote batteries removed and the projector already powered, the trace
was:

1. ESP32 booted with active Bluetooth address `60:68:32:8B:51:9A`.
2. Projector initiated a GATT connection without another original-remote
   gesture.
3. Existing encryption failed with a negative LTK reply, as expected for
   mismatched or replaced keys.
4. Both sides exchanged six fresh key events.
5. Authentication completed successfully.
6. Projector performed real notification writes for handles `0x0041` and
   `0x0045`.
7. The bridge reported `XGIMI RC — Paired and ready`.
8. A Settings web command emitted keyboard report
   `00 00 41 00 00 00 00 00`, followed by releases, and opened the projector's
   Settings UI. Further ESP32 web buttons also controlled the projector.

These results disprove the idea that commands require an unknowable private
protocol after pairing. They also show that the full identity can recover by
fresh key exchange when the projector still recognises that vendor-remote
address. They do not yet prove standalone fresh acceptance after both sides
have intentionally deleted every bond.

### Vacant-slot automatic-admission matrix

The privileged `XGIMI RC` entry was then explicitly unpaired from the powered
projector while the original remote remained unpowered. The projector was not
left on **Add more devices**. This distinguished a fresh vendor-remote
admission from reconnecting an identity the projector still recognised.

Before that explicit unpair, an ESP32 clone using the exact original address
`60:68:32:8B:51:9A` connected in about 0.8 seconds. The old encryption attempt
ended with HCI reason `0x3D` (MIC failure); roughly five seconds later the
projector reconnected and completed a fresh key exchange. It did not write the
keyboard or consumer CCCDs during that attempt, so the link was not HID-ready.

After the explicit unpair, none of these variants caused an ACL or GATT
connection:

- an invented same-family address, `60:68:32:8B:51:9B`, with the captured
  general advertisement and GATT identity;
- another owner's genuine XGIMI RC address, `60:68:32:8B:53:2E`, with the same
  identity;
- the exact local original address, `60:68:32:8B:51:9A`, using a low-duty
  projector-directed phase followed by the captured general advertisement;
- the exact local original address using a valid high-duty directed phase,
  then the captured general advertisement 1,949 ms later.

The final variant was verified from ESP-IDF callbacks rather than inferred.
The first implementation did not transmit because the bundled profile's later
setup pass replaced the prepared directed parameters. A second attempt was
rejected because ESP-IDF 5.5.5 Bluedroid validates both advertising interval
fields even for high-duty directed advertising; zero produced
`ESP_BT_STATUS_PARM_INVALID`. With both fields set to the documented minimum
`0x0020`, `ESP_GAP_BLE_ADV_START_COMPLETE_EVT` reported success. The controller
then ran the Bluetooth-mandated high-duty phase and the firmware started the
byte-for-byte general fallback at the captured boundary. The projector still
made no connection.

These tests rule out a vacant privileged slot, the common `60:68:32:8B`
prefix, a genuinely manufacturer-assigned address, the exact former address,
the visible general payload, and the observed directed-to-general sequence as
individually or collectively sufficient for fresh automatic admission. The
pre-unpair exact-address connection was therefore stale projector-side
identity recognition, not proof of a general MAC allow-list.

The remaining difference is below what the Atom and macOS host scanners can
observe: another radio packet or Link Layer detail, a projector response to
which the original remote reacts, or projector policy coupled to state not
represented by the visible identity. A controller-channel trace from a real
BLE sniffer is required before further automatic-admission firmware changes.

## Native-address pairing and recovery procedure

1. Select the bundled Titan Noir target. Configure the projector Bluetooth
   address; no original-remote Power capture is required.
2. Finish learning and mapping, then start bridge mode. It advertises as
   `ESP32 REMOTE` from Bluetooth address `F8:B3:B7:1C:15:AA`.
3. Keep the original XGIMI RC paired and operational.
4. On the projector, open **Add more devices** and select `ESP32 REMOTE`. The
   verified fresh pair did not require the Pair action in the ESP32 web UI.
5. Consider pairing successful only after authentication and both real HID
   subscription writes.
6. Test Settings. If an older bond maps it to a microphone action, unpair and
   re-pair only `ESP32 REMOTE` once so Android reloads the XGIMI PnP key layout.
7. Later ESP32 reboots use the saved bond and directed reconnect. The verified
   reboot restored HID input-ready state and one active subscriber without
   disturbing the original remote or either Harmony connection.

The exact-address diagnostic image required the original remote to be unpowered
because both devices would otherwise use the same Bluetooth address. It remains
evidence that fresh key exchange and HID command delivery work after identity
cloning, but it is not the production design. Production firmware keeps the
ESP32's factory address, publishes the captured PnP tuple, and binds the wake
payload to the target address at runtime.

## Related public work

- ESP32/XGIMI remote implementation:
  https://github.com/synapse-2/XGIMI_ALEXA_INTEGRATION
- XGIMI Home Assistant integration:
  https://github.com/manymuch/Xgimi-4-Home-Assistant
- published BLE wake example:
  https://gist.github.com/Drafteed/04cbe8493e81a60bad8a5bc57dd7bf36
- community wake-token discussion:
  https://github.com/manymuch/Xgimi-4-Home-Assistant/issues/31
- ESP-IDF HID device example:
  https://github.com/espressif/esp-idf/tree/master/examples/bluetooth/esp_hid_device
