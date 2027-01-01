"""Plugin ABI validation (issue #329).

A plugin loaded by plugin_load() must export <prefix>_get_plugin_abi()
returning a descriptor whose magic, plugin type, ABI version and operation
table size match the host. The host validates the descriptor before it calls
<prefix>_get_ops() or reads the operation table. These tests build small
plugin shared libraries with the installed headers and load them through
altfschanger (changer plugins) and altfs (tape and iosched plugins). They
cover a matching plugin, old plugins without a descriptor, unsupported ABI
versions, shorter and longer tables, wrong types, invalid descriptors, and
missing or NULL required symbols.
"""

import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from common.changer import ALTFSCHANGER  # noqa: E402

_TIMEOUT = 30


# ---------- fixture plugin sources ----------


_CHANGER_PLUGIN_HEAD = """
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "libltfs/plugin_abi.h"
#include "libaltfschanger/changer_ops.h"

static int fake_get_device_list(struct tc_drive_info *buf, int count)
{
	(void)buf;
	(void)count;
	return 0;
}

static struct changer_ops fake_ops = {
	.get_device_list = fake_get_device_list,
};
"""

_CHANGER_OPS = "struct changer_ops *changer_get_ops(void) { return &fake_ops; }\n"
_CHANGER_OPS_NULL = "struct changer_ops *changer_get_ops(void) { return NULL; }\n"
# If the loader calls get_ops() for a plugin it must reject, the child dies
# by SIGABRT instead of returning altfschanger's operational error (8).
_CHANGER_OPS_TRAP = "struct changer_ops *changer_get_ops(void) { abort(); }\n"
_CHANGER_MESSAGES = (
    "const char *changer_get_message_bundle_name(void **message_data) "
    "{ *message_data = NULL; return NULL; }\n"
)
_CHANGER_ABI = (
    "LTFS_DEFINE_PLUGIN_ABI(changer_get_plugin_abi, "
    "LTFS_PLUGIN_TYPE_CHANGER, struct changer_ops)\n"
)


def _changer_descriptor(
    magic="LTFS_PLUGIN_ABI_MAGIC",
    version="LTFS_PLUGIN_ABI_VERSION",
    plugin_type="LTFS_PLUGIN_TYPE_CHANGER",
    table_size="sizeof(struct changer_ops)",
    reserved="0",
):
    return f"""
static const struct ltfs_plugin_abi fake_abi = {{
	.magic = {magic},
	.abi_version = {version},
	.type = {plugin_type},
	.table_size = (uint32_t)({table_size}),
	.reserved = {reserved},
}};

const struct ltfs_plugin_abi *changer_get_plugin_abi(void) {{ return &fake_abi; }}
"""


def _build_plugin(tmp_path, name, source):
    """Compile one fixture plugin against the installed libaltfs headers."""
    src = tmp_path / f"{name}.c"
    src.write_text(source)
    suffix = ".dylib" if sys.platform == "darwin" else ".so"
    out = tmp_path / f"{name}{suffix}"

    raw = [os.environ.get("CC")] if os.environ.get("CC") else []
    compiler = None
    for candidate in raw + ["cc", "gcc", "clang"]:
        if not candidate:
            continue
        parts = shlex.split(candidate)
        if parts and shutil.which(parts[0]):
            compiler = parts
            break
    if compiler is None:
        pytest.skip("no C compiler available to build the plugin ABI fixtures")

    root = Path(__file__).resolve().parents[2]
    include_dirs = []
    prefix = os.environ.get("ALTFS_PREFIX")
    if prefix:
        include_dirs.append(Path(prefix) / "include" / "aurora-ltfs")
    include_dirs += [root / "src", root]
    includes = [f"-I{d}" for d in include_dirs if d.is_dir()]

    cmd = list(compiler)
    cmd += ["-dynamiclib", "-fPIC"] if sys.platform == "darwin" else ["-shared", "-fPIC"]
    # libaltfs headers expect the same feature macro the build uses (_GNU_SOURCE).
    cmd += ["-D_GNU_SOURCE"] + includes + ["-o", str(out), str(src)]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=_TIMEOUT)
    assert proc.returncode == 0, f"cannot compile plugin fixture {name}:\n{proc.stderr}"
    return out


def _changer_plugin(
    tmp_path,
    name,
    *,
    abi_source=_CHANGER_ABI,
    ops_source=_CHANGER_OPS,
    messages_source=_CHANGER_MESSAGES,
):
    return _build_plugin(
        tmp_path,
        name,
        _CHANGER_PLUGIN_HEAD + abi_source + ops_source + messages_source,
    )


