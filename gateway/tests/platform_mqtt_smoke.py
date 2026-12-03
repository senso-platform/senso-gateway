#!/usr/bin/env python3
"""Local platform broker: queued messages survive outage and sender restart."""
import json
import os
import secrets
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from mqtt_smoke import free_port, stop, wait_for


def main():
    gateway, sender, profiles = (str(Path(x).resolve()) for x in sys.argv[1:4])
    with tempfile.TemporaryDirectory(prefix='senso-platform-') as tmp:
        root = Path(tmp)
        port = free_port()
        password = secrets.token_hex(16)
        gid = json.loads(Path(profiles).read_text())['gatewayId']
        db = root / 'outbox.db'
        env = dict(os.environ, SENSO_OUTBOX_DB=str(db),
                   SENSO_PLATFORM_GATEWAY_ID=gid,
                   SENSO_PLATFORM_MQTT_HOST='127.0.0.1',
                   SENSO_PLATFORM_MQTT_PORT=str(port),
                   SENSO_PLATFORM_MQTT_PASSWORD=password,
                   SENSO_PLATFORM_MQTT_CA='', SENSO_ENABLE_STATUS='0')
        processes = []
        def start(args, name):
            with (root/(name+'.out')).open('wb') as stdout, (root/(name+'.err')).open('wb') as stderr:
                proc = subprocess.Popen(args, env=env, stdout=stdout, stderr=stderr)
            processes.append(proc)
            return proc
        def queued():
            with sqlite3.connect(db) as conn:
                return conn.execute('SELECT topic,payload FROM platform_outbox ORDER BY id').fetchall()
        device = 'c73bb832-f019-4307-aa12-08f117504d73'
        registry = root/'registry.json'
        registry.write_text(json.dumps({'devices':[dict(iot_id=device, device_uid='sensor-001',
            type='temperature_sensor', protocol='mqtt', state='ACTIVE')]}))
        try:
            proc = subprocess.run([gateway, profiles, str(registry)], env=env, text=True,
                input=json.dumps(dict(topic='gateway/input/'+device, payload={'temperature':130}))+'\n',
                capture_output=True, check=True)
            expected = queued()
            assert len(expected) >= 3
            assert [json.loads(x)['message'] for x in proc.stdout.splitlines()] == [json.loads(p) for _,p in expected]
            # Broker intentionally absent. A failed send must not delete rows.
            offline = start([sender], 'offline')
            wait_for(lambda: 'outbox retained' in (root/'offline.err').read_text())
            assert queued() == expected
            assert offline.poll() is None
            stop(offline)
            subprocess.run(['mosquitto_passwd','-b','-c',str(root/'passwd'),gid,password], check=True)
            (root/'broker.conf').write_text(f'listener {port} 127.0.0.1\nallow_anonymous false\n'
                f'password_file {root / "passwd"}\npersistence false\nlog_type all\n')
            broker = start(['mosquitto','-c',str(root/'broker.conf'),'-v'], 'broker')
            def reachable():
                with socket.create_connection(('127.0.0.1',port), timeout=.2):
                    return True
            wait_for(reachable)
            sub = start(['mosquitto_sub','-h','127.0.0.1','-p',str(port),'-u',gid,'-P',password,
                         '-i','platform-smoke-reader','-q','1','-t',f'senso/v1/gw/{gid}/#',
                         '-v','-C',str(len(expected)),'-W','15'], 'sub')
            wait_for(lambda: 'platform-smoke-reader' in (root/'broker.err').read_text() and
                     'Sending SUBACK to platform-smoke-reader' in (root/'broker.err').read_text())
            live = start([sender], 'sender')
            wait_for(lambda: not queued(), seconds=20)
            assert sub.wait(timeout=20) == 0
            actual = [tuple(line.split(' ',1)) for line in (root/'sub.out').read_text().splitlines()]
            assert actual == expected, (actual, expected)
            assert live.poll() is None and broker.poll() is None
            print('PASS: offline queue, sender restart, authenticated MQTT QoS 1, exact envelopes, PUBACK deletion.')
        except Exception:
            for path in root.glob('*.err'):
                print(path.name, path.read_text(errors='replace')[-2000:], file=sys.stderr)
            raise
        finally:
            for proc in reversed(processes):
                stop(proc)


if __name__ == '__main__':
    main()
