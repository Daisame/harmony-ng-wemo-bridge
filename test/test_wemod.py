#!/usr/bin/env python3
"""Runs wemod against a pretend Hub API and talks to it the way an Echo does.
Usage: test_wemod.py <wemod binary>"""
import json, os, socket, subprocess, sys, tempfile, threading, time, urllib.request
from http.server import BaseHTTPRequestHandler, HTTPServer

API, BASE, SSDP = 18089, 22340, 19000
state = {"current": "-1", "calls": [], "acts": [{"id": "111", "name": "Watch TV", "deviceIds": ["1"], "startSequence": [{"name": "decoy", "id": "x"}]},
                                              {"id": "222", "name": "Music & \"Radio\"", "startSequence": []}]}


class Hub(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, obj):
        body = json.dumps(obj, indent=1).encode()
        self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        if self.path == "/api/status": self.send({"ok": True, "hub_id": "test-hub", "ip": "127.0.0.1"})
        elif self.path == "/api/activities": self.send({"activities": state["acts"], "currentId": state["current"], "state": 0})
        elif self.path == "/api/activity": self.send({"activity": state["current"], "state": 0, "busy": state.get("busy", False), "queued": None})
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        state["calls"].append((self.path, body))
        target = json.loads(body)["activity"] if self.path == "/api/activity-start" else "-1"
        if state.get("slow"): state["busy"] = True     # accepted, not yet counted as switched
        else: state["current"] = target
        self.send({"success": True})


def soap(port, action, value=None):
    arg = "" if value is None else f"<BinaryState>{value}</BinaryState>"
    body = (f'<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body>'
            f'<u:{action} xmlns:u="urn:Belkin:service:basicevent:1">{arg}</u:{action}></s:Body></s:Envelope>')
    req = urllib.request.Request(f"http://127.0.0.1:{port}/upnp/control/basicevent1", body.encode(),
                                 {"SOAPACTION": f'"urn:Belkin:service:basicevent:1#{action}"'})
    return urllib.request.urlopen(req, timeout=5).read().decode()


def discover():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2.5)
    s.sendto(b'M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: "ssdp:discover"\r\nMX: 1\r\nST: urn:Belkin:device:**\r\n\r\n', ("127.0.0.1", SSDP))
    got = []
    try:
        while True: got.append(s.recv(2048).decode())
    except socket.timeout: return got


failures = 0
def check(label, ok):
    global failures
    failures += not ok
    print(("PASS " if ok else "FAIL ") + label)


def own_address(binary):
    """Without WEMO_IP: the program must find the LAN address itself, though the Hub says 127.0.0.1."""
    e = {k: v for k, v in env.items() if k != "WEMO_IP"}
    p = subprocess.Popen([binary], env=e, stdout=subprocess.PIPE, text=True)
    time.sleep(1); p.terminate(); out = p.communicate(timeout=5)[0]
    line = next((l for l in out.splitlines() if l.startswith("LAN address ")), "")
    check("finds a real LAN address by itself (" + line + ")", bool(line) and not line.split()[-1].startswith("127."))


def prefix_run(binary):
    """A prefix file puts its text in front of every switch name, is reread, and cannot break the XML."""
    state["acts"] = [{"id": "111", "name": "Watch TV"}, {"id": "222", "name": 'Music & "Radio"'}]
    state["current"] = "-1"
    d = tempfile.mkdtemp(); base = BASE + 1000
    open(f"{d}/prefix", "w").write("lounge-\n")
    e = dict(env, WEMO_STATE=f"{d}/ports", WEMO_PORT_BASE=str(base), WEMO_SSDP_PORT=str(SSDP + 1))
    p = subprocess.Popen([binary], env=e, stdout=subprocess.DEVNULL)
    def name(port):
        x = urllib.request.urlopen(f"http://127.0.0.1:{port}/setup.xml", timeout=5).read().decode()
        return x.split("<friendlyName>")[1].split("</friendlyName>")[0]
    try:
        time.sleep(1)
        check("prefix: file text goes in front of the name", name(base) == "lounge-Watch TV")
        check("prefix: every activity gets it", name(base + 1) == 'lounge-Music &amp; "Radio"')
        soap(base, "SetBinaryState", 1)
        check("prefix: the switch still starts the right activity", state["calls"][-1] == ("/api/activity-start", '{"activity":"111"}'))
        open(f"{d}/prefix", "w").write('<b>"x&y"</b>-\n')
        time.sleep(11)
        check("prefix: unsafe characters dropped, edit picked up", name(base) == "bxy/b-Watch TV")
        os.remove(f"{d}/prefix")
        time.sleep(11)
        check("prefix: file removed means no prefix", name(base) == "Watch TV")
    finally:
        p.terminate(); p.wait(timeout=5)


