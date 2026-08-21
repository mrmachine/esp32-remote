# XGIMI automatic pairing investigation

This document tracks the unresolved feature that should let ESP32 REMOTE open
the Titan Noir's privileged `XGIMI RC` pairing path without navigating to
**Add more devices**. It separates confirmed behaviour from hypotheses so
future work does not repeat speculative MAC, payload or timing variations.

Detailed power-on, identity, HID and completed connection evidence remains in
[`xgimi-power-and-pairing.md`](xgimi-power-and-pairing.md).

## Required behaviour

The original `XGIMI RC` can be paired by holding Back+Home. The projector
accepts this privileged flow without the user opening its Bluetooth device
picker, including when other Bluetooth remotes are already paired.

ESP32 REMOTE should eventually reproduce that behaviour using its own identity
so the original remote, ESP32 REMOTE and other paired devices can coexist. Full
cloning of the original remote's address is diagnostic only because two active
devices must never share one Bluetooth address.

## Controlled result on 18 August 2026

The projector's visible `XGIMI RC` entry was explicitly unpaired while the
projector remained powered. The original remote's batteries were removed. The
projector was not left on **Add more devices**.

The ESP32 then advertised with:

- the original remote's exact public address, `60:68:32:8B:51:9A`;
- the name `XGIMI RC`;
- the captured company-`0x000D` primary and scan-response data;
- HID service UUID `0x1812`;
- the captured keyboard and remote-control appearances;
- the captured PnP, Device Information, HID descriptor and report identity;
- a valid high-duty `ADV_DIRECT_IND` addressed to projector
  `0C:CD:B4:B7:9A:34`;
- the captured general pairing advertisement 1,949 ms after the directed
  advertising report.

ESP-IDF confirmed that the high-duty directed phase started successfully. The
projector made no ACL or GATT connection, so it could not inspect the ESP32's
GATT metadata.

The production firmware was then restored with the Atom's native Bluetooth
identity. From the same projector state, the original remote's batteries were
reinstalled and Back+Home was held. Within a few seconds the projector paired
`XGIMI RC`, and the original remote immediately controlled it.

This A/B result proves that the projector was receptive. The failed ESP32
attempt cannot be explained by the projector simply not listening, requiring
the Bluetooth menu, or already having a privileged remote paired.

## What has been ruled out

The following are not sufficient for fresh automatic admission:

- a vacant privileged `XGIMI RC` slot;
- the common `60:68:32:8B` address prefix;
- another owner's genuine XGIMI address, `60:68:32:8B:53:2E`;
- the exact local original-remote address;
- the captured name, manufacturer data, service UUID and appearances;
- the captured GATT identity and HID profile;
- a valid projector-directed advertising phase;
- the observed directed-to-general fallback sequence.

Before the visible `XGIMI RC` entry was deleted, the exact-address ESP32 clone
could reconnect. After deletion, the same address could not make the projector
connect. The earlier success was therefore stale projector-side identity or
bond recognition, not proof of a general MAC allow-list.

## Why the current capture is not byte-for-byte radio evidence

The Atom and macOS exposed host-level GAP reports, not raw Link Layer packets.
ESP-IDF reports the advertiser address, interpreted event type, assembled
advertising data and assembled scan-response data after its controller has
already processed the radio traffic. Its duplicate filter may suppress
repeated packets.

The current evidence therefore does not reveal:

- every packet and its order on advertising channels 37, 38 and 39;
- exact packet repetition, duty-cycle transitions or gaps;
- all Link Layer header and address-type bits;
- packets suppressed by duplicate or report filtering;
- whether the projector sent `SCAN_REQ`;
- the exact `SCAN_RSP` transaction that followed each request;
- whether another short advertising phase occurred;
- whether the original remote reacted to a projector transmission before the
  projector sent `CONNECT_IND`.

The first reported general payload and scan response are byte-for-byte known.
The entire over-the-air exchange is not.

