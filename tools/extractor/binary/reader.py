from __future__ import annotations

import json
import subprocess
import sys
from functools import lru_cache
from typing import Dict


@lru_cache(maxsize=None)
def run_reader(*command: str) -> Dict[str, Dict]:
    proc = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
    if proc.returncode != 0:
        sys.exit(f"{command[0]} failed: {proc.stderr.strip()}")
    return json.loads(proc.stdout)
