"""Deterministic analysis used by the learner and host-side validation."""

from __future__ import annotations

from dataclasses import dataclass
from statistics import fmean, median
from typing import Any, Iterable, Sequence


class AmbiguousWakeProgram(ValueError):
    """Raised when observations do not describe a safe replay strategy."""


def group_advertisements(observations: Sequence[dict[str, Any]]) -> list[dict[str, Any]]:
    """Group duplicate advertisements using learner-recorded press boundaries.

    The learner assigns a monotonically increasing ``press_id`` when the user
    starts each guided trial. Inferring those boundaries from radio timing is
    unsafe because advertisement intervals and button cadence overlap.
    """

    if not observations:
        return []
    groups: dict[int, list[dict[str, Any]]] = {}
    order: list[int] = []
    for observation in observations:
        press_id = observation.get("press_id")
        if not isinstance(press_id, int) or press_id < 0:
            raise ValueError("every advertisement requires a non-negative press_id")
        if press_id not in groups:
            groups[press_id] = []
            order.append(press_id)
        groups[press_id].append(observation)

    result = []
    for press_id in order:
        trials = groups[press_id]
        decoded = [(_bytes(item["payload"]), item) for item in trials]
        longest = max(len(payload) for payload, _ in decoded)
        payloads = [(payload, item) for payload, item in decoded if len(payload) == longest]
        counts: dict[bytes, int] = {}
        for payload, item in payloads:
            counts[payload] = counts.get(payload, 0) + max(
                1, int(item.get("duplicate_count", 1))
            )
        representative, duplicate_count = max(counts.items(), key=lambda item: item[1])
        if sum(count == duplicate_count for count in counts.values()) > 1:
            raise AmbiguousWakeProgram(
                f"press {press_id} contained equally likely complete payloads"
            )
        result.append(
            {
                "press_id": press_id,
                "payload": representative.hex().upper(),
                "advertisement_count": duplicate_count,
                "first_at_ms": min(int(item["at_ms"]) for item in trials),
                "last_at_ms": max(int(item["at_ms"]) for item in trials),
            }
        )
    return result