def _run_changer(tmp_path, plugin, *args):
    config = tmp_path / "altfs.conf"
    config.write_text(f"plugin changer fake {plugin}\n")
    return subprocess.run(
        [ALTFSCHANGER, "-i", str(config), "-e", "fake", *args],
        capture_output=True,
        text=True,
        timeout=_TIMEOUT,
    )


def _assert_changer_rejected(proc, message_id):
    # SIGABRT from a trap get_ops() is -6, not 8.
    assert proc.returncode == 8, (proc.returncode, proc.stdout, proc.stderr)
    assert message_id in proc.stderr, proc.stderr


# ---------- valid plugin ----------


def test_matching_plugin_loads(tmp_path):
    plugin = _changer_plugin(tmp_path, "matching")
    proc = _run_changer(tmp_path, plugin, "list")
    assert proc.returncode == 0, proc.stderr
    assert "ACH0005I" in proc.stderr
    assert "ALP013" not in proc.stderr


# ---------- ABI descriptor mismatches ----------


def test_old_plugin_without_descriptor_is_rejected(tmp_path):
    plugin = _changer_plugin(
        tmp_path, "old", abi_source="", ops_source=_CHANGER_OPS_TRAP
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0132E")


@pytest.mark.parametrize("version", ["1", "LTFS_PLUGIN_ABI_VERSION + 1"])
def test_unsupported_abi_version_is_rejected(tmp_path, version):
    plugin = _changer_plugin(
        tmp_path,
        "version",
        abi_source=_changer_descriptor(version=version),
        ops_source=_CHANGER_OPS_TRAP,
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0135E")


@pytest.mark.parametrize(
    "table_size",
    [
        "sizeof(struct changer_ops) - sizeof(void *)",
        "sizeof(struct changer_ops) + sizeof(void *)",
    ],
    ids=["shorter", "longer"],
)
def test_table_size_mismatch_is_rejected(tmp_path, table_size):
    plugin = _changer_plugin(
        tmp_path,
        "size",
        abi_source=_changer_descriptor(table_size=table_size),
        ops_source=_CHANGER_OPS_TRAP,
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0136E")


def test_wrong_plugin_type_is_rejected(tmp_path):
    plugin = _changer_plugin(
        tmp_path,
        "type",
        abi_source=_changer_descriptor(plugin_type="LTFS_PLUGIN_TYPE_IOSCHED"),
        ops_source=_CHANGER_OPS_TRAP,
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0134E")


@pytest.mark.parametrize(
    "abi_source",
    [
        "const struct ltfs_plugin_abi *changer_get_plugin_abi(void) { return NULL; }\n",
        _changer_descriptor(magic="0"),
        _changer_descriptor(reserved="1"),
    ],
    ids=["null-descriptor", "bad-magic", "reserved-nonzero"],
)
def test_invalid_descriptor_is_rejected(tmp_path, abi_source):
    plugin = _changer_plugin(
        tmp_path, "invalid", abi_source=abi_source, ops_source=_CHANGER_OPS_TRAP
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0133E")


# ---------- missing or NULL required symbols ----------


def test_missing_ops_symbol_is_rejected(tmp_path):
    plugin = _changer_plugin(
        tmp_path, "no-ops", abi_source=_CHANGER_ABI, ops_source=""
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0007E")


def test_missing_message_bundle_symbol_is_rejected(tmp_path):
    plugin = _changer_plugin(
        tmp_path, "no-messages", abi_source=_CHANGER_ABI, messages_source=""
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0009E")


def test_null_ops_table_is_rejected(tmp_path):
    plugin = _changer_plugin(
        tmp_path, "null-ops", abi_source=_CHANGER_ABI, ops_source=_CHANGER_OPS_NULL
    )
    proc = _run_changer(tmp_path, plugin, "list")
    _assert_changer_rejected(proc, "ALP0008E")


def test_null_required_operation_is_rejected(tmp_path):
    plugin = _build_plugin(
        tmp_path,
        "null-op",
        """
#include <stddef.h>
#include <stdint.h>
#include "libltfs/plugin_abi.h"
#include "libaltfschanger/changer_ops.h"

static struct changer_ops empty_ops;

struct changer_ops *changer_get_ops(void) { return &empty_ops; }
const char *changer_get_message_bundle_name(void **message_data)
{ *message_data = NULL; return NULL; }
LTFS_DEFINE_PLUGIN_ABI(changer_get_plugin_abi, LTFS_PLUGIN_TYPE_CHANGER, struct changer_ops)
""",
    )
    # A layer command opens the changer, which checks the required operations
    # before it ever calls one.
    proc = _run_changer(tmp_path, plugin, "-d", "/nonexistent", "inventory")
    assert proc.returncode == 8, (proc.returncode, proc.stdout, proc.stderr)
    assert "ACL0001E" in proc.stderr, proc.stderr


# ---------- tape and iosched plugins through altfs ----------


def _run_altfs(tmp_path, plugins, options):
    config = tmp_path / "altfs.conf"
    config.write_text(
        "".join(f"plugin {plugin_type} fake {plugin}\n"
                for plugin_type, plugin in plugins)
    )
    mountpoint = tmp_path / "mnt"
    mountpoint.mkdir(exist_ok=True)
    cmd = ["altfs", "-o", f"config_file={config}"]
    for option in options:
        cmd += ["-o", option]
    cmd += ["-o", f"work_directory={tmp_path / 'work'}", str(mountpoint)]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=_TIMEOUT)


_TAPE_OPS_TRAP = "struct tape_ops *tape_dev_get_ops(void) { abort(); }\n"
_TAPE_MESSAGES = (
    "const char *tape_dev_get_message_bundle_name(void **message_data) "
    "{ *message_data = NULL; return NULL; }\n"
)


def _tape_plugin(tmp_path, name, *, abi_source=""):
    source = (
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "#include <stdlib.h>\n"
        '#include "libltfs/plugin_abi.h"\n'
        '#include "libltfs/tape_ops.h"\n'
        + abi_source
        + _TAPE_OPS_TRAP
        + _TAPE_MESSAGES
    )
    return _build_plugin(tmp_path, name, source)


def _tape_descriptor(version="LTFS_PLUGIN_ABI_VERSION"):
    return f"""
static const struct ltfs_plugin_abi fake_abi = {{
	.magic = LTFS_PLUGIN_ABI_MAGIC,
	.abi_version = {version},
	.type = LTFS_PLUGIN_TYPE_TAPE,
	.table_size = (uint32_t)sizeof(struct tape_ops),
	.reserved = 0,
}};

const struct ltfs_plugin_abi *tape_dev_get_plugin_abi(void) {{ return &fake_abi; }}
"""


def test_tape_plugin_without_descriptor_is_rejected(tmp_path):
    plugin = _tape_plugin(tmp_path, "tape-old")
    proc = _run_altfs(
        tmp_path,
        [("tape", plugin)],
        ["tape_backend=fake", "iosched_backend=fake"],
    )
    # SIGABRT from the trap tape_dev_get_ops() is -6, not altfs's exit status 1.
    assert proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr)
    assert "ALP0132E" in proc.stderr, proc.stderr
    assert "AFS0050E" in proc.stderr, proc.stderr


@pytest.mark.parametrize("version", ["1", "LTFS_PLUGIN_ABI_VERSION + 1"])
def test_tape_unsupported_abi_version_is_rejected(tmp_path, version):
    plugin = _tape_plugin(
        tmp_path, "tape-bad-version", abi_source=_tape_descriptor(version=version)
    )
    proc = _run_altfs(
        tmp_path,
        [("tape", plugin)],
        ["tape_backend=fake", "iosched_backend=fake"],
    )
    assert proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr)
    assert "ALP0135E" in proc.stderr, proc.stderr
    assert "AFS0050E" in proc.stderr, proc.stderr


def test_iosched_unsupported_abi_version_is_rejected_before_ops_access(tmp_path):
    plugin = _build_plugin(
        tmp_path,
        "iosched-bad-version",
        """
#include <stdint.h>
#include <stdlib.h>
#include "libltfs/plugin_abi.h"
#include "libltfs/iosched_ops.h"

/* get_ops() aborts if the loader calls it before rejecting the descriptor. */
struct iosched_ops *iosched_get_ops(void) { abort(); }
const char *iosched_get_message_bundle_name(void **message_data)
{ *message_data = NULL; return NULL; }

static const struct ltfs_plugin_abi fake_abi = {
	.magic = LTFS_PLUGIN_ABI_MAGIC,
	.abi_version = 1,
	.type = LTFS_PLUGIN_TYPE_IOSCHED,
	.table_size = (uint32_t)sizeof(struct iosched_ops),
	.reserved = 0,
};
const struct ltfs_plugin_abi *iosched_get_plugin_abi(void) { return &fake_abi; }
""",
    )
    index = tmp_path / "empty.index"
    index.write_bytes(b"")
    proc = _run_altfs(
        tmp_path,
        [("iosched", plugin)],
        ["iosched_backend=fake", f"index_file={index}"],
    )
    assert proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr)
    assert "ALP0135E" in proc.stderr, proc.stderr
    assert "AFS0051E" in proc.stderr, proc.stderr
