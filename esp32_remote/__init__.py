"""Host tooling for esp32-remote capture profiles and generated firmware."""

from .analysis import AmbiguousWakeProgram, infer_wake_program, summarise_trials
from .profile import ProfileError, load_profile, sanitise_profile, validate_profile

__all__ = [
    "AmbiguousWakeProgram",
    "ProfileError",
    "infer_wake_program",
    "load_profile",
    "sanitise_profile",
    "summarise_trials",
    "validate_profile",
]

__version__ = "0.1.0"