def rank_wake_advertisers(
    observations: Sequence[dict[str, Any]],
    *,
    completed_presses: int,
    background_counts: dict[str, int] | None = None,
) -> list[dict[str, Any]]:
    """Rank advertisers by correlation with explicit Power press windows."""

    if completed_presses < 0:
        raise ValueError("completed_presses must not be negative")
    background_counts = background_counts or {}
    grouped: dict[str, list[dict[str, Any]]] = {}
    for observation in observations:
        address = observation.get("address")
        press_id = observation.get("press_id")
        if not isinstance(address, str) or not address:
            raise ValueError("every advertisement requires an address")
        if not isinstance(press_id, int) or press_id <= 0:
            raise ValueError("every advertisement requires a positive press_id")
        grouped.setdefault(address, []).append(observation)

    candidates = []
    for address, items in grouped.items():
        presses = len({int(item["press_id"]) for item in items})
        count = sum(max(1, int(item.get("duplicate_count", 1))) for item in items)
        background = max(0, int(background_counts.get(address, 0)))
        coverage = presses * 70 // max(completed_presses, 1)
        exclusivity = count * 20 // (count + background)
        burst = min(10, count * 2 // presses)
        candidates.append(
            {
                "address": address,
                "presses": presses,
                "advertisement_count": count,
                "confidence": min(100, coverage + exclusivity + burst),
                "selected": False,
            }
        )
    candidates.sort(
        key=lambda item: (
            -item["confidence"],
            -item["advertisement_count"],
            -item["presses"],
            item["address"],
        )
    )
    if candidates:
        best = candidates[0]
        runner_up = candidates[1] if len(candidates) > 1 else None
        enough = completed_presses >= 10 and best["presses"] * 10 >= completed_presses * 8
        score_is_clear = runner_up is None or best["confidence"] >= runner_up["confidence"] + 8
        burst_is_clear = (
            runner_up is not None
            and best["advertisement_count"] >= completed_presses * 5
            and best["advertisement_count"] >= runner_up["advertisement_count"] * 3
        )
        if enough and best["confidence"] >= 70 and (score_is_clear or burst_is_clear):
            best["selected"] = True
    return candidates


def _bytes(value: bytes | bytearray | str | Sequence[int]) -> bytes:
    if isinstance(value, bytes):
        return value
    if isinstance(value, bytearray):
        return bytes(value)
    if isinstance(value, str):
        compact = value.replace(":", "").replace(" ", "")
        if len(compact) % 2:
            raise ValueError("hex payload must contain complete bytes")
        return bytes.fromhex(compact)
    return bytes(value)


def infer_wake_program(
    payloads: Iterable[bytes | bytearray | str | Sequence[int]],
) -> dict:
    """Infer a static or linear counter wake payload from press observations.

    Each item represents the distinct payload for one physical button press.
    Duplicate advertisements from the same press must be grouped before this
    function is called. Counter inference is deliberately conservative.
    """

    samples = [_bytes(value) for value in payloads]
    if len(samples) < 3:
        raise AmbiguousWakeProgram("at least three physical presses are required")
    lengths = {len(sample) for sample in samples}
    if len(lengths) != 1 or not samples[0]:
        raise AmbiguousWakeProgram("wake payloads must have one non-zero length")
    if len(set(samples)) == 1:
        return {"strategy": "static", "payload": samples[0].hex().upper()}

    changing = [
        index
        for index in range(len(samples[0]))
        if len({sample[index] for sample in samples}) > 1
    ]
    if not changing:
        raise AmbiguousWakeProgram("no stable wake payload or counter was found")
    start, end = min(changing), max(changing) + 1
    if changing != list(range(start, end)) or end - start > 4:
        raise AmbiguousWakeProgram(
            "changing wake bytes are not one contiguous counter field of 1-4 bytes"
        )

    matches: list[tuple[str, int, int]] = []
    width = end - start
    modulus = 1 << (8 * width)
    for byte_order in ("big", "little"):
        values = [int.from_bytes(sample[start:end], byte_order) for sample in samples]
        steps = [(right - left) % modulus for left, right in zip(values, values[1:])]
        nonzero_steps = [step for step in steps if step]
        if nonzero_steps and len(set(nonzero_steps)) == 1:
            matches.append((byte_order, nonzero_steps[0], values[-1]))

    if not matches:
        raise AmbiguousWakeProgram("changing bytes are not a linear rolling counter")
    if len(matches) == 2 and width > 1 and matches[0][1] != matches[1][1]:
        raise AmbiguousWakeProgram(
            "counter byte order is ambiguous; capture a rollover or provide an override"
        )
    byte_order, step, last_value = matches[0]
    template = bytearray(samples[-1])
    template[start:end] = bytes(width)
    return {
        "strategy": "counter",
        "template": bytes(template).hex().upper(),
        "counter": {
            "offset": start,
            "width": width,
            "byte_order": byte_order,
            "step": step,
            "modulus": modulus,
            "last_observed": last_value,
        },
    }


@dataclass(frozen=True)
class TrialSummary:
    count: int
    mean_ms: float
    median_ms: float
    minimum_ms: int
    maximum_ms: int
    stable_sequence: bool
    confidence: float

    def as_dict(self) -> dict:
        return {
            "count": self.count,
            "mean_ms": round(self.mean_ms, 2),
            "median_ms": round(self.median_ms, 2),
            "minimum_ms": self.minimum_ms,
            "maximum_ms": self.maximum_ms,
            "stable_sequence": self.stable_sequence,
            "confidence": round(self.confidence, 3),
            "replay_duration_ms": round(self.median_ms),
        }


def summarise_trials(trials: Sequence[dict]) -> dict:
    """Summarise captured action trials without discarding raw evidence."""

    if not trials:
        raise ValueError("at least one trial is required")
    durations = [int(trial["duration_ms"]) for trial in trials]
    if any(duration <= 0 for duration in durations):
        raise ValueError("trial durations must be positive")
    signatures = [
        tuple(
            (
                event.get("report_type", "raw"),
                int(event.get("report_id", 0)),
                str(event.get("data", "")).replace(" ", "").upper(),
            )
            for event in trial.get("events", [])
        )
        for trial in trials
    ]
    stable = len(set(signatures)) == 1
    centre = float(median(durations))
    spread = (max(durations) - min(durations)) / max(centre, 1.0)
    sample_score = min(len(trials) / 5.0, 1.0)
    timing_score = max(0.0, 1.0 - min(spread, 1.0))
    confidence = (0.55 if stable else 0.15) + 0.25 * sample_score + 0.20 * timing_score
    return TrialSummary(
        count=len(trials),
        mean_ms=fmean(durations),
        median_ms=centre,
        minimum_ms=min(durations),
        maximum_ms=max(durations),
        stable_sequence=stable,
        confidence=min(confidence, 1.0),
    ).as_dict()


def derive_action_program(trials: Sequence[dict], *, variant_id: str) -> dict:
    """Create a complete median replay program from stable capture trials.

    The representative event sequence comes from the trial nearest the median
    duration. Events are never averaged or merged because doing so can invent a
    HID sequence that the physical remote never transmitted.
    """

    summary = summarise_trials(trials)
    if not summary["stable_sequence"]:
        raise ValueError("report sequence is not stable enough to replay")
    target = float(summary["median_ms"])
    representative = min(
        enumerate(trials),
        key=lambda item: (abs(int(item[1]["duration_ms"]) - target), item[0]),
    )[1]
    events = []
    for event in representative.get("events", []):
        data = str(event.get("data", "")).replace(" ", "").upper()
        if not data or len(data) % 2:
            raise ValueError("captured reports must contain complete hex bytes")
        events.append(
            {
                "at_ms": max(0, int(event.get("at_ms", 0))),
                "report_type": event.get("report_type", "raw"),
                "report_id": int(event.get("report_id", 0)),
                "data": data,
            }
        )
    if not events:
        raise ValueError("captured action contains no report events")
    return {
        "id": variant_id,
        "replay_duration_ms": int(round(target)),
        "events": events,
        "capture_summary": summary,
    }
