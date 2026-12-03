import json
import subprocess
import sys
import tempfile
from pathlib import Path

exe, root = sys.argv[1], Path(sys.argv[2])
sys.path.insert(0, str(root / 'scripts'))
from scenarios import sample, normal, anomalies, save

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    conf = root / 'config/demo.json'

    def run(rows, expected=0):
        save(tmp / 'input', rows)
        p = subprocess.run([exe, str(conf), str(tmp/'input'), str(tmp/'events'), str(tmp/'metrics')], capture_output=True, text=True)
        assert p.returncode == expected, p.stderr
        es = [json.loads(s) for s in (tmp/'events').read_text().splitlines()]
        m = json.loads((tmp/'metrics').read_text())
        assert m['emittedTotal'] == len(es)
        return es, m

    es, m = run(normal())
    assert es == [] and m['processed'] == 121 and m['rejected'] == 0
    es, m = run(anomalies())
    assert m['emittedByCode'] == {'VALUE_OUT_OF_RANGE':2,'SPIKE':1,'STUCK_VALUE':1,'DEVICE_LOST':1,'FLOOD_DETECTED':1}
    assert len(es)==6 and m['emittedBySeverity']=={'WARNING':4,'CRITICAL':2}
    assert m['emittedByCode']['VALUE_OUT_OF_RANGE'] == 2
    assert m['emittedByCode']['DEVICE_LOST'] == 1
    assert m['suppressed'] > 0 and m['ingestLatency']['operations'] == m['processed']
    assert len({e['messageId'] for e in es}) == len(es)
    assert [e['seq'] for e in es] == list(range(len(es)))
    assert len({e['bootId'] for e in es}) == 1
    assert es[-1]['payload']['detectedAt'].endswith('00:06:00.001Z')
    assert all(e['payload']['details']['ruleId'].startswith('A-0') for e in es)
    cfg = json.loads(conf.read_text())
    cfg['version'] = '0.2'
    cfg['devices']['sensor-001']['metrics']['temperature']['warningMax'] = 30
    good = tmp/'good.json'; good.write_text(json.dumps(cfg))
    cfg['devices']['sensor-001']['periodMs'] = 0
    bad = tmp/'bad.json'; bad.write_text(json.dumps(cfg))
    es, m = run([sample(0,20),dict(op='reload',atMs=1000,path=str(bad)),sample(5000,25),dict(op='reload',atMs=6000,path=str(good)),sample(7000,35),dict(op='rollback',atMs=8000),sample(9000,35)],3)
    assert len(es)==1 and es[0]['payload']['code']=='VALUE_OUT_OF_RANGE'
    assert m['rejected']==1 and m['configOrStateChanges']==2
    es, m = run([sample(0,20),sample(1000,20,'unknown'),dict(op='sample',atMs=2000,deviceId='sensor-001',metrics={'other':1}),sample(5000,21),sample(4999,21)],3)
    assert es==[] and m['rejected']==3 and m['processed']==2
    es, m = run([dict(op='state',atMs=0,deviceId='sensor-001',state='BLOCKED'),dict(op='tick',atMs=60000),sample(65000,120),dict(op='state',atMs=70000,deviceId='sensor-001',state='ACTIVE'),dict(op='tick',atMs=100001)])
    assert len(es)==1 and es[0]['payload']['code']=='DEVICE_LOST'
    # Full five-minute windows across 100 devices, without real-time sleeps.
    cfg=json.loads(conf.read_text())
    profile=cfg['devices']['sensor-001']
    cfg['devices']={f'sensor-{i:03}':profile for i in range(100)}
    conf=tmp/'100-devices.json'; conf.write_text(json.dumps(cfg))
    es,m=run([sample(i*50,20+(i//100%10)*.5,f'sensor-{i%100:03}') for i in range(12000)])
    assert not es and m['processed']==12000 and m['rejected']==0
print('Integration: all 5 codes, normal data, state, configuration and invalid input passed')