srv = HTTPServer(("127.0.0.1", API), Hub)
threading.Thread(target=srv.serve_forever, daemon=True).start()
tmp = tempfile.mkdtemp()
env = dict(os.environ, WEMO_API_PORT=str(API), WEMO_PORT_BASE=str(BASE), WEMO_SSDP_PORT=str(SSDP), WEMO_STATE=f"{tmp}/ports", WEMO_IP="127.0.0.1")
proc = subprocess.Popen([sys.argv[1]], env=env)
try:
    time.sleep(1)
    replies = discover()
    check("discovery answers once per activity", len(replies) == 2)
    check("discovery gives each its port", sorted(r.split("LOCATION: http://127.0.0.1:")[1].split("/")[0] for r in replies) == [str(BASE), str(BASE + 1)])
    x = urllib.request.urlopen(f"http://127.0.0.1:{BASE}/setup.xml", timeout=5).read().decode()
    check("setup.xml names the first activity", "<friendlyName>Watch TV</friendlyName>" in x)
    x = urllib.request.urlopen(f"http://127.0.0.1:{BASE+1}/setup.xml", timeout=5).read().decode()
    check("name is read and escaped", '<friendlyName>Music &amp; "Radio"</friendlyName>' in x)
    check("eventservice.xml served", "SetBinaryState" in urllib.request.urlopen(f"http://127.0.0.1:{BASE}/eventservice.xml", timeout=5).read().decode())
    check("state starts off", "<BinaryState>0</BinaryState>" in soap(BASE, "GetBinaryState"))
    check("on is acknowledged", "SetBinaryStateResponse" in soap(BASE, "SetBinaryState", 1))
    check("on starts that activity", state["calls"][-1] == ("/api/activity-start", '{"activity":"111"}'))
    check("state now on", "<BinaryState>1</BinaryState>" in soap(BASE, "GetBinaryState"))
    n = len(state["calls"])
    soap(BASE + 1, "SetBinaryState", 0)
    check("off on an idle activity changes nothing", len(state["calls"]) == n and state["current"] == "111")
    soap(BASE, "SetBinaryState", 0)
    check("off on the running activity powers off", state["calls"][-1][0] == "/api/poweroff")
    state["slow"] = True
    soap(BASE, "SetBinaryState", 1)
    check("slow Hub: state reads on right after on", "<BinaryState>1</BinaryState>" in soap(BASE, "GetBinaryState"))
    soap(BASE, "SetBinaryState", 0)
    check("slow Hub: off during startup powers off", state["calls"][-1][0] == "/api/poweroff")
    state["current"] = "111"
    check("slow Hub: state reads off right after off", "<BinaryState>0</BinaryState>" in soap(BASE, "GetBinaryState"))
    state.update(slow=False, busy=False, current="-1")
    time.sleep(6)
    check("after settling, the Hub's own state is reported", "<BinaryState>0</BinaryState>" in soap(BASE, "GetBinaryState"))
    state["acts"] = [{"id": "333", "name": "Games"}] + state["acts"]
    time.sleep(11)
    x = urllib.request.urlopen(f"http://127.0.0.1:{BASE}/setup.xml", timeout=5).read().decode()
    check("existing activity keeps its port after the list changes", "Watch TV" in x)
    x = urllib.request.urlopen(f"http://127.0.0.1:{BASE+2}/setup.xml", timeout=5).read().decode()
    check("new activity gets the next port", "Games" in x)
finally:
    proc.terminate(); proc.wait(timeout=5)
own_address(sys.argv[1])
prefix_run(sys.argv[1])
srv.shutdown()
print("failures:", failures)
sys.exit(1 if failures else 0)
