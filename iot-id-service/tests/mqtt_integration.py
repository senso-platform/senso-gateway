#!/usr/bin/env python3
"""Local end-to-end MQTT transport smoke test.

Uses a throwaway Mosquitto broker on LOOPBACK ONLY. Anonymous access is for
this transport test; it does NOT validate production broker authentication.
"""
import argparse
import json
import os
from pathlib import Path
import secrets
import signal
import socket
import sqlite3
import subprocess
import tempfile
import time
import urllib.error
import urllib.request


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def request(base, method, path, payload=None, token=None):
    data=json.dumps(payload).encode() if payload is not None else None
    headers={"Content-Type":"application/json"}
    if token:
        headers["Authorization"]="Bearer "+token
    req=urllib.request.Request(base+path,method=method,data=data,headers=headers)
    try:
        with urllib.request.urlopen(req,timeout=4) as resp:
            return resp.status,json.loads(resp.read())
    except urllib.error.HTTPError as exc:
        return exc.code,json.loads(exc.read())


def eventually(predicate,limit=8):
    deadline=time.monotonic()+limit
    while time.monotonic()<deadline:
        try:
            if predicate():
                return True
        except (OSError,TimeoutError,ValueError,urllib.error.URLError):
            pass
        time.sleep(.1)
    return False


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--binary",required=True)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="iot-id-mqtt-test-") as name:
        folder=Path(name)
        mqttport,apiport=free_port(),free_port()
        configfile=folder/"mosquitto.conf"
        configfile.write_text(f"listener {mqttport} 127.0.0.1\nallow_anonymous true\npersistence false\n")
        logfile=(folder/"mosquitto.log").open("wb")
        serverlog=(folder/"server.log").open("wb")
        broker=service=None
        try:
            broker=subprocess.Popen(["mosquitto","-c",str(configfile)],stdout=logfile,stderr=subprocess.STDOUT)
            def broker_ready():
                with socket.create_connection(("127.0.0.1",mqttport),timeout=.2):
                    return True
            assert eventually(broker_ready),"Throwaway MQTT broker did not start"
            settings={
                "host":"127.0.0.1","port":apiport,
                "database":str(folder/"devices.db"),"default_owner":"test",
                "mqtt":{
                    "enabled":True,"host":"127.0.0.1","port":mqttport,"tls":False,
                    "client_id":"iot-id-test-relay", "forward_prefix":"gateway/input"
                }
            }
            cfg=folder/"iot-id.json"
            cfg.write_text(json.dumps(settings))
            env=os.environ.copy()
            registration=secrets.token_hex(32)
            admin=secrets.token_hex(32)
            hook=secrets.token_hex(32)
            env.update({
                "IOTID_REGISTRATION_TOKEN":registration,"IOTID_ADMIN_TOKEN":admin,
                "IOTID_MQTT_HOOK_TOKEN":hook,"IOTID_MQTT_USERNAME":"relay",
                "IOTID_MQTT_PASSWORD":secrets.token_hex(32)
            })
            service=subprocess.Popen([str(Path(args.binary).resolve()),"--config",str(cfg)],env=env,cwd=folder,stdout=serverlog,stderr=subprocess.STDOUT)
            base=f"http://127.0.0.1:{apiport}"
            assert eventually(lambda:request(base,"GET","/health/ready")[0]==200,12),"IoT-ID MQTT relay not ready"
            status,reg=request(base,"POST","/api/v1/devices/register",{
                "device_uid":"mqtt-end-to-end", "type":"sensor","protocol":"mqtt","token":registration
            })
            assert status==201,(status,reg)
            identity=reg["iot_id"]
            raw_topic="devices/"+identity+"/telemetry"
            out_topic="gateway/input/"+identity
            subscriber=subprocess.Popen(["mosquitto_sub","-h","127.0.0.1","-p",str(mqttport),
                "-q","1","-t",out_topic,"-C","1"],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            try:
                time.sleep(.35) # allow the test subscriber to complete SUBSCRIBE
                message='{"temperature":23.5}'
                subprocess.run(["mosquitto_pub","-h","127.0.0.1","-p",str(mqttport),
                    "-q","1","-t",raw_topic,"-m",message],check=True,timeout=5)
                output,stderr=subscriber.communicate(timeout=8)
                assert output.decode().strip()==message, f"Telemetry not forwarded: {output!r} {stderr!r}"
            finally:
                if subscriber.poll() is None:
                    subscriber.kill()
                    subscriber.wait(timeout=2)
            assert eventually(lambda:sqlite3.connect(folder/"devices.db").execute(
                "SELECT count(*) FROM mqtt_outbox").fetchone()[0]==0),"Forwarded packet not ACKed/removed from outbox"
            print("[PASS] MQTT QoS1 PUBLISH -> IoT-ID -> gateway/input/<iot_id> + broker PUBACK")
            status,data=request(base,"POST",f"/api/v1/admin/devices/{identity}/block",{"reason":"MQTT ACL test"},admin)
            assert status==200 and data["state"]=="BLOCKED",(status,data)
            auth,decision=request(base,"POST","/api/v1/internal/mqtt/authenticate",{"iot_id":identity,"access_key":reg["access_key"]},hook)
            assert auth==200 and decision=={"allowed":False},"Broker authentication ignored BLOCKED"
            subprocess.run(["mosquitto_pub","-h","127.0.0.1","-p",str(mqttport),
                "-q","1","-t",raw_topic,"-m","should-drop"],check=True,timeout=5)
            time.sleep(.6)
            with sqlite3.connect(folder/"devices.db") as db:
                assert db.execute("SELECT count(*) FROM mqtt_outbox").fetchone()[0]==0,"BLOCKED device queued telemetry"
            print("[PASS] BLOCKED device rejected by relay and broker hook")
            print("PASS: MQTT transport integration")
        except Exception:
            serverlog.flush()
            logfile.flush()
            for path in (folder/"server.log", folder/"mosquitto.log"):
                if path.exists():
                    print(f"\n--- {path.name} ---\n{path.read_text(errors='replace')[-3000:]}")
            raise
        finally:
            for proc in (service,broker):
                if proc is None:
                    continue
                if proc.poll() is None:
                    proc.send_signal(signal.SIGTERM)
                    try: proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:proc.kill();proc.wait(timeout=2)
            serverlog.close()
            logfile.close()

if __name__=="__main__":
    main()