Bluetooth SIG documents legacy advertising as separate Link Layer procedures
using `ADV_DIRECT_IND`, `ADV_IND`, `SCAN_REQ`, `SCAN_RSP` and `CONNECT_IND`.
The projector, acting as the central, establishes a connection by replying with
`CONNECT_IND`:

- <https://www.bluetooth.com/bluetooth-le-primer/>
- <https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-54/out/en/low-energy-controller/link-layer-specification.html>

ESP-IDF documents that scan duplicate filtering occurs in the controller and
that the application receives assembled advertising and scan-response fields:

- <https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/bluetooth/esp_gap_ble.html>

## Could there be an unforgeable device identity?

There is no known unforgeable manufacturer identity in ordinary legacy BLE.
A public address, device name, company field, appearance, PnP tuple and GATT
values can all be represented by another compliant controller.

Bond keys, an Identity Resolving Key or a vendor secret could provide
cryptographic identity. Those normally matter after a connection has started,
during Link Layer encryption, SMP or an application-level GATT exchange. In the
failed vacant-slot experiment the projector never connected, so it never read
the Device Information, PnP, Battery or HID services and never reached an
ordinary post-connection challenge.

A hidden key remains possible only if the original remote participates in an
unseen pre-admission exchange or the projector retains a private vendor record
outside the visible Android Bluetooth bond list. There is currently no evidence
that such a key exists.

## Remaining hypotheses

In descending order of plausibility:

1. The original remote transmits another packet or advertising phase that was
   filtered from the host-level capture.
2. The projector sends `SCAN_REQ` and relies on a scan-response interaction not
   fully represented by the assembled GAP report.
3. The original remote reacts to a projector Link Layer transmission before
   the projector commits to `CONNECT_IND`.
4. The projector retains a privileged vendor-remote record outside the visible
   bond list and combines it with information the original remote still holds.
5. A very brief connection and cryptographic exchange occurs but was not
   exposed by the current scanners. This is less likely because ESP-IDF should
   report any established GATT connection.

An RF hardware fingerprint is not a credible design for an interoperable
Bluetooth remote and should not be assumed without packet evidence.

## Required next diagnostic

Do not continue changing names, address digits, advertisement dwell times or
static manufacturer payloads. The next automatic-pairing experiment requires a
true BLE channel sniffer, such as an nRF52840 running compatible sniffer
firmware, with Wireshark recording the Link Layer exchange.

Use two controlled captures from the same starting state:

1. Explicitly unpair `XGIMI RC`, keep the projector powered and keep its
   Bluetooth page out of **Add more devices**.
2. Capture one successful original-remote Back+Home pairing from before the
   button hold until HID input works.
3. Restore the same unpaired projector state.
4. Capture one ESP32 exact-clone attempt from before advertising starts until
   the general pairing phase finishes.
5. Compare the first divergence, not merely the final advertisements.

The comparison must include:

- advertising channel, timestamp, PDU type and header flags;
- advertiser and target address types;
- every directed and general advertising event;
- every `SCAN_REQ` and `SCAN_RSP`;
- any `CONNECT_IND` and connection parameters;
- Link Layer control, encryption and SMP packets if a connection begins;
- the point where the original remote succeeds but the ESP32 trace diverges.

If the original remote receives a projector request that the ESP32 never sees,
the firmware must reproduce that interaction. If the traces are identical up
to `CONNECT_IND` but only the original receives one, investigate a hidden
projector allow-list or retained vendor record. If both receive
`CONNECT_IND`, move the investigation to encryption, SMP and GATT.

## Safety and operational fallback

Exact-address diagnostic firmware must only run while the physical original
remote is unpowered. Restore the production `ESP32 REMOTE` identity before
reinstalling its batteries.

Automatic privileged pairing is not required for the first reliable release.
The supported interim flow is:

1. Keep the original `XGIMI RC` paired and usable.
2. Use it or another working remote to open **Add more devices**.
3. Select and pair `ESP32 REMOTE` under its native address.
4. Require real authentication and both HID notification subscriptions before
   declaring the target input-ready.

This manual flow was verified with the original remote, ESP32 and Harmony
devices coexisting and controlling the projector.
