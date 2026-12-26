# SPDX-License-Identifier: GPL-3.0-or-later
"""Inject a delayed write error on the staging file, before rename."""

import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = r"""
#include "helix_fs.h"
#include "text_io.h"

bool helix::fs::storage_allowed(const char*, std::string_view) { return true; }
static int fault;
extern "C" int __wrap_fsync(int) {
    errno = fault;
    return -1;
}

int main() {
    using namespace helix::text_io;
    for (int err : {EIO, ENOSPC, EINVAL, ENOSYS, ENOTSUP}) {
        fault = err;
        if (!write_file("settings", "original")) return 1;
        bool ok = write_file_atomic("settings", "new", Durability::Fsync);
        if (err == EIO || err == ENOSPC) {
            if (ok || errno != err || read_file("settings") != "original") return 2;
        } else if (!ok || read_file("settings") != "new") return 3;
    }
}
"""


@pytest.mark.skipif(sys.platform != "linux" or not shutil.which("g++"),
                    reason="requires GNU linker --wrap and g++")
def test_staging_fsync_failure_keeps_previous_file(tmp_path):
    exe = tmp_path / "atomic-save"
    subprocess.run(
        ["g++", "-std=c++17", "-I", ROOT / "include", ROOT / "src/system/text_io.cpp",
         "-x", "c++", "-", "-Wl,--wrap=fsync", "-o", exe],
        input=DRIVER, text=True, cwd=tmp_path, check=True,
    )
    subprocess.run([exe], cwd=tmp_path, check=True)
    assert not list(tmp_path.glob("settings.*.tmp"))
