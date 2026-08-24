# ESP32 Remote

This context describes the devices and Bluetooth relationship states managed by the ESP32 remote.

## Devices

**Universal remote**:
A Bluetooth HID input device whose buttons can be mapped to commands, such as
a Harmony Keyboard or Remote 3. The ESP32 remote has at most one paired
universal remote.
_Avoid_: Controller, controller remote, controller device

**Target device**:
A device that receives commands sent by the ESP32 remote. The ESP32 remote has
at most one paired target device.
_Avoid_: Target, device

## Bluetooth relationship states

**Paired**:
The ESP32 and device have a Bluetooth bond, and the ESP32 has saved the device
identity. A button press is not required to complete this state.

**Connected**:
A paired device currently has an active Bluetooth connection to the ESP32.
_Avoid_: Paired

**Disconnected**:
A Bluetooth bond exists, but the device does not currently have an active connection to the ESP32.
_Avoid_: Unpaired

**Unpaired**:
The ESP32 has no Bluetooth bond or saved identity for the device and will not
accept automatic reconnection from it.
_Avoid_: Disconnected
