import json
import subprocess
import tempfile
import sys
import uuid
from pathlib import Path
from jsonschema import Draft202012Validator, FormatChecker

exe, root = sys.argv[1], Path(sys.argv[2])
sys.path.insert(0, str(root/'scripts'))
from scenarios import anomalies, save
checker = FormatChecker()
assert not checker.conforms('not-a-date', 'date-time'), 'Install jsonschema date-time format dependency'
schema_paths = ([Path(p) for p in sys.argv[3:5]] if len(sys.argv) == 5 else
                [root / 'tests/schemas' / f for f in
                 ['envelope.schema.json', 'security-event.schema.json']])
validators = []
for path in schema_paths:
    schema = json.loads(path.read_text())
    Draft202012Validator.check_schema(schema)
    validators.append(Draft202012Validator(schema, format_checker=checker))
with tempfile.TemporaryDirectory() as tmp:
    tmp=Path(tmp)
    save(tmp/'input', anomalies())
    subprocess.run([exe,str(root/'config/demo.json'),str(tmp/'input'),str(tmp/'events'),str(tmp/'metrics')],check=True)
    events=[json.loads(s) for s in (tmp/'events').read_text().splitlines()]
    assert events
    for e in events:
        validators[0].validate(e)
        validators[1].validate(e['payload'])
        assert uuid.UUID(e['messageId']).version==7
        assert e['type']=='SECURITY_EVENT' and e['signature'] is None
        assert e['sentAt'].endswith('Z') and e['payload']['detectedAt'].endswith('Z')
    bad=dict(events[0]['payload'],eventId='not-allowed')
    assert not validators[1].is_valid(bad)
    assert len({e['messageId'] for e in events}) == len(events)
    for e in events:
        assert e['gatewayId'] == 'gw-lab-main'
        assert e['sentAt'].endswith('Z')
        assert e['bootId'] == events[0]['bootId']
        assert len(json.dumps(e, ensure_ascii=False).encode('utf-8')) <= 256 * 1024
    assert [e['seq'] for e in events] == list(range(len(events)))
    for key in ('bootId', 'gatewayId', 'messageId'):
        invalid = dict(events[0])
        del invalid[key]
        assert not validators[0].is_valid(invalid)
print(f'Contract: {len(events)} envelopes and payloads validated against {schema_paths}')
