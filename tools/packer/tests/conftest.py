import os
import sys
from pathlib import Path

import pytest

PACKER_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = PACKER_DIR.parents[1]
sys.path.insert(0, str(PACKER_DIR))


@pytest.fixture
def stock_upt():
    path = Path(os.environ.get("R1_STOCK_UPT", REPO_ROOT / ".." / "r1-2.0.upt"))
    if not path.is_file():
        pytest.skip(f"stock firmware not found at {path} (set R1_STOCK_UPT)")
    return path
