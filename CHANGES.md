# Changes

## 1.1.1 - 2026-10-20

### Added

- Check existing button mappings in Change mode. Pressing a button on the
  universal remote highlights its mapped command without changing anything or
  sending commands to the target device.
- Leave unwanted commands, such as Autofocus, unmapped and still finish setup,
  save a backup and use Web Remote.
- Send activity commands while the target device starts up. ESP32 REMOTE holds
  them until the target connects and the startup delay has passed, then sends
  them in order. Turning off cancels any waiting commands.
- Adjust the startup command delay from 0 to 60 seconds in Power On settings.
  The default is 10 seconds after Bluetooth connects. The saved delay appears
  on the Power On page and summary, and is included in configuration backups.

### Fixed

- Keep saved remotes, button mappings and Bluetooth pairings when switching
  between setup and Web Remote, restarting or updating firmware. Recover
  configurations saved by older firmware versions.
- Return to Web Remote after an unexpected restart, so a configured remote
  does not stay in setup and stop responding to everyday commands.
- Reconnect the universal remote on its setup page without first opening Change.
- Fix cases where the built-in XGIMI profile could not turn on a paired
  projector.
- Fix learned buttons intermittently going unrecognised, including some
  Harmony commands.
- Keep commands sent close together in order, so an activity's input shortcut
  does not replace its Power On command.
- Fix crashes and connection failures during Bluetooth setup and button checks.
- Show connection status consistently in setup and Web Remote. Clear old errors
  after reconnecting, and distinguish a failed connection from failed pairing.
- Prevent conflicting pairing changes while another Pair or Unpair is underway.
- Keep the saved startup delay when revisiting setup, and prevent commands from
  getting stuck when Power On cancels a pending shutdown.
- Keep original-remote pairing and command editing available independently of
  universal-remote setup.
- Cancel remaining startup commands when the original remote turns the target
  device off, including after those commands have begun replaying.
