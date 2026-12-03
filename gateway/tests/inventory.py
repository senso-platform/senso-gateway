"""Validate complete presence snapshots against a real IoT-ID and optional platform schemas."""
import json
import os
import secrets
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.request
import urllib.error
from pathlib import Path

from live_registry import stop

iot, gateway, profiles = (str(Path(x).resolve()) for x in sys.argv[1:4])
contracts = Path(sys.argv[4]) if len(sys.argv) > 4 and sys.argv[4] else None
with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    base = f'http://127.0.0.1:{port}'
    reg, admin = secrets.token_hex(32), secrets.token_hex(32)
    env = dict(os.environ, IOTID_REGISTRATION_TOKEN=reg, IOTID_ADMIN_TOKEN=admin,
               SENSO_OUTBOX_DB=str(root/'outbox.db'))
    config = root/'iot.json'
    config.write_text(json.dumps(dict(host='127.0.0.1', port=port,
        database=str(root/'devices.db'), default_owner='test', tls_cert='', tls_key='')))
    service = subprocess.Popen([iot, '--config', str(config)], cwd=root, env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    def request(path, body=None):
        req = urllib.request.Request(base+path, headers={'Content-Type':'application/json',
            'Authorization':'Bearer '+admin}, data=None if body is None else json.dumps(body).encode())
        with urllib.request.urlopen(req, timeout=1) as response:
            return json.load(response)
    def presence(ids, complete=True):
        return dict(topic='gateway/internal/presence', payload=dict(complete=complete, ids=ids))
    def run(inputs):
        proc = subprocess.run([gateway, '--live-jsonl', profiles, base], cwd=root, env=env,
            input=''.join(json.dumps(x)+'\n' for x in inputs), text=True, capture_output=True, timeout=10)
        records = [json.loads(x) for x in proc.stdout.splitlines()]
        for record in records:
            msg = record['message']
            assert msg['type'] == 'DEVICE_INVENTORY'
            assert record['topic'] == 'senso/v1/gw/'+msg['gatewayId']+'/events'
            if contracts:
                from jsonschema import Draft202012Validator, FormatChecker
                for path, obj in [(contracts/'mqtt/envelope.schema.json', msg),
                    (contracts/'mqtt/payloads/device-inventory.schema.json', msg['payload'])]:
                    Draft202012Validator(json.loads(path.read_text()), format_checker=FormatChecker()).validate(obj)
        return proc, [r['message']['payload']['devices'] for r in records]
    try:
        for _ in range(100):
            try:
                request('/health/ready')
                break
            except (OSError, urllib.error.URLError):
                time.sleep(.05)
        else:
            raise AssertionError('Service unavailable')
        def register(uid):
            return request('/api/v1/devices/register', dict(device_uid=uid,
                type='temperature_sensor', protocol='mqtt', token=reg))['iot_id']
        first, second = register('sensor-001'), register('sensor-without-profile')
        proc, lists = run([presence([]), presence([first]), presence([first]),
                           presence([second, first]), presence([second]), presence([])])
        assert proc.returncode == 0, proc.stderr
        assert [set(x['deviceId'] for x in rows) for rows in lists] == [set(), {first}, {first, second}, {second}, set()]
        assert lists[1][0]['capabilities'] == [{'metric':'temperature', 'unit':'Cel'}]
        assert 'capabilities' not in lists[3][0]
        with sqlite3.connect(root/'outbox.db') as db:
            saved = db.execute('SELECT payload FROM platform_outbox ORDER BY id').fetchall()
        assert [json.loads(row[0])['payload']['devices'] for row in saved] == lists
        request('/api/v1/admin/devices/'+first+'/block', {'reason':'inventory test'})
        proc, lists = run([presence([first, second])])
        assert proc.returncode == 0 and {x['deviceId'] for x in lists[0]} == {second}, proc.stderr
        for invalid in [presence([], False), presence([second, second]), presence(['wrong']), presence([second]*101),
                        presence(['00000000-0000-4000-8000-000000000000', second])]:
            proc, lists = run([invalid])
            assert proc.returncode == 1 and not lists, proc.stderr
        stop(service)
        proc, lists = run([presence([second])])
        assert proc.returncode == 1 and not lists, proc.stderr
        print('PASS: full inventory, changes, no-profile device, block, invalid snapshot and unavailable registry.')
    finally:
        stop(service)
