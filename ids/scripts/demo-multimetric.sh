#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
BIN=${1:-build/ids-poc}
OUT=out/multimetric
mkdir -p "$OUT"
python3 scripts/multimetric.py "$OUT"
for name in normal anomalies; do
  "$BIN" config/multimetric.json "$OUT/$name.jsonl" "$OUT/$name-events.jsonl" "$OUT/$name-metrics.json"
  echo "--- $name ---"
  python3 -m json.tool "$OUT/$name-metrics.json"
done
python3 - "$OUT/anomalies-events.jsonl" <<'PY'
import json
import sys
print('--- SECURITY_EVENT: device | metric | code | severity ---')
with open(sys.argv[1], encoding='utf-8') as events:
    for line in events:
        p = json.loads(line)['payload']
        print(p['deviceId'], p['details'].get('metric', '-'), p['code'], p['severity'], sep=' | ')
PY
printf '\nFull JSONL journal: %s/anomalies-events.jsonl\n' "$OUT"
