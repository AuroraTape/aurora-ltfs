"""Command names and options in start lines and recovery messages (issue #285).

The start lines and the recovery advice in the message catalogs still
named the old commands (mkltfs, ltfsck, ltfsindextool, ltfs), and ALB0253E
pointed at the rollback-mount-no-eod option altfs does not have. The
message IDs stay unchanged; this module pins the current command and
option names both in the catalogs and in the runtime start banners.
"""

import re
import subprocess
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[2]
_CATALOGS = sorted((_ROOT / "messages").glob("*/*.txt"))
_TIMEOUT = 60


def _run(*args):
    return subprocess.run(list(args), capture_output=True, text=True,
                          timeout=_TIMEOUT)


def _catalog_lines():
    """Return message ID -> defining line for active entries in the catalogs."""
    entries = {}
    for path in _CATALOGS:
        for line in path.read_text(encoding="utf-8").splitlines():
            if line.lstrip().startswith("//"):
                continue
            m = re.search(r"\b(A[A-Z]{2}\d{4}[EIWD]):string\b", line)
            if m:
                entries[m.group(1)] = line
    return entries


def test_catalogs_use_current_command_names():
    entries = _catalog_lines()
    old_command = re.compile(r"\b(mkltfs|ltfsck|ltfsindextool|ltfs)\b")
    stale = {mid: old_command.findall(line)
             for mid, line in entries.items() if old_command.search(line)}
    assert stale == {}, stale

    assert "Starting mkaltfs," in entries["AMK0001I"]
    assert "Starting altfsck," in entries["ACK0001I"]
    assert "Starting altfsindextool," in entries["AIX0001I"]

    # ACK0072E is intentionally not listed: it tells users to run altfs (checked below).
    for mid in ("ALB0047E", "ALB0108E", "ALB0147E", "ALB0238E",
                "ALB0253E", "ALX0001E", "ACK0065E", "ACK0071E"):
        assert "altfsck" in entries[mid], (mid, entries[mid])


def test_rollback_advice_names_existing_altfs_options():
    """ALB0253E told users to run `ltfs -o rollback-mount-no-eod`, which
    does not exist; it must name the real altfs options instead."""
    entries = _catalog_lines()
    advice = entries["ALB0253E"]
    assert "altfsck" in advice
    assert "--salvage-rollback-points" in advice
    assert re.search(r"\baltfs\b", advice), advice
    assert "-o rollback_mount=<gen>" in advice
    assert "-o force_mount_no_eod" in advice
    assert "rollback-mount-no-eod" not in advice

    # ACK0072E gave the old `ltfs` command name with the right option.
    assert re.search(r"\baltfs\b", entries["ACK0072E"]), entries["ACK0072E"]


def test_start_banners_name_the_current_command(tmp_path):
    tape = tmp_path / "tape"
    tape.mkdir()
    out = tmp_path / "out"
    out.mkdir()

    fmt = _run("mkaltfs", "-e", "file", "-d", str(tape),
               "-s", "CMDNAM", "-n", "cmdnames", "-f")
    assert fmt.returncode == 0, fmt.stderr
    text = fmt.stdout + fmt.stderr
    assert "AMK0001I Starting mkaltfs," in text
    assert "Starting mkltfs" not in text

    check = _run("altfsck", "-e", "file", str(tape))
    assert check.returncode in (0, 1), check.stderr
    text = check.stdout + check.stderr
    assert "ACK0001I Starting altfsck," in text
    assert not re.search(r"\bStarting ltfsck\b", text)

    capture = _run("altfsindextool", "-e", "file", "-d", str(tape),
                   f"--output-dir={out}")
    assert capture.returncode == 0, capture.stderr
    text = capture.stdout + capture.stderr
    assert "AIX0001I Starting altfsindextool," in text
    assert "Starting ltfsindextool" not in text
