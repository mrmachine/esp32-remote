"""ESPHome command orchestration and firmware budget checks."""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path
from typing import Sequence

ROOT = Path(__file__).resolve().parent.parent
FIRMWARE = ROOT / "esp32-remote.yaml"
_PERCENT = re.compile(r"(?:IRAM|DRAM|RAM|Flash):?\s+.*?([0-9]+(?:\.[0-9]+)?)%", re.I)
_STATIC_TABLE_PERCENT = re.compile(r"(?:IRAM|DRAM)\s+\d+\s+([0-9]+(?:\.[0-9]+)?)", re.I)
_PARTITION_FREE = re.compile(r"\.bin binary size .*?\(([0-9]+)%\) free")


class BuildBudgetError(RuntimeError):
    pass


def esphome_executable() -> str:
    local = ROOT / ".venv" / "bin" / "esphome"
    if local.exists():
        return str(local)
    found = shutil.which("esphome")
    if found:
        return found
    raise FileNotFoundError("ESPHome is not installed; install requirements.txt first")


def run_esphome(
    config: Path,
    action: str,
    extra: Sequence[str] = (),
    substitutions: dict[str, str] | None = None,
) -> None:
    command = [esphome_executable()]
    for key, value in (substitutions or {}).items():
        command.extend(["-s", key, value])
    command.extend([action, str(config), *extra])
    process = subprocess.Popen(
        command,
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    assert process.stdout is not None
    output: list[str] = []
    for line in process.stdout:
        print(line, end="")
        output.append(line)
    code = process.wait()
    if code:
        raise subprocess.CalledProcessError(code, command)
    if action == "compile":
        enforce_build_budget("".join(output))


def enforce_build_budget(output: str) -> None:
    free_values = [int(value) for value in _PARTITION_FREE.findall(output)]
    if free_values and min(free_values) < 10:
        raise BuildBudgetError("OTA app partition has less than 10% free")
    used_values = [float(value) for value in _PERCENT.findall(output)]
    used_values.extend(float(value) for value in _STATIC_TABLE_PERCENT.findall(output))
    if used_values and max(used_values) > 92.0:
        raise BuildBudgetError("a static memory region exceeds the 92% safety limit")
