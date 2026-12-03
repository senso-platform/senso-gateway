import json
import os
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

exe, profiles = sys.argv[1:]
with tempfile.TemporaryDirectory() as tmp:
    db = Path(tmp) / 'outbox.db'
    registry = Path(tmp) / 'registry.json'
    device = 'c73bb832-f019-4307-aa12-08f117504d73'
    registry.write_text(json.dumps({'devices': [dict(iot_id=device, device_uid='sensor-001',
        type='temperature_sensor', protocol='mqtt', state='ACTIVE')]}))
    env = dict(os.environ, SENSO_OUTBOX_DB=str(db))
    def run(value):
        p = subprocess.run([exe, profiles, str(registry)], env=env, text=True,
            input=json.dumps(dict(topic='gateway/input/'+device, payload={'temperature':value}))+'\n',
            capture_output=True, check=True)
        return [json.loads(line) for line in p.stdout.splitlines()]
    expected = run(130) + run(23.5)
    with sqlite3.connect(db) as conn:
        rows = [dict(topic=t, message=json.loads(p)) for t,p in conn.execute(
            'SELECT topic,payload FROM platform_outbox ORDER BY id')]
        assert rows == expected
        assert len({x['message']['messageId'] for x in rows}) == len(rows)
        assert any(x['message']['type']=='SECURITY_EVENT' for x in rows)
print('Outbox preserves exact envelopes across gateway restarts')
