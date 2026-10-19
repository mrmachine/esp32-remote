# Pairing lifecycle design

Status: accepted design, not yet fully implemented.

Web remote and Configure modes use the same pairing lifecycle for the universal
remote and target device. The surrounding pages may differ, but pairing state,
actions, controls, device discovery and wording do not.

## Relationship model

The ESP32 remote has at most one paired universal remote and one paired target
device. Pairing completes when Bluetooth creates a bond and the ESP32 saves the
device identity. HID input does not confirm pairing.

The steady states are:

- `Connected`: a bond exists and the Bluetooth connection is active
- `Disconnected`: a bond exists but the Bluetooth connection is inactive
- `Unpaired`: no bond or saved identity exists, and the peer cannot reconnect
  until Pair admits it again

The operation states are `Searching`, `Pairing`, `Unpairing`, `Pairing failed`
and `Unpair failed`. The UI does not use `Waiting for input`, `Paired` or
`Paired - disconnected` as status labels.

## Controls

Pair and Unpair remain in fixed positions in both modes. Pair occupies two
thirds of the row and Unpair occupies one third. Both buttons remain visible so
a state change never moves an inverse operation under the pointer.

- `Unpaired`: Pair is enabled after device selection; Unpair is disabled.
- `Searching`: Pair is enabled after device selection; Unpair is disabled.
- `Pairing`: both actions are disabled.
- `Connected` or `Disconnected`: Pair is disabled; Unpair is enabled.
- `Unpairing`: both actions are disabled.
- `Pairing failed` or `Unpair failed`: controls follow the refreshed
  relationship state, leaving a recovery action available.

There is no Pair or Unpair Cancel button. Pair ends through success, failure or
its two-minute timeout. Unpair ends through success, failure or its 15-second
timeout. A failed operation never leaves both recovery actions disabled
indefinitely.

## Discovery and selection

Expanding a device list starts discovery. Collapsing it stops discovery. Only
one list may be expanded at a time.

Both roles use the same filtered picker. It shows named candidates by default
and uses `Show unnamed devices` to reveal the rest. Candidates show a simple
signal-strength indicator and appear with the strongest signal first, but small
signal changes do not make rows jump while the user is interacting with the
list. The selected row remains stable.

Selecting a candidate retains the selection, closes the list and stops
discovery. Closing the list manually also retains any previous selection.
Reopening refreshes results and keeps the selection while that candidate
remains available. Selection alone never starts pairing.

## Pair

Pair begins only after the user selects a candidate and clicks Pair. It treats
a previously used peer like any other candidate and clears conflicting local
bond data for that peer before the attempt.

Successful bond creation completes Pair and saves the device identity. No Atom
button, remote button, test-buttons step or input-confirmation state is part of
the flow. Configure mode proceeds directly to button mapping after a universal
remote pairs.

If the stack reports a bond or HID-service error, the panel explains the error
and recommends Unpair followed by Pair. It does not ask the user to repeat an
input test. A two-minute timeout produces `Pairing failed`, refreshes the
relationship state and restores Pair when the device remains unpaired.

Pairing from web remote mode stays on that page. Firmware may restart Bluetooth
or the ESP32 when required, but the page reconnects and resumes the operation
without exposing that implementation detail or entering Configure mode.

## Unpair

Unpair first shows a normal confirmation dialog naming the selected device.
Cancelling the dialog makes no change. Confirming starts an irreversible
operation; there is no later Cancel action and no physical-button confirmation.

A successful Unpair:

1. disconnects the active link;
2. removes only the displayed relationship's bond;
3. clears its saved identity;
4. rejects automatic reconnection from that peer until Pair admits it again;
5. reports `Unpaired` only after every step completes.

Unpair must not delete unrelated Bluetooth bonds. If it does not complete
within 15 seconds, the panel shows `Unpair failed`, refreshes the relationship
state, restores the appropriate Pair or Unpair action, and includes useful
backend error detail when available.

## Operation ownership

The backend owns the active operation and its last result. Pair and Unpair
requests are idempotent. Duplicate requests, multiple browser tabs, reloads and
temporary browser disconnections resume the existing operation instead of
starting another one.

Only one discovery, Pair or Unpair operation may run at a time. While Pairing or
Unpairing is active, both device panels disable device-changing controls and
identify the operation in progress. Normal remote controls remain available
when the active Bluetooth operation makes that safe. Errors survive reloads
until the user starts another operation. A success result clears once the new
steady state is visible.

Both HTTP backends publish `relationships` and `pairing_operation` using the
shared firmware model in `esp32_remote_pairing.h`. Both pages render that
contract; Configure adds its picker selection without inferring relationship
state. An active Pair or Unpair disables both panels, and the other panel names
the operation blocking it.

## Implementation gaps

The accepted design requires correcting these known behaviours:

- target-device Unpair removes bonds without clearing the active connection;
- target-device Unpair may remove every BLE bond instead of the selected bond;
- universal-remote Unpair can accept the old peer again automatically;
- web remote Pair currently enters Configure mode;
- Configure mode currently waits for an HID report before persisting pairing;
- accepted operations lack reliable completion and failure tracking.
