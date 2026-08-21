"""Host-side reference model for tri-state power reconciliation."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum


class PowerState(str, Enum):
    ON = "on"
    OFF = "off"
    UNKNOWN = "unknown"


@dataclass
class PowerReconciler:
    observed: PowerState = PowerState.UNKNOWN
    desired: PowerState | None = None
    in_flight: PowerState | None = None

    def request(self, desired: PowerState) -> PowerState | None:
        if desired is PowerState.UNKNOWN:
            raise ValueError("desired power must be on or off")
        self.desired = desired
        # A Power On command is only an advertisement until the target
        # connects, so a newer desired-off request can cancel it immediately.
        # A transmitted Power Off HID report cannot be taken back and must
        # still be reconciled from the next observed state.
        if self.in_flight is PowerState.ON and desired is PowerState.OFF:
            self.in_flight = None
        return self.reconcile()

    def command_sent(self, command: PowerState) -> None:
        if command is PowerState.UNKNOWN:
            raise ValueError("command must be on or off")
        self.in_flight = command

    def observe(self, observed: PowerState) -> PowerState | None:
        if observed is PowerState.UNKNOWN:
            self.observed = observed
            return None
        was_unknown = self.observed is PowerState.UNKNOWN
        self.observed = observed
        if was_unknown:
            if self.desired is None:
                self.desired = observed
                return None
            return self.reconcile()
        if self.in_flight is not None:
            if observed is self.in_flight:
                self.in_flight = None
            else:
                self.in_flight = None
                self.desired = observed
                return None
        elif self.desired is None or self.desired is not observed:
            # An uncommanded observation is authoritative.
            self.desired = observed
            return None
        return self.reconcile()

    def reconcile(self) -> PowerState | None:
        if (
            self.observed is PowerState.UNKNOWN
            or self.desired is None
            or self.in_flight is not None
            or self.desired is self.observed
        ):
            return None
        return self.desired
