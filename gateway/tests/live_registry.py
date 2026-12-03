"""One running gateway checks real IoT-ID state for every message."""
import json
import os
import queue
import secrets
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path


def stop(proc):
    if proc is not None and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


def reader(stream, output):
    for line in stream:
        output.put(line)


def main():
    iot, gateway, profiles = (str(Path(x).resolve()) for x in sys.argv[1:4])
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
            service = subprocess.Popen([iot, '--config', str(config)], cwd=work,
                                       env=env, stdout=log, stderr=log)
            proc = None
            try:
                for _ in range(100):
                    if service.poll() is not None:
                        raise RuntimeError('IoT-ID service stopped')
                    try:
                        request('/health/ready')
                        break
                    except (OSError, urllib.error.URLError):
                        time.sleep(.05)
                else:
                    raise RuntimeError('IoT-ID service did not become ready')
                # Add a second profile to check that learning a new UUID does
                # not reset the history of the first device.
                profile_data = json.loads(Path(profiles).read_text())
                profile_data['devices']['sensor-002'] = profile_data['devices']['sensor-001']
                local_profiles = work/'profiles.json'
                local_profiles.write_text(json.dumps(profile_data))
                proc = subprocess.Popen([gateway, '--live-jsonl', str(local_profiles), base],
                    env=env, text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE, bufsize=1)
                out, errors = queue.Queue(), queue.Queue()
                for stream, output in [(proc.stdout, out), (proc.stderr, errors)]:
                    threading.Thread(target=reader, args=(stream, output), daemon=True).start()

                def register(uid):
                    return request('/api/v1/devices/register', dict(device_uid=uid,
                        type='temperature_sensor', protocol='mqtt', token=reg))['iot_id']

                def send(id_, value):
                    proc.stdin.write(json.dumps(dict(topic='gateway/input/'+id_,
                        payload={'temperature': value}))+'\n')
                    proc.stdin.flush()

                def read_type(type_, id_):
                    record = json.loads(out.get(timeout=5))['message']
                    assert record['type'] == type_, record
                    p = record['payload']
                    assert (p['samples'][0] if type_ == 'TELEMETRY' else p)['deviceId'] == id_, record
                    return record

                first = register('sensor-001')
                send(first, 23.5)
                read_type('DEVICE_DISCOVERED', first)
                read_type('TELEMETRY', first)
                second = register('sensor-002')
                send(second, 20)
                read_type('DEVICE_DISCOVERED', second)
                read_type('TELEMETRY', second)
                send(first, 45)
                read_type('TELEMETRY', first)
                event = read_type('SECURITY_EVENT', first)
                assert event['payload']['code'] == 'SPIKE', event
                request('/api/v1/admin/devices/'+first+'/block', {'reason':'live test'}, True)
                send(first, 999)
                assert 'not ACTIVE' in errors.get(timeout=5)
                request('/api/v1/admin/devices/'+first+'/unblock', {'reason':'live test'}, True)
                send(first, 24)
                read_type('TELEMETRY', first)
                stop(service)
                send(first, 999)
                assert 'Registry unavailable' in errors.get(timeout=5)
                proc.stdin.close()
                assert proc.wait(timeout=5) == 1, 'Expected rejected inputs'
                assert out.empty(), 'Unexpected telemetry or events'
                print('Live registry: registration after startup, independent IDS history, block/unblock and fail-closed verified.')
            finally:
                stop(proc)
                stop(service)


if __name__ == '__main__':
    main()
