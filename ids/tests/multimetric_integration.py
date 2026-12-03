"""Check all five detectors for three metrics/profiles and combined publications."""
import json
import subprocess
import sys
import tempfile
import uuid
from collections import Counter
from pathlib import Path
from jsonschema import Draft202012Validator, FormatChecker

exe, root = sys.argv[1], Path(sys.argv[2])
sys.path.insert(0, str(root / 'scripts'))
from multimetric import PROFILES, normal, anomalies, combined_normal, sample, save

checker = FormatChecker()
assert not checker.conforms('not-a-date', 'date-time')
validators = [Draft202012Validator(json.loads((root / 'tests/schemas' / name).read_text()), format_checker=checker)
              for name in ('envelope.schema.json', 'security-event.schema.json')]
conf = root / 'config/multimetric.json'

with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)

    def run(rows, configuration=conf):
        save(tmp / 'input', rows)
        subprocess.run([exe, str(configuration), str(tmp/'input'), str(tmp/'events'), str(tmp/'metrics')], check=True)
        events = [json.loads(line) for line in (tmp/'events').read_text().splitlines()]
        metrics = json.loads((tmp/'metrics').read_text())
        assert metrics['rejected'] == 0 and metrics['emittedTotal'] == len(events)
        assert metrics['processed'] == sum(row['op'] == 'sample' for row in rows)
        assert len({e['messageId'] for e in events}) == len(events)
        assert [e['seq'] for e in events] == list(range(len(events)))
        for e in events:
            validators[0].validate(e)
            validators[1].validate(e['payload'])
            assert e['type'] == 'SECURITY_EVENT' and uuid.UUID(e['messageId']).version == 7
        return [e['payload'] for e in events], metrics

    events, metrics = run(normal())
    assert not events and metrics['processed'] == 363 and not metrics['detectionsByCode']
    events, metrics = run(anomalies())
    expected_codes = Counter({'VALUE_OUT_OF_RANGE': 2, 'SPIKE': 1, 'STUCK_VALUE': 1,
                              'DEVICE_LOST': 1, 'FLOOD_DETECTED': 1})
    assert metrics['processed'] == 270 and len(events) == 18
    assert metrics['emittedBySeverity'] == {'WARNING': 12, 'CRITICAL': 6}
    assert metrics['suppressed'] > 0 and metrics['tickLatency']['operations'] == 2
    units = {'temperature': 'Cel', 'humidity': '%', 'pressure': 'Pa'}
    for device, metric, base, _, spike, warning, critical, stuck in PROFILES:
        selected = [e for e in events if e['deviceId'] == device]
        assert Counter(e['code'] for e in selected) == expected_codes
        assert Counter(e['severity'] for e in selected) == {'WARNING': 4, 'CRITICAL': 2}
        by_code = {e['code']: e for e in selected}
        bounds = [e for e in selected if e['code'] == 'VALUE_OUT_OF_RANGE']
        assert [(e['severity'], e['details']['value']) for e in bounds] == [('WARNING', warning), ('CRITICAL', critical)]
        assert by_code['SPIKE']['details']['delta'] == abs(spike-base)
        assert by_code['STUCK_VALUE']['details']['value'] == stuck
        assert by_code['STUCK_VALUE']['details']['windowMs'] == 300000
        assert by_code['DEVICE_LOST']['details']['elapsedMs'] == 30001
        assert by_code['FLOOD_DETECTED']['details']['countAtLeast'] == 21
        for e in selected:
            if e['code'] in ('VALUE_OUT_OF_RANGE', 'SPIKE', 'STUCK_VALUE'):
                assert e['details']['metric'] == metric and e['details']['unit'] == units[metric]
            else:
                assert 'metric' not in e['details']

    # Same device with all three metrics: a publication is not three messages.
    cfg = json.loads(conf.read_text())
    profiles = cfg['devices']
    cfg['devices'] = {'sensor-combined': {'state': 'ACTIVE', 'periodMs': 5000,
        'metrics': {metric: profiles[device]['metrics'][metric] for device, metric, *_ in PROFILES}}}
    combined = tmp / 'combined.json'
    combined.write_text(json.dumps(cfg))
    events, metrics = run(combined_normal(), combined)
    assert not events and metrics['processed'] == 121 and not metrics['detectionsByCode']
    # Simultaneous WARNING (temperature) and CRITICAL (humidity); same rule/code
    # on one device is coalesced, with the critical metric winning.
    events, metrics = run([sample(0, 'sensor-combined', {'temperature': 85, 'humidity': 105, 'pressure': 101000})], combined)
    assert len(events) == 1 and metrics['detectionsByCode'] == {'VALUE_OUT_OF_RANGE': 2}
    assert events[0]['details']['metric'] == 'humidity' and events[0]['severity'] == 'CRITICAL'
    assert metrics['suppressed'] == 1
print('Multimetric: 3 profiles, 363 normal + 270 anomalous messages, 18 events, combined metrics and local schemas passed')
