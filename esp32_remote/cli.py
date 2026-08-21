"""Command-line interface for ESP32 REMOTE."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from .generator import (
    FIRMWARE,
    run_esphome,
)
from .profile import ProfileError, load_profile, sanitise_profile
from .web_ui import generated_web_ui


def _profile_command(args: argparse.Namespace) -> None:
    profile = load_profile(args.path)
    if args.profile_action == "validate":
        print(f"valid {profile['kind']} profile: {profile['id']}")
        return
    sanitised = sanitise_profile(profile)
    output = Path(args.output)
    if output.exists() and not args.force:
        raise FileExistsError(f"refusing to overwrite {output}; pass --force")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(sanitised, indent=2) + "\n", encoding="utf-8")
    print(f"wrote sanitised profile to {output}")


def _firmware_command(args: argparse.Namespace) -> None:
    action = "compile" if args.firmware_action == "build" else "run"
    extra = ["--device", args.device] if args.device else []
    with generated_web_ui():
        run_esphome(FIRMWARE, action, extra)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="esp32-remote")
    sub = parser.add_subparsers(dest="command", required=True)

    profile = sub.add_parser("profile", help="validate or sanitise a profile")
    profile_sub = profile.add_subparsers(dest="profile_action", required=True)
    validate = profile_sub.add_parser("validate")
    validate.add_argument("path")
    sanitise = profile_sub.add_parser("sanitise")
    sanitise.add_argument("path")
    sanitise.add_argument("--output", required=True)
    sanitise.add_argument("--force", action="store_true")

    firmware = sub.add_parser("firmware", help="build or flash the combined firmware")
    firmware_sub = firmware.add_subparsers(dest="firmware_action", required=True)
    for action in ("build", "flash"):
        action_parser = firmware_sub.add_parser(action)
        action_parser.add_argument("--device")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "profile":
            _profile_command(args)
        elif args.command == "firmware":
            _firmware_command(args)
    except (OSError, ValueError, ProfileError) as error:
        parser.error(str(error))
    return 0


if __name__ == "__main__":
    sys.exit(main())
