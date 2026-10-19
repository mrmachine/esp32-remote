"""Generate temporary C++ headers for the embedded web interfaces."""

from __future__ import annotations

from contextlib import contextmanager
import gzip
from pathlib import Path
from typing import Iterator


ROOT = Path(__file__).resolve().parent.parent
PAGES = (
    ("components/esp32_remote_config/learner_ui", "LEARNER_UI"),
    ("components/esp32_remote_web/bridge_ui", "BRIDGE_UI"),
)
PAIRING_LIFECYCLE_MARKER = "/*{{PAIRING_LIFECYCLE}}*/"
PAIRING_LIFECYCLE_SOURCE = "components/pairing_lifecycle.js"


def compress_web_ui(source: bytes) -> bytes:
    return gzip.compress(source, compresslevel=9, mtime=0)


def render_web_ui_source(source: bytes, root: Path = ROOT) -> bytes:
    for marker, relative in (
        (PAIRING_LIFECYCLE_MARKER, PAIRING_LIFECYCLE_SOURCE),
        ("/*{{HID_REPORTS}}*/", "components/hid_reports.js"),
    ):
        if marker.encode() in source:
            source = source.replace(marker.encode(), (root / relative).read_bytes())
    return source


def render_header(symbol: str, compressed: bytes) -> str:
    rows = []
    for offset in range(0, len(compressed), 16):
        values = ", ".join(
            f"0x{value:02X}" for value in compressed[offset : offset + 16]
        )
        rows.append(f"  {values},")
    return (
        "#pragma once\n\n"
        "#include <cstddef>\n"
        "#include <cstdint>\n\n"
        "namespace esphome {\n\n"
        f"static constexpr uint8_t {symbol}_GZIP[] = {{\n"
        + "\n".join(rows)
        + "\n};\n"
        f"static constexpr size_t {symbol}_GZIP_SIZE = sizeof({symbol}_GZIP);\n\n"
        "}  // namespace esphome\n"
    )


def embed_web_ui(root: Path = ROOT) -> list[Path]:
    generated = []
    for relative, symbol in PAGES:
        base = root / relative
        source = render_web_ui_source(base.with_suffix(".html").read_bytes(), root)
        compressed = compress_web_ui(source)
        header = base.with_suffix(".h")
        header.write_text(render_header(symbol, compressed), encoding="utf-8")
        generated.append(header)
        print(f"{base.with_suffix('.html').relative_to(root)}: {len(compressed)} gzip bytes")
    return generated


@contextmanager
def generated_web_ui(root: Path = ROOT) -> Iterator[None]:
    headers = [(root / relative).with_suffix(".h") for relative, _ in PAGES]
    try:
        embed_web_ui(root)
        yield
    finally:
        for header in headers:
            header.unlink(missing_ok=True)
