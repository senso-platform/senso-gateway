#!/usr/bin/env python3
"""Real Mosquitto auth/ACL end-to-end test on a disposable loopback listener.

Checks both CONNECT authentication and write ACL on an ALREADY connected client.
No production database, MQTT config, ports or credentials are modified.
"""
import argparse
import json
import os
from pathlib import Path
import secrets
import signal
import socket
import subprocess
import tempfile
import time
import urllib.error
import urllib.request


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def eventually(predicate, seconds=12):
    until=time.monotonic()+seconds
    while time.monotonic()<until:
        try:
            if predicate():
                return True
        except (OSError, TimeoutError, urllib.error.URLError):
            pass
        time.sleep(.12)
    return False


def request(base, method, path, body=None, bearer=None):
    headers={"Content-Type": "application/json"}
    if bearer:
        headers["Authorization"]="Bearer "+bearer
    payload=json.dumps(body).encode() if body is not None else None
    req=urllib.request.Request(base+path,data=payload,headers=headers,method=method)
    try:
        with urllib.request.urlopen(req,timeout=5) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as err:
        return err.code, json.loads(err.read())


def process(cmd, **kwargs):
    return subprocess.Popen(cmd, **kwargs)


def finish(proc):
    if proc is None:
        return
    if proc.poll() is None:
        proc.terminate()
        try: proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--binary",required=True)
    parser.add_argument("--plugin",required=True)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="iotid-auth-") as path:
        folder=Path(path)
        port, api_port=free_port(),free_port()
        while api_port==port: api_port=free_port()
        reg=secrets.token_hex(32)
        adm=secrets.token_hex(32)
        hook=secrets.token_hex(32)
        relay_pw=secrets.token_hex(32)
        gateway_pw=secrets.token_hex(32)
        env=os.environ.copy()
        env.update({
            "IOTID_REGISTRATION_TOKEN": reg,
            "IOTID_ADMIN_TOKEN": adm,
            "IOTID_MQTT_HOOK_TOKEN": hook,
            "IOTID_MQTT_USERNAME": "iot-id-relay",
            "IOTID_MQTT_PASSWORD": relay_pw,
            "IOTID_BROKER_RELAY_PASSWORD": relay_pw,
            "IOTID_BROKER_GATEWAY_PASSWORD": gateway_pw,
        })
        config=folder/"mosquitto.conf"
        config.write_text(
            f"listener {port} 127.0.0.1\n"
            "allow_anonymous false\npersistence false\n"
            f"plugin {Path(args.plugin).resolve()}\n"
            f"plugin_opt_api_base http://127.0.0.1:{api_port}\n"
            "plugin_opt_relay_username iot-id-relay\n"
            "plugin_opt_relay_client_id iot-id-relay\n"
            "plugin_opt_gateway_username gateway-test\n"
            "plugin_opt_gateway_client_id gateway-test\n"
            "plugin_opt_forward_prefix gateway/input\n"
        )
        app_cfg=folder/"iot-id.json"
        app_cfg.write_text(json.dumps({
            "host": "127.0.0.1", "port": api_port,
            "database": str(folder/"devices.db"), "default_owner": "test",
            "mqtt": {"enabled": True, "host": "127.0.0.1", "port": port,
                     "tls": False, "client_id": "iot-id-relay",
                     "forward_prefix": "gateway/input"}
        }))
        broker_log=(folder/"broker.log").open("wb")
        app_log=(folder/"service.log").open("wb")
        broker=app=publisher=subscriber=None
        try:
            broker=process(["mosquitto","-c",str(config)],env=env,
                           stdout=broker_log,stderr=subprocess.STDOUT)
            assert eventually(lambda: broker.poll() is not None or
                              socket.create_connection(("127.0.0.1",port),timeout=.3).close() is None), \
                "Broker did not start"
            assert broker.poll() is None, "Broker exited during startup"
            app=process([str(Path(args.binary).resolve()),"--config",str(app_cfg)],env=env,
                        cwd=folder,stdout=app_log,stderr=subprocess.STDOUT)
            base=f"http://127.0.0.1:{api_port}"
            assert eventually(lambda: request(base,"GET","/health/ready")[0]==200), \
                "Service did not subscribe to MQTT as authenticated relay"
            status, registration=request(base,"POST","/api/v1/devices/register",{
                "device_uid": "authenticated-sensor", "type": "sensor",
                "protocol": "mqtt", "token": reg})
            assert status == 201, registration
            uid,key=registration["iot_id"],registration["access_key"]
            in_topic=f"devices/{uid}/telemetry"
            # Unknown client, anonymous client, and bad password must fail CONNECT.
            def publish(user, password, topic, message="bad"):
                command=["mosquitto_pub","-h","127.0.0.1","-p",str(port),
                         "-q","1","-t",topic,"-m",message]
                if user is not None: command += ["-u",user,"-P",password,"-i",
                                         "device-"+user if len(user)==36 else user]
                return subprocess.run(command,capture_output=True,timeout=8)
            assert publish(uid,"invalid-key",in_topic).returncode != 0, "Invalid key accepted"
            assert publish(None,None,in_topic).returncode != 0, "Anonymous MQTT accepted"
            assert publish("iot-id-relay","invalid",in_topic).returncode != 0, "Relay impersonation accepted"
            print("[PASS] CONNECT: device key + relay role, anonymous denied")

            # Subscriber is a separate reader role and may only see forwarded data.
            def watch(seconds=3):
                return process(["mosquitto_sub","-h","127.0.0.1","-p",str(port),
                                "-u","gateway-test","-P",gateway_pw,"-i","gateway-test",
                                "-t","gateway/input/+","-C","1","-W",str(seconds)],
                               stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            subscriber=watch(7)
            time.sleep(.35)
            # Persistent CLI client: subsequent writes reuse the SAME MQTT session.
            publisher=process(["mosquitto_pub","-h","127.0.0.1","-p",str(port),
                               "-u",uid,"-P",key,"-i","device-"+uid,"-q","1","-t",in_topic,"-l"],
                              stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            time.sleep(.3)
            assert publisher.poll() is None, "Valid device session was rejected"
            publisher.stdin.write(b'{"temperature":21}\n')
            publisher.stdin.flush()
            output,errors=subscriber.communicate(timeout=9)
            assert subscriber.returncode == 0 and output.strip()==b'{"temperature":21}', \
                f"First PUBLISH was not forwarded: {output!r} {errors!r}"
            subscriber=None
            print("[PASS] device -> MQTT ACL -> IoT-ID relay -> gateway topic (QoS 1)")

            status, changed=request(base,"POST",f"/api/v1/admin/devices/{uid}/suspend",
                                     {"reason":"Broker ACL test"},adm)
            assert status==200 and changed["state"]=="SUSPENDED"
            subscriber=watch(2)
            time.sleep(.25)
            assert publisher.poll() is None, "Existing MQTT session disappeared before ACL test"
            publisher.stdin.write(b'{"temperature":99}\n')
            publisher.stdin.flush()
            output,_=subscriber.communicate(timeout=5)
            assert not output.strip(), "Already-connected suspended device was still forwarded"
            subscriber=None
            print("[PASS] SUSPEND immediately denies PUBLISH on existing connection")

            status, changed=request(base,"POST",f"/api/v1/admin/devices/{uid}/resume",
                                     {"reason":"Broker ACL test"},adm)
            assert status==200 and changed["state"]=="ACTIVE"
            subscriber=watch(5)
            time.sleep(.25)
            # If client disconnected after an ACL violation (broker version dependent),
            # a new connection must still be admitted after RESUME.
            if publisher.poll() is None:
                publisher.stdin.write(b'{"temperature":22}\n')
                publisher.stdin.flush()
            else:
                assert publish(uid,key,in_topic,'{"temperature":22}').returncode == 0
            output,_=subscriber.communicate(timeout=7)
            assert output.strip()==b'{"temperature":22}',"RESUME did not allow PUBLISH"
            subscriber=None
            print("[PASS] RESUME restores publishing")

            # A valid device may never publish in a different device/topic namespace.
            subscriber=watch(2)
            time.sleep(.25)
            stranger="00000000-0000-4000-8000-000000000000"
            publish(uid,key,f"devices/{stranger}/telemetry","hijack")
            publish(uid,key,f"gateway/input/{uid}","hijack")
            output,_=subscriber.communicate(timeout=5)
            assert not output.strip(),"Device bypassed MQTT topic ACL"
            subscriber=None
            print("[PASS] foreign device and gateway topics denied")

            status,changed=request(base,"POST",f"/api/v1/admin/devices/{uid}/block",
                                   {"reason":"Broker ACL test"},adm)
            assert status==200 and changed["state"]=="BLOCKED"
            assert publish(uid,key,in_topic).returncode != 0, "BLOCKED device reconnected"
            print("[PASS] BLOCKED denies new CONNECT")
            print("PASS: real Mosquitto authentication and ACL")
        except Exception:
            app_log.flush()
            broker_log.flush()
            for name in ("service.log","broker.log"):
                file=folder/name
                if file.exists():
                    print(f"--- {name} ---\n{file.read_text(errors='replace')[-5000:]}")
            raise
        finally:
            finish(subscriber)
            if publisher:
                if publisher.poll() is None:
                    publisher.stdin.close()
                finish(publisher)
            finish(app)
            finish(broker)
            app_log.close()
            broker_log.close()


if __name__ == "__main__":
    main()
