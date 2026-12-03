import json
import subprocess
import sys
import uuid
from pathlib import Path

messages = [json.loads(line) for line in subprocess.check_output([sys.argv[1]], text=True).splitlines()]
assert [m['payload']['state'] for m in messages] == ['ONLINE', 'DEGRADED', 'OFFLINE']
assert len({m['messageId'] for m in messages}) == 3
for msg in messages:
    assert uuid.UUID(msg['messageId']).version == 7
    assert msg['type'] == 'GATEWAY_STATUS'
    assert msg['gatewayId'] == 'gw-lab-main' and msg['bootId'] == 'boot-test-1234'
    assert msg['sentAt'].endswith('Z') and msg['signature'] is None
    if len(sys.argv) > 2 and sys.argv[2]:
        from jsonschema import Draft202012Validator, FormatChecker
        root = Path(sys.argv[2]) / 'mqtt'
        for path, obj in [(root/'envelope.schema.json', msg),
                          (root/'payloads/gateway-status.schema.json', msg['payload'])]:
            Draft202012Validator(json.loads(path.read_text()), format_checker=FormatChecker()).validate(obj)
print('PASS: shared heartbeat, freshness and status envelope')
