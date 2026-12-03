import json
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

exe, profiles = sys.argv[1:3]
contracts = Path(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3] else None
id_ = 'c73bb832-f019-4307-aa12-08f117504d73'
row = dict(iot_id=id_, device_uid='sensor-001', type='temperature_sensor',
           protocol='mqtt', state='ACTIVE')

def sample(value, id=id_):
    return dict(topic='gateway/input/' + id, payload={'temperature': value})

with tempfile.TemporaryDirectory() as tmp:
    registry = Path(tmp) / 'registry.json'
    def run(rows, inputs):
        registry.write_text(json.dumps({'devices': rows, 'limit': 100, 'offset': 0}))
        proc = subprocess.run([exe, profiles, str(registry)],
                              input=''.join(json.dumps(x) + '\n' for x in inputs),
                              text=True, capture_output=True)
        return proc, [json.loads(x) for x in proc.stdout.splitlines()]

    proc, output = run([row], [sample(23.5), sample(130), {'tick': True}])
    assert proc.returncode == 0, proc.stderr
    messages = [x['message'] for x in output]
    types = [x['type'] for x in messages]
    assert types[:3] == ['DEVICE_DISCOVERED', 'TELEMETRY', 'TELEMETRY'], types
    assert types.count('DEVICE_DISCOVERED') == 1
    assert 'SECURITY_EVENT' in types
    assert any(x['payload']['code'] == 'VALUE_OUT_OF_RANGE' and
               x['payload']['severity'] == 'CRITICAL' for x in messages
               if x['type'] == 'SECURITY_EVENT')
    assert messages[0]['payload']['deviceId'] == id_
    assert messages[0]['payload']['deviceType'] == 'TEMPERATURE_SENSOR'
    assert messages[1]['payload']['samples'][0]['metrics'] == {'temperature': 23.5}
    for i, record in enumerate(output):
        msg = record['message']
        assert uuid.UUID(msg['messageId']).version == 7
        assert msg['seq'] == i and msg['bootId'] == messages[0]['bootId']
        assert msg['sentAt'].endswith('Z') and msg['signature'] is None
        assert msg['schemaVersion'] == 1 and msg['gatewayId'] == 'gw-lab-main'
        assert record['topic'] == 'senso/v1/gw/gw-lab-main/' + (
            'telemetry' if msg['type'] == 'TELEMETRY' else 'events')
        payload = msg['payload']
        assert (payload['samples'][0] if msg['type'] == 'TELEMETRY' else payload)['deviceId'] == id_
        if contracts:
            from jsonschema import Draft202012Validator, FormatChecker
            for path, obj in [(contracts / 'mqtt/envelope.schema.json', msg),
                              (contracts / 'mqtt/payloads' / (msg['type'].lower().replace('_', '-') + '.schema.json'), payload)]:
                Draft202012Validator(json.loads(path.read_text()), format_checker=FormatChecker()).validate(obj)
    assert len({x['messageId'] for x in messages}) == len(messages)
    for state in ('BLOCKED', 'SUSPENDED', 'DELETED'):
        proc, output = run([dict(row, state=state)], [sample(23.5)])
        assert proc.returncode == 1 and not output, proc.stderr
    for invalid in [sample(23.5, 'unknown'), sample('not a number'),
                    dict(topic='gateway/input/'+id_, payload={'unknown': 1}),
                    dict(topic='devices/'+id_+'/telemetry', payload={'temperature': 1}),
                    dict(topic='gateway/input/'+id_, payload={})]:
        proc, output = run([row], [invalid])
        assert proc.returncode == 1 and not output, proc.stderr
    for rows in [[], [row, row], [dict(row, iot_id='bad')]]:
        proc, output = run(rows, [sample(23.5)])
        assert proc.returncode == 2 and not output, proc.stderr
print('Gateway adapter: UUID mapping, discovery, telemetry, IDS, invalid and blocked input OK')
print('Schema validation:', str(contracts) if contracts else 'not run (no external contracts checkout)')
