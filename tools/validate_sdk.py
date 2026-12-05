#!/usr/bin/env python3
"""Run the MPC Plugin SDK validator for Xenia's ARM64-only package."""

import sys
from pathlib import Path


if len(sys.argv) < 3:
    raise SystemExit("usage: validate_sdk.py SDK_DIR PLUGIN_DIR [--params PARAMS_JSON] [--strict]")
sdk = Path(sys.argv.pop(1)).resolve()
sys.path.insert(0, str(sdk / "tools"))
import validate

# The SDK's generic validator requires both binaries. Xenia's JIT targets ARM64 on MPC.
# Leave the SDK's binary, manifest, skin, and version checks in place.
validate.REQUIRED_PLUGIN_KEYS = tuple(key for key in validate.REQUIRED_PLUGIN_KEYS if key != "file32")
raise SystemExit(validate.main())
