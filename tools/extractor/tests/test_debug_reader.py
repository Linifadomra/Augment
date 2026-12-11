"""
extractor/tests/test_debug_reader.py

DwarfBackend and PdbBackend with the native reader (tools/debug_reader).

Checks:
  - The reader's JSON is returned as-is, in the reader's order
  - The binary path is passed to the reader
  - The reader runs once for both extract_rvas and extract_struct_layouts
  - A failing reader stops the extraction
  - PdbBackend asks the reader for PDB symbols and returns them in order
  - On a sample compiled from two source files, with and without type
    units, the reader and the llvm-dwarfdump text path agree.
    Needs AUGMENT_DEBUG_READER, clang++ and llvm-dwarfdump.
"""

import json
import os
import shutil
import stat
import subprocess
import sys
from pathlib import Path

import pytest

from extractor.binary import dwarf
from extractor.binary.dwarf import DwarfBackend
from extractor.binary.pdb import PdbBackend

_SAMPLES = [
    Path(__file__).parent / "fixtures" / "debug_reader_sample.cpp",
    Path(__file__).parent / "fixtures" / "debug_reader_sample_extra.cpp",
]

_OUTPUT = {
    "rvas": {"_ZN3Foo3barEi": 4352, "main": 4096, "_ZN3Foo3bazEv": 4608},
    "structs": {
        "Foo": {
            "size": 16,
            "fields": {
                "mNext": {"offset": 8, "kind": "ptr", "view": "Foo"},
                "mAction": {"offset": 0, "kind": "i16"},
            },
        }
    },
}


def _fake_reader(tmp_path, output=_OUTPUT, status=0):
    log = tmp_path / "calls.txt"
    script = tmp_path / "reader.py"
    script.write_text(
        f"#!{sys.executable}\n"
        "import sys\n"
        f"open({str(log)!r}, 'a').write(' '.join(sys.argv[1:]) + '\\n')\n"
        f"sys.stdout.write({json.dumps(output)!r})\n"
        f"sys.exit({status})\n"
    )
    script.chmod(script.stat().st_mode | stat.S_IXUSR)
    return str(script), log


def test_reader_rvas_returned_in_order(tmp_path):
    reader, _ = _fake_reader(tmp_path)
    result = DwarfBackend(reader=reader).extract_rvas("/fake/game")
    assert result == _OUTPUT["rvas"]
    assert list(result) == list(_OUTPUT["rvas"])


def test_reader_struct_layouts_returned_in_order(tmp_path):
    reader, _ = _fake_reader(tmp_path)
    result = DwarfBackend(reader=reader).extract_struct_layouts("/fake/game")
    assert result == _OUTPUT["structs"]
    assert list(result["Foo"]["fields"]) == ["mNext", "mAction"]


def test_reader_runs_once_per_binary(tmp_path):
    reader, log = _fake_reader(tmp_path)
    backend = DwarfBackend(reader=reader)
    backend.extract_rvas("/fake/game")
    backend.extract_struct_layouts("/fake/game")
    assert log.read_text().splitlines() == ["/fake/game"]


def test_reader_failure_stops_extraction(tmp_path):
    reader, _ = _fake_reader(tmp_path, status=1)
    with pytest.raises(SystemExit):
        DwarfBackend(reader=reader).extract_rvas("/fake/game")


def test_pdb_rvas_come_from_the_reader(tmp_path):
    reader, log = _fake_reader(tmp_path)
    result = PdbBackend(reader=reader).extract_rvas("/fake/game.pdb")
    assert result == _OUTPUT["rvas"]
    assert list(result) == list(_OUTPUT["rvas"])
    assert log.read_text().splitlines() == ["--pdb /fake/game.pdb"]


def test_pdb_reader_failure_stops_extraction(tmp_path):
    reader, _ = _fake_reader(tmp_path, status=1)
    with pytest.raises(SystemExit):
        PdbBackend(reader=reader).extract_rvas("/fake/game.pdb")


@pytest.mark.parametrize("flags", [[], ["-fdebug-types-section"]])
def test_reader_matches_text_path(tmp_path, flags):
    reader = os.environ.get("AUGMENT_DEBUG_READER")
    compiler = shutil.which("clang++")
    if not reader or not compiler or not dwarf._DWARFDUMP:
        pytest.skip("needs AUGMENT_DEBUG_READER, clang++ and llvm-dwarfdump")

    binary = tmp_path / "sample"
    sources = [str(s) for s in _SAMPLES]
    subprocess.run([compiler, "-std=c++17", "-g", "-O1", *flags, *sources, "-o", str(binary)], check=True)

    text = DwarfBackend()
    native = DwarfBackend(reader=reader)
    want_rvas = text.extract_rvas(str(binary))
    want_layouts = text.extract_struct_layouts(str(binary))
    assert "c_entry" in want_rvas
    assert "Actor" in want_layouts
    assert "Camera" in want_layouts

    got_rvas = native.extract_rvas(str(binary))
    got_layouts = native.extract_struct_layouts(str(binary))
    assert got_rvas == want_rvas
    assert list(got_rvas) == list(want_rvas)
    assert got_layouts == want_layouts
    assert list(got_layouts) == list(want_layouts)
    for name, layout in want_layouts.items():
        assert list(got_layouts[name]["fields"]) == list(layout["fields"])
