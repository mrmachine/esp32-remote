#!/usr/bin/env python3
"""Create an ignored ESPHome secrets file with a random OTA password."""

from __future__ import annotations

import secrets
from pathlib import Path


OUTPUT = Path(__file__).resolve().parents[1] / "secrets.yaml"


def render() -> str:
    ota_password = secrets.token_urlsafe(24)
    return f'ota_password: "{ota_password}"\n'


def main() -> None:
    if OUTPUT.exists():
        raise SystemExit(f"Refusing to overwrite existing file: {OUTPUT}")
    OUTPUT.write_text(render(), encoding="utf-8")
    print(f"Created {OUTPUT}")
    print("Keep this file private; it contains the OTA password.")


if __name__ == "__main__":
    main()
