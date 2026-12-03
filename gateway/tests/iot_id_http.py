"""Cross-component smoke test, without MQTT brokers or backend."""
import json
import os
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

iot, gateway, profiles = map(lambda x: str(Path(x).resolve()), sys.argv[1:4])
with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    reg, admin = secrets.token_hex(32), secrets.token_hex(32)
    config = work / 'iot.json'
    config.write_text(json.dumps(dict(host='127.0.0.1', port=port,
        database=str(work/'devices.db'), default_owner='test', tls_cert='', tls_key='')))
    env = dict(os.environ, IOTID_REGISTRATION_TOKEN=reg, IOTID_ADMIN_TOKEN=admin)
    base = f'http://127.0.0.1:{port}'
    def request(path, body=None, admin_auth=False):
        headers = {'Content-Type': 'application/json'}
        if admin_auth:
            headers['Authorization'] = 'Bearer ' + admin
        req = urllib.request.Request(base + path, headers=headers,
            data=None if body is None else json.dumps(body).encode())
        with urllib.request.urlopen(req, timeout=1) as response:
            return json.load(response)
    with (work/'service.log').open('w+') as log:
        proc = subprocess.Popen([iot, '--config', str(config)], cwd=work,
                                env=env, stdout=log, stderr=log)
        try:
            for _ in range(100):
                if proc.poll() is not None:
                    raise RuntimeError('IoT-ID service stopped')
                try:
                    request('/health/ready')
                    break
                except (OSError, urllib.error.URLError):
                    time.sleep(.05)
            else:
                raise RuntimeError('IoT-ID service did not become ready')
            info = request('/api/v1/devices/register', dict(device_uid='sensor-001',
                type='temperature_sensor', protocol='mqtt', token=reg))
            id_ = info['iot_id']
            snapshot = work/'registry.json'
            def run_adapter():
                snapshot.write_text(json.dumps(request('/api/v1/admin/devices?limit=100', admin_auth=True)))
                return subprocess.run([gateway, profiles, str(snapshot)], text=True,
                    capture_output=True, input=json.dumps(dict(topic='gateway/input/'+id_,
                    payload={'temperature': 130}))+'\n')
            result = run_adapter()
            assert result.returncode == 0, result.stderr
            messages = [json.loads(x)['message'] for x in result.stdout.splitlines()]
            assert {m['type'] for m in messages} == {'DEVICE_DISCOVERED','TELEMETRY','SECURITY_EVENT'}
            for m in messages:
                p = m['payload']
                assert (p['samples'][0] if m['type']=='TELEMETRY' else p)['deviceId'] == id_
            request('/api/v1/admin/devices/'+id_+'/block', {'reason':'smoke test'}, True)
            result = run_adapter()
            assert result.returncode == 1 and not result.stdout, result.stderr
            print('IoT-ID REST + gateway + IDS: real registration, assigned UUID and block verified; MQTT not tested.')
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
