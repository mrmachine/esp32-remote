---
status: accepted
---

# Share the pairing lifecycle across web modes

The backend owns one pairing state model and idempotent Pair and Unpair actions
for the universal remote and target device. Web remote and Configure modes
render the same action contract, picker behaviour, status vocabulary and UI
source because separate state derivation had produced contradictory controls
and recovery behaviour; the build may embed that shared source in two firmware
pages when their surrounding interfaces must remain separate.
