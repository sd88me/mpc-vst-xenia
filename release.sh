#!/usr/bin/env bash
# Build and validate both local release archives from the SDK plugin.
set -euo pipefail
cd "$(dirname "$0")"
version="$(python3 -c 'import json; print(json.load(open("plugin.json"))["version"])')"
if [ "$#" -gt 1 ] || [ "${1:-$version}" != "$version" ]; then
  echo "usage: $0 [$version] (version from plugin.json)" >&2
  exit 1
fi
exec tools/package.sh
