#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
BIN=${1:-build/ids-poc}
mkdir -p out
python3 scripts/scenarios.py out
for name in normal anomalies; do
  "$BIN" config/demo.json "out/$name.jsonl" "out/$name-events.jsonl" "out/$name-metrics.json"
  echo "--- $name ---"
  python3 -m json.tool "out/$name-metrics.json"
done
echo '--- SECURITY_EVENT ---'
cat out/anomalies-events.jsonl
