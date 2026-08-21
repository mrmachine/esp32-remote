#!/usr/bin/env python3
"""Generate the temporary C++ headers used by ESPHome builds."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from esp32_remote.web_ui import embed_web_ui


def main() -> None:
    embed_web_ui()


if __name__ == "__main__":
    main()
