"""Message ID checks accept the deeper debug letters D/C/B/A.

Issue #244 gives debug messages four level letters: D (3), C (4), B (5) and
A (6). The validator regex and the message-checker header generator must
know all of them, while still rejecting an unknown severity letter.
"""

import importlib.util
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEBUG_SEVERITIES = "DCBA"
ALL_SEVERITIES = "EIWDCBA"


def _load_validator():
    spec = importlib.util.spec_from_file_location(
        "validate_error_messages", ROOT / "validate_error_messages.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_validator_accepts_debug_level_letters():
    """The source and bundle regexes accept E/W/I/D/C/B/A and reject others."""
    v = _load_validator()
    lines = [f'\t\tALC0001{sev}:string {{ "message" }}'
             for sev in ALL_SEVERITIES]
    assert v.bundle_ids(lines) == {f"ALC0001{sev}" for sev in ALL_SEVERITIES}
    for sev in ALL_SEVERITIES:
        mid = f"ALC0001{sev}"
        m = v.re_msgid_source.search(f"ltfsmsg({mid});")
        assert m is not None and m.group(1) == mid
    for sev in DEBUG_SEVERITIES:
        assert v.re_msgid_source.search(f"ltfsmsg(AFSA001{sev});")
        assert v.re_msgid_source.search(f"ltfsmsg(AFSAA01{sev});")
    for sev in "FGHJKLMNOPQRSTUVXYZ":
        assert v.re_msgid_source.search(f"ltfsmsg(ALC0001{sev});") is None
        assert v.bundle_ids([f'\t\tALC0001{sev}:string {{ "m" }}']) == set()


def test_validator_repository_is_consistent():
    """Every ID in the catalogs and source matches, including C/B/A."""
    r = subprocess.run(
        [sys.executable, str(ROOT / "validate_error_messages.py")],
        cwd=ROOT, capture_output=True, text=True, timeout=60,
    )
    assert r.returncode == 0, r.stdout + r.stderr
    assert "All message IDs are consistent." in r.stdout


def test_message_checker_generator_includes_debug_level_ids():
    """print_error_messages.py emits defines for the demoted C/B/A IDs."""
    r = subprocess.run(
        [sys.executable, str(ROOT / "messages" / "print_error_messages.py")],
        cwd=ROOT, capture_output=True, text=True, timeout=60,
    )
    assert r.returncode == 0, r.stderr
    defined = set(re.findall(
        r"^#define (A[A-Z]{2}[0-9A-Z]{4}[EWIDCBA]) ", r.stdout, re.M))
    for mid in ("ALB0122C", "ALB0124C", "ATF0100C",
                "ATF0006B", "ATF0017B", "ATF0015A"):
        assert mid in defined, mid
    for sev in DEBUG_SEVERITIES:
        assert any(mid.endswith(sev) for mid in defined), sev
