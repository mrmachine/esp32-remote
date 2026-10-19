"""Host-side reference model for tri-state power reconciliation."""

from __future__ import annotations

from dataclasses import dataclass, field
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


@dataclass
class PowerOnCommandQueue:
    """Reference model for the firmware's post-power-on command queue."""

    delay_ms: int = 10000
    desired: PowerState = PowerState.UNKNOWN
    actual: PowerState = PowerState.UNKNOWN
    active: bool = False
    wait_for_off: bool = False
    actual_on_at_ms: int | None = None
    commands: list[str] = field(default_factory=list)

    def __post_init__(self) -> None:
        if isinstance(self.delay_ms, bool) or not 0 <= self.delay_ms <= 60_000:
            raise ValueError("delay_ms must be 0-60000")

    def set_desired(
        self, desired: PowerState, now_ms: int, *, shutdown_in_flight: bool = False
    ) -> None:
        if desired is PowerState.UNKNOWN:
            raise ValueError("desired power must be on or off")
        changed_to_on = desired is PowerState.ON and self.desired is not PowerState.ON
        if desired is PowerState.OFF:
            self.active = False
            self.wait_for_off = False
            self.actual_on_at_ms = None
            self.commands.clear()
        elif changed_to_on:
            self.active = True
            self.commands.clear()
            self.wait_for_off = (
                shutdown_in_flight and self.actual is not PowerState.OFF
            )
            self.actual_on_at_ms = None
        self.desired = desired
        self._advance(now_ms)

    def observe(self, actual: PowerState, now_ms: int) -> None:
        self.actual = actual
        self._advance(now_ms)

    def receive(self, command: str, now_ms: int) -> bool:
        self._advance(now_ms)
        if not self.active:
            return False
        self.commands.append(command)
        return True

    def release_ready(self, now_ms: int) -> list[str]:
        self._advance(now_ms)
        if self.active:
            return []
        ready = self.commands[:]
        self.commands.clear()
        return ready

    def _advance(self, now_ms: int) -> None:
        if not self.active:
            return
        if self.desired is not PowerState.ON:
            self.active = False
            self.commands.clear()
            return
        if self.wait_for_off:
            if self.actual is not PowerState.OFF:
                return
            self.wait_for_off = False
        if self.actual is not PowerState.ON:
            self.actual_on_at_ms = None
            return
        if self.actual_on_at_ms is None:
            self.actual_on_at_ms = now_ms
        if now_ms - self.actual_on_at_ms >= self.delay_ms:
            self.active = False
