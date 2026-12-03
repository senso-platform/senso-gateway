#!/usr/bin/env python3
"""Disposable, authenticated device -> IoT-ID -> MQTT -> gateway + IDS smoke test."""
import json
import os
import secrets
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


def free_port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def wait_for(predicate, seconds=10):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            if predicate():
                return
        except (OSError, urllib.error.URLError):
            pass
        time.sleep(.1)
    raise AssertionError('Timed out waiting for expected result')


def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


def connect_idle(port, uid, password):
    # MQTT 3.1.1 CONNECT, clean session, username/password, keepalive 60 s.
    def field(value):
        data = value.encode()
        return struct.pack('!H', len(data)) + data
    body = b'\x00\x04MQTT\x04\xc2\x00\x3c' + field('device-'+uid) + field(uid) + field(password)
    length = len(body)
    encoded = bytearray()
    while True:
        digit = length % 128
        length //= 128
        encoded.append(digit | (128 if length else 0))
        if not length:
            break
    sock = socket.create_connection(('127.0.0.1', port), timeout=3)
    try:
        sock.sendall(b'\x10'+bytes(encoded)+body)
        reply = bytearray()
        while len(reply) < 4:
            chunk = sock.recv(4-len(reply))
            assert chunk, 'Connection closed before CONNACK'
            reply.extend(chunk)
        assert reply == b'\x20\x02\x00\x00', reply
        return sock
    except BaseException:
        sock.close()
        raise


