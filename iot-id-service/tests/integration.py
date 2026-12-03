#!/usr/bin/env python3
"""End-to-end tests against a real IoT-ID Service process and a disposable SQLite file.

Python standard library only. Run through CTest, never against a production database.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import signal
import socket
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request


def check(condition, explanation):
    if not condition:
        raise AssertionError(explanation)


def port_available():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class ServerFixture:
    def __init__(self, binary, tls):
        self.folder = tempfile.TemporaryDirectory(prefix="iot-id-api-test-")
        self.path = Path(self.folder.name)
        self.binary = Path(binary).resolve()
        self.tls = tls
        self.port = port_available()
        self.dbpath = self.path / "data" / "devices.db"
        self.reg_token = secrets.token_hex(32)
        self.admin_token = secrets.token_hex(32)
        self.mqtt_hook_token = secrets.token_hex(32)
        self.process = None
        self.log_handle = None
        self.ssl_context = None
        if tls:
            crt, key = self.path / "server.crt", self.path / "server.key"
            subprocess.run([
                "openssl", "req", "-x509", "-newkey", "rsa:2048", "-sha256",
                "-nodes", "-days", "1", "-keyout", str(key), "-out", str(crt),
                "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1"
            ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True, timeout=15)
            self.ssl_context = ssl.create_default_context(cafile=str(crt))
            self.url = f"https://localhost:{self.port}"
        else:
            self.url = f"http://127.0.0.1:{self.port}"
        config = {
            "host": "127.0.0.1", "port": self.port, "database": str(self.dbpath),
            "default_owner": "test-owner", "tls_cert": str(crt) if tls else "",
            "tls_key": str(key) if tls else ""
        }
        self.config_path = self.path / "config.json"
        self.config_path.write_text(json.dumps(config), encoding="utf8")

    def start(self):
        check(self.process is None, "Server already running")
        self.log_handle = (self.path / "server.log").open("ab")
        environment = dict(os.environ)
        environment.update({
            "IOTID_REGISTRATION_TOKEN": self.reg_token,
            "IOTID_ADMIN_TOKEN": self.admin_token,
            "IOTID_MQTT_HOOK_TOKEN": self.mqtt_hook_token,
        })
        self.process = subprocess.Popen(
            [str(self.binary), "--config", str(self.config_path)],
            cwd=self.path, env=environment, stdout=self.log_handle, stderr=subprocess.STDOUT
        )
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise AssertionError(f"Server exited early (code {self.process.returncode})")
            try:
                status, data = self.request("GET", "/health/ready")
                if status == 200 and data.get("status") == "ready":
                    return
            except (OSError, TimeoutError, ValueError):
                pass
            time.sleep(0.1)
        raise AssertionError("Server did not become ready")

    def stop(self):
        if self.process is not None:
            if self.process.poll() is None:
                self.process.send_signal(signal.SIGTERM)
                try:
                    self.process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    self.process.kill()
                    self.process.wait(timeout=3)
            self.process = None
        if self.log_handle is not None:
            self.log_handle.close()
            self.log_handle = None

    def request(self, method, path, data=None, admin=False, raw=False, hook=False):
        body = None
        headers = {}
        if data is not None:
            body = data if raw else json.dumps(data).encode("utf-8")
            headers["Content-Type"] = "application/json"
        if admin:
            headers["Authorization"] = "Bearer " + self.admin_token
        if hook:
            headers["Authorization"] = "Bearer " + self.mqtt_hook_token
        request = urllib.request.Request(self.url + path, data=body, method=method, headers=headers)
        try:
            with urllib.request.urlopen(request, context=self.ssl_context, timeout=6) as response:
                code = response.status
                content = response.read()
        except urllib.error.HTTPError as error:
            code = error.code
            content = error.read()
        parsed = json.loads(content)
        return code, parsed

    def query(self, query, parameters=()):
        with sqlite3.connect(self.dbpath) as conn:
            return conn.execute(query, parameters).fetchall()

    def close(self):
        self.stop()
        self.folder.cleanup()


def run_suite(server):
    server.start()
    def api(method, endpoint, expected, payload=None, admin=False, raw=False):
        code, body=server.request(method,endpoint,data=payload,admin=admin,raw=raw)
        check(code==expected, f"{method} {endpoint}: HTTP {code}, expected {expected}; response={body}")
        return body

    check(api("GET", "/health/live", 200)["status"] == "alive", "Health live incorrect")
    check(api("GET", "/health/ready", 200)["status"] == "ready", "Health ready incorrect")
    api("GET", "/api/v1/admin/devices", 401)
    api("POST", "/api/v1/devices/register", 400, b"{invalid json", raw=True)
    api("POST", "/api/v1/devices/register", 400, {"device_uid": "missing-fields"})
    api("POST", "/api/v1/devices/register", 401, {
        "device_uid": "bad-token", "type": "temperature", "protocol": "mqtt", "token": "invalid"})
    print("[PASS] Health, authorization and invalid registration inputs")

    uid="sensor-"+secrets.token_hex(6)
    request={"device_uid":uid,"type":"temperature_sensor","protocol":"mqtt","token":server.reg_token}
    result=api("POST", "/api/v1/devices/register", 201, request)
    iot_id=result["iot_id"]
    key=result["access_key"]
    check(re.fullmatch(r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}",iot_id) is not None, "Invalid UUID v4")
    check(result["state"]=="ACTIVE", "Newly registered device not ACTIVE")
    check(len(key)==64 and re.fullmatch(r"[0-9a-f]{64}",key) is not None, "Invalid key format")
    record=server.query("SELECT device_uid,state,owner,access_key_hash FROM devices WHERE iot_id=?",(iot_id,))
    check(len(record)==1, "Registration not saved in SQLite")
    check(record[0][:3]==(uid,"ACTIVE","test-owner"), "Stored device metadata incorrect")
    check(record[0][3]==hashlib.sha256(key.encode("ascii")).hexdigest(), "Stored access key hash incorrect")
    check(record[0][3]!=key, "Plain access key stored in SQLite")
    api("POST", "/api/v1/devices/register", 409, request)
    check(server.query("SELECT count(*) FROM devices WHERE device_uid=?",(uid,))[0][0]==1, "Duplicate device created")
    auth_endpoint="/api/v1/internal/mqtt/authenticate"
    acl_endpoint="/api/v1/internal/mqtt/authorize"
    good={"iot_id":iot_id,"access_key":key}
    status,_=server.request("POST",auth_endpoint,good)
    check(status==401,"MQTT hook should require broker secret")
    status,_=server.request("POST",auth_endpoint,good,admin=True)
    check(status==401,"Admin token must NOT authorize broker hooks")
    check(server.query("SELECT last_connected_at FROM devices WHERE iot_id=?",(iot_id,))[0][0] is None,
          "Unauthorized hook updated connection timestamp")
    status,response=server.request("POST",auth_endpoint,{"iot_id":iot_id,"access_key":"bad"},hook=True)
    check(status==200 and response=={"allowed":False},"Wrong MQTT key accepted")
    check(server.query("SELECT last_connected_at FROM devices WHERE iot_id=?",(iot_id,))[0][0] is None,
          "Wrong key updated connection timestamp")
    status,response=server.request("POST",auth_endpoint,good,hook=True)
    check(status==200 and response=={"allowed":True},"Correct MQTT identity denied")
    connected_at=server.query("SELECT last_connected_at FROM devices WHERE iot_id=?",(iot_id,))[0][0]
    check(connected_at is not None, "Successful MQTT auth did not update timestamp")
    status,response=server.request("POST",auth_endpoint,{"iot_id":iot_id,"access_key":"bad"},hook=True)
    check(status==200 and response=={"allowed":False},"Wrong MQTT key accepted")
    status,response=server.request("POST",acl_endpoint,{"iot_id":iot_id,"topic":f"devices/{iot_id}/telemetry"},hook=True)
    check(status==200 and response=={"allowed":True},"Own MQTT topic denied")
    status,response=server.request("POST",acl_endpoint,{"iot_id":iot_id,"topic":"devices/another/telemetry"},hook=True)
    check(status==200 and response=={"allowed":False},"Cross-device MQTT publish accepted")
    print("[PASS] Protected broker MQTT authentication and topic authorization hooks")
    print("[PASS] Registration, UUID, key hashing, duplicates and SQLite records")

    prefix=f"/api/v1/admin/devices/{iot_id}"
    device=api("GET",prefix,200,admin=True)
    check(device["last_connected_at"]==connected_at, "Connection timestamp missing from REST API")
    check(device["state"]=="ACTIVE" and "access_key" not in device and "access_key_hash" not in device, "Device API leaked secrets")
    for action,state in [
        ("suspend","SUSPENDED"), ("resume","ACTIVE"),
        ("block","BLOCKED"), ("unblock","ACTIVE"),
        ("suspend","SUSPENDED"), ("block","BLOCKED")
    ]:
        changed=api("POST",prefix+"/"+action,200,{"reason":"automated check"},admin=True)
        check(changed["state"]==state, f"Wrong response state for {action}")
        check(api("GET",prefix,200,admin=True)["state"]==state, f"Wrong persisted state for {action}")
        check(server.query("SELECT state FROM devices WHERE iot_id=?",(iot_id,))[0][0]==state, f"Wrong SQLite state for {action}")
        status,response=server.request("POST",acl_endpoint,{"iot_id":iot_id,"topic":f"devices/{iot_id}/telemetry"},hook=True)
        check(status==200 and response=={"allowed":state=="ACTIVE"},f"MQTT ACL ignores {state}")
        status,response=server.request("POST",auth_endpoint,good,hook=True)
        check(status==200 and response=={"allowed":state=="ACTIVE"},f"MQTT auth ignores {state}")
    api("POST",prefix+"/resume",409,{"reason":"not permitted"},admin=True)
    check(api("GET",prefix,200,admin=True)["state"]=="BLOCKED", "Denied transition changed state")
    before=server.query("SELECT count(*) FROM device_events WHERE iot_id=? AND result='DENIED'",(iot_id,))[0][0]
    api("POST",prefix+"/unblock",400,{"reason":""},admin=True)
    check(server.query("SELECT count(*) FROM device_events WHERE iot_id=? AND result='DENIED'",(iot_id,))[0][0]==before+1,
          "Invalid change reason was not audited")
    api("POST",prefix+"/unblock",401,{"reason":"without admin token"})
    deleted=api("DELETE",prefix,200,{"reason":"end of life"},admin=True)
    check(deleted["state"]=="DELETED", "Logical deletion failed")
    api("POST",prefix+"/resume",409,{"reason":"cannot resume deleted"},admin=True)
    api("POST",prefix+"/unblock",409,{"reason":"cannot unblock deleted"},admin=True)
    api("POST", "/api/v1/devices/register", 409, request)
    check(api("GET",prefix,200,admin=True)["state"]=="DELETED", "DELETED record disappeared")
    events=api("GET", "/api/v1/admin/events?iot_id="+iot_id,200,admin=True)["events"]
    ops=[event["operation"] for event in events if event["result"]=="SUCCESS"]
    check(ops==["DELETE","BLOCK","SUSPEND","UNBLOCK","BLOCK","RESUME","SUSPEND","REGISTER"], f"Unexpected successful event history: {ops}")
    check(any(event["result"]=="DENIED" for event in events), "Denied transitions not audited")
    check(key not in json.dumps(events), "Raw access key leaked in audit events")
    check(server.query("SELECT count(*) FROM device_events WHERE iot_id=? AND result='SUCCESS'",(iot_id,))[0][0]==8, "Audit count incorrect")
    check(api("GET", "/api/v1/admin/devices?state=DELETED",200,admin=True)["devices"][0]["iot_id"]==iot_id, "State filter incorrect")
    api("GET", "/api/v1/admin/devices?state=INVALID",400,admin=True)
    api("GET", "/api/v1/admin/devices?limit=0",400,admin=True)
    print("[PASS] State changes, denied transitions, API queries and audit history")

    parallel_uid="parallel-"+secrets.token_hex(6)
    payload={"device_uid":parallel_uid,"type":"temperature_sensor","protocol":"mqtt","token":server.reg_token}
    def one():
        return server.request("POST","/api/v1/devices/register",data=payload)[0]
    with concurrent.futures.ThreadPoolExecutor(max_workers=12) as pool:
        codes=list(pool.map(lambda unused: one(),range(12)))
    check(codes.count(201)==1 and codes.count(409)==11, f"Parallel registrations returned {codes}")
    check(server.query("SELECT count(*) FROM devices WHERE device_uid=?",(parallel_uid,))[0][0]==1, "Concurrent duplicates persisted")
    print("[PASS] Parallel requests: 1 registration, 11 conflicts")

    other=api("POST", "/api/v1/devices/register", 201, {
        "device_uid":"non-mqtt-"+secrets.token_hex(6),"type":"sensor","protocol":"http","token":server.reg_token})
    status,response=server.request("POST",auth_endpoint,{"iot_id":other["iot_id"],"access_key":other["access_key"]},hook=True)
    check(status==200 and response=={"allowed":False},"Non-MQTT device accepted")
    check(server.query("SELECT last_connected_at FROM devices WHERE iot_id=?",(other["iot_id"],))[0][0] is None,
          "Non-MQTT connection timestamp updated")
    last_connected=server.query("SELECT last_connected_at FROM devices WHERE iot_id=?",(iot_id,))[0][0]
    events_before=server.query("SELECT count(*) FROM device_events")[0][0]
    server.stop()
    server.start()
    check(api("GET",prefix,200,admin=True)["state"]=="DELETED", "Device state not preserved after restarting process")
    check(server.query("SELECT count(*) FROM device_events")[0][0]==events_before, "Audit history lost after restart")
    check(server.query("SELECT access_key_hash FROM devices WHERE iot_id=?",(iot_id,))[0][0]==hashlib.sha256(key.encode()).hexdigest(), "Hash changed after restart")
    check(api("GET",prefix,200,admin=True)["last_connected_at"]==last_connected, "Connection timestamp lost after restart")
    print("[PASS] Real process restart: device state, audit events and hash preserved")


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--binary",required=True,help="Built iot-id-service executable")
    parser.add_argument("--tls",action="store_true",help="Check HTTPS with certificate verification")
    args=parser.parse_args()
    server=ServerFixture(args.binary,args.tls)
    try:
        run_suite(server)
        print("PASS: " + ("HTTPS" if args.tls else "HTTP") + " integration suite")
    except Exception as exc:
        print(f"FAIL: {exc}",file=sys.stderr)
        try:
            output=(server.path/"server.log").read_text(encoding="utf-8",errors="replace")
            print("Server log (last 3000 characters):\n"+output[-3000:],file=sys.stderr)
        except OSError:
            pass
        return 1
    finally:
        server.close()
    return 0


if __name__=="__main__":
    sys.exit(main())