def main():
    iot, plugin, gateway, profiles = (str(Path(x).resolve()) for x in sys.argv[1:5])
    sender = str(Path(sys.argv[5]).resolve()) if len(sys.argv) > 5 else None
    contracts = Path(sys.argv[6]).resolve() if len(sys.argv) > 6 else None
    with tempfile.TemporaryDirectory(prefix='senso-mqtt-') as tmp:
        root = Path(tmp)
        http_port, mqtt_port = free_port(), free_port()
        while http_port == mqtt_port:
            mqtt_port = free_port()
        reg, admin, hook, relay, reader = (secrets.token_hex(32) for _ in range(5))
        env = dict(os.environ, IOTID_REGISTRATION_TOKEN=reg, IOTID_ADMIN_TOKEN=admin,
                   IOTID_MQTT_HOOK_TOKEN=hook, IOTID_MQTT_USERNAME='iot-id-relay',
                   IOTID_MQTT_PASSWORD=relay, IOTID_BROKER_RELAY_PASSWORD=relay,
                   IOTID_BROKER_GATEWAY_PASSWORD=reader,
                   SENSO_LOCAL_MQTT_PORT=str(mqtt_port),
                   SENSO_LOCAL_MQTT_USERNAME='gateway-test',
                   SENSO_LOCAL_MQTT_CLIENT_ID='gateway-test')
        env.pop('SENSO_OUTBOX_DB', None)
        if sender:
            platform_port = free_port()
            while platform_port in (http_port, mqtt_port):
                platform_port = free_port()
            gid = json.loads(Path(profiles).read_text())['gatewayId']
            platform_password = secrets.token_hex(32)
            env.update(SENSO_OUTBOX_DB=str(root/'platform.db'),
                       SENSO_PLATFORM_GATEWAY_ID=gid,
                       SENSO_PLATFORM_MQTT_HOST='127.0.0.1',
                       SENSO_PLATFORM_MQTT_PORT=str(platform_port),
                       SENSO_PLATFORM_MQTT_PASSWORD=platform_password,
                       SENSO_PLATFORM_MQTT_CA='', SENSO_ENABLE_STATUS='1')
            subprocess.run(['mosquitto_passwd', '-b', '-c', str(root/'platform.passwd'),
                            gid, platform_password], check=True)
            (root/'platform.conf').write_text(
                f'listener {platform_port} 127.0.0.1\nallow_anonymous false\n'
                f'password_file {root / "platform.passwd"}\npersistence false\n')
        base = f'http://127.0.0.1:{http_port}'
        (root/'broker.conf').write_text(
            f'listener {mqtt_port} 127.0.0.1\nallow_anonymous false\npersistence false\n'
            f'plugin {plugin}\nplugin_opt_api_base {base}\n'
            'plugin_opt_relay_username iot-id-relay\nplugin_opt_relay_client_id iot-id-relay\n'
            'plugin_opt_gateway_username gateway-test\nplugin_opt_gateway_client_id gateway-test\n'
            'plugin_opt_forward_prefix gateway/input\n')
        (root/'iot.json').write_text(json.dumps(dict(host='127.0.0.1', port=http_port,
            database=str(root/'devices.db'), default_owner='test',
            mqtt=dict(enabled=True, host='127.0.0.1', port=mqtt_port, tls=False,
                      client_id='iot-id-relay', forward_prefix='gateway/input'))))
        processes = []

        def start(command, name):
            with (root/(name+'.out')).open('wb') as stdout, (root/(name+'.err')).open('wb') as stderr:
                proc = subprocess.Popen(command, cwd=root, env=env, stdout=stdout, stderr=stderr)
            processes.append(proc)
            return proc

        def request(path, body=None, authenticated=False):
            headers = {'Content-Type':'application/json'}
            if authenticated:
                headers['Authorization'] = 'Bearer '+admin
            req = urllib.request.Request(base+path, headers=headers,
                data=None if body is None else json.dumps(body).encode())
            with urllib.request.urlopen(req, timeout=1) as response:
                return json.load(response)

        def messages():
            # Ignore a partially written final line while the process is running.
            text = (root/'gateway.out').read_text()
            return [json.loads(x)['message'] for x in text.split('\n')[:-1] if x]

        def reachable():
            with socket.create_connection(('127.0.0.1', mqtt_port), timeout=.3):
                return True

        try:
            broker = start(['mosquitto','-c',str(root/'broker.conf')], 'broker')
            wait_for(reachable)
            service = start([iot,'--config',str(root/'iot.json')], 'service')
            wait_for(lambda: request('/health/ready')['status'] == 'ready')
            adapter = start([gateway,'--mqtt',profiles,base], 'gateway')
            wait_for(lambda: 'Subscribed: gateway/input/+' in (root/'gateway.err').read_text())
            info = request('/api/v1/devices/register', dict(device_uid='sensor-001',
                type='temperature_sensor', protocol='mqtt', token=reg))
            uid, key = info['iot_id'], info['access_key']

            def inventory():
                entries = [m for m in messages() if m['type'] == 'DEVICE_INVENTORY']
                if not entries:
                    return None
                message = entries[-1]
                if contracts:
                    from jsonschema import Draft202012Validator, FormatChecker
                    for path, obj in [(contracts/'mqtt/envelope.schema.json', message),
                        (contracts/'mqtt/payloads/device-inventory.schema.json', message['payload'])]:
                        Draft202012Validator(json.loads(path.read_text()), format_checker=FormatChecker()).validate(obj)
                return {d['deviceId'] for d in message['payload']['devices']}

            wait_for(lambda: inventory() == set(), seconds=20)
            # CONNECT without a single PUBLISH must appear in inventory.
            with connect_idle(mqtt_port, uid, key) as idle:
                wait_for(lambda: inventory() == {uid}, seconds=20)
                request('/api/v1/admin/devices/'+uid+'/block', {'reason':'inventory smoke'}, True)
                wait_for(lambda: inventory() == set(), seconds=20)
                request('/api/v1/admin/devices/'+uid+'/unblock', {'reason':'inventory smoke'}, True)
                wait_for(lambda: inventory() == {uid}, seconds=20)
                idle.sendall(b'\xe0\x00')
            wait_for(lambda: inventory() == set(), seconds=20)
            with connect_idle(mqtt_port, uid, key):
                wait_for(lambda: inventory() == {uid}, seconds=20)
            # Abrupt TCP close without MQTT DISCONNECT.
            wait_for(lambda: inventory() == set(), seconds=20)
            print('PASS: inventory of idle CONNECT, block/unblock, graceful and abrupt disconnect.')

            def publish(value):
                return subprocess.run(['mosquitto_pub','-h','127.0.0.1','-p',str(mqtt_port),
                    '-u',uid,'-P',key,'-i','device-'+uid,'-q','1',
                    '-t','devices/'+uid+'/telemetry','-m',json.dumps({'temperature':value})],
                    capture_output=True, timeout=5)

            assert publish(23.5).returncode == 0
            wait_for(lambda: any(m['type']=='TELEMETRY' for m in messages()))
            assert publish(130).returncode == 0
            wait_for(lambda: any(m['type']=='SECURITY_EVENT' and
                m['payload']['code']=='VALUE_OUT_OF_RANGE' for m in messages()))
            request('/api/v1/admin/devices/'+uid+'/block', {'reason':'smoke test'}, True)
            assert publish(999).returncode != 0, 'Blocked device connected'
            request('/api/v1/admin/devices/'+uid+'/unblock', {'reason':'smoke test'}, True)
            assert publish(24).returncode == 0
            def values():
                return [m['payload']['samples'][0]['metrics']['temperature']
                        for m in messages() if m['type']=='TELEMETRY']
            wait_for(lambda: 24 in values())
            assert 999 not in values()
            assert any(m['type']=='DEVICE_DISCOVERED' and m['payload']['deviceId']==uid
                       for m in messages())
            assert all(p.poll() is None for p in (broker, service, adapter))
            print('PASS: authenticated MQTT, live registry, telemetry, IDS anomaly, blocked CONNECT and unblock.')
            if sender:
                platform = start(['mosquitto', '-c', str(root/'platform.conf')], 'platform')
                def platform_reachable():
                    with socket.create_connection(('127.0.0.1', platform_port), timeout=.3):
                        return True
                wait_for(platform_reachable)
                outgoing = start([sender], 'sender')

                def retained_status():
                    result = subprocess.run(['mosquitto_sub', '-h', '127.0.0.1',
                        '-p', str(platform_port), '-u', gid, '-P', platform_password,
                        '-i', 'status-smoke-reader', '-q', '1',
                        '-t', f'senso/v1/gw/{gid}/status', '-C', '1', '-W', '1'],
                        capture_output=True, text=True, timeout=4)
                    if result.returncode != 0:
                        return None
                    status = json.loads(result.stdout)
                    assert status['type'] == 'GATEWAY_STATUS' and status['gatewayId'] == gid
                    if contracts:
                        from jsonschema import Draft202012Validator, FormatChecker
                        for path, obj in [(contracts/'mqtt/envelope.schema.json', status),
                            (contracts/'mqtt/payloads/gateway-status.schema.json', status['payload'])]:
                            Draft202012Validator(json.loads(path.read_text()),
                                format_checker=FormatChecker()).validate(obj)
                    return status

                def expect(state, boot=None, new_boot=False):
                    result = None
                    def matches():
                        nonlocal result
                        result = retained_status()
                        if not result or result['payload']['state'] != state:
                            return False
                        if boot is None:
                            return True
                        return (result['bootId'] != boot) if new_boot else (result['bootId'] == boot)
                    wait_for(matches, seconds=25)
                    return result

                original_boot = messages()[0]['bootId']
                expect('ONLINE', original_boot)
                # Graceful local adapter stop: sender stays connected but reports degraded.
                stop(adapter)
                expect('DEGRADED', original_boot)
                adapter2 = start([gateway, '--mqtt', profiles, base], 'gateway2')
                new_online = expect('ONLINE', original_boot, new_boot=True)
                new_boot = new_online['bootId']
                assert publish(25).returncode == 0
                def new_telemetry():
                    text = (root/'gateway2.out').read_text()
                    return any(json.loads(line)['message']['type'] == 'TELEMETRY' and
                               json.loads(line)['message']['bootId'] == new_boot
                               for line in text.split('\n')[:-1] if line)
                wait_for(new_telemetry)
                # Abrupt sender termination: only the broker can emit this OFFLINE.
                outgoing.kill()
                outgoing.wait(timeout=5)
                offline = expect('OFFLINE', new_boot)
                assert offline['messageId'] != new_online['messageId']
                outgoing2 = start([sender], 'sender2')
                expect('ONLINE', new_boot)
                # Graceful sender termination also retains OFFLINE.
                outgoing2.terminate()
                assert outgoing2.wait(timeout=15) == 0
                expect('OFFLINE', new_boot)
                assert adapter2.poll() is None and platform.poll() is None
                print('PASS: retained ONLINE/DEGRADED/OFFLINE, shared bootId, new boot, Last Will and graceful shutdown.')
        except Exception:
            for path in root.glob('*.err'):
                name = path.stem
                if path.exists():
                    print(name, path.read_text(errors='replace')[-3000:], file=sys.stderr)
            raise
        finally:
            for proc in reversed(processes):
                stop(proc)


if __name__ == '__main__':
    main()
