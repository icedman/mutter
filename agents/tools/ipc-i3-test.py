#!/usr/bin/env python3
"""Checks for the i3/sway IPC transport. Usage: ipc-i3-test.py SOCKET WAYLAND_DISPLAY
Run with python3 -I. Prints OK/FAIL lines; exit status 1 on any failure."""
import json, os, socket, struct, subprocess, sys, time

path, display = sys.argv[1], sys.argv[2]
fails = 0

def check(cond, what):
    global fails
    print(("OK   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        fails += 1

def connect():
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(5)
    s.connect(path)
    return s

def send(s, t, payload=b""):
    if isinstance(payload, str):
        payload = payload.encode()
    s.sendall(b"i3-ipc" + struct.pack("=II", len(payload), t) + payload)

def recv(s):
    hdr = b""
    while len(hdr) < 14:
        d = s.recv(14 - len(hdr))
        if not d:
            return None
        hdr += d
    assert hdr[:6] == b"i3-ipc"
    n, t = struct.unpack("=II", hdr[6:])
    body = b""
    while len(body) < n:
        body += s.recv(n - len(body))
    return t, json.loads(body) if body else None

def req(t, payload=b""):
    s = connect()
    send(s, t, payload)
    r = recv(s)
    s.close()
    return r

def events(s, secs):
    out = []
    end = time.time() + secs
    while time.time() < end:
        s.settimeout(max(0.05, end - time.time()))
        try:
            r = recv(s)
        except socket.timeout:
            break
        if r is None:
            break
        out.append(r)
    return out

def walk(n):
    yield n
    for k in ("nodes", "floating_nodes"):
        for c in n.get(k, []):
            yield from walk(c)

t, v = req(7)
check(t == 7 and v["major"] == 1, "get_version framed reply")
t, outs = req(3)
names = sorted(o["name"] for o in outs)
check(len(outs) == 2 and all(n.startswith("Meta-") for n in names), "get_outputs: %s" % names)
t, wss = req(1)
check(len(wss) >= 1 and all(w["output"] in names for w in wss), "get_workspaces on real outputs: %s" % [(w["num"], w["output"]) for w in wss])
check(sum(1 for w in wss if w["focused"]) == 1, "exactly one focused workspace")
t, tree = req(4)
check(tree["type"] == "root" and [o["name"] for o in tree["nodes"]] == names, "get_tree: root -> outputs")
check(all(o["type"] == "output" and all(w["type"] == "workspace" for w in o["nodes"]) for o in tree["nodes"]), "tree: outputs -> workspaces")
check(req(9999)[1] == [], "unknown type still answered")
check(req(6)[1] == [] and req(8)[1] == ["default"], "stub replies")

sub = connect()
send(sub, 2, '["workspace","window"]')
check(recv(sub)[1] == {"success": True}, "subscribe ok")
bad = connect(); send(bad, 2, '["nonsense"]')
check(recv(bad)[1] == {"success": False}, "subscribe to unknown event refused")

env = dict(os.environ, WAYLAND_DISPLAY=display)
f1 = subprocess.Popen(["foot", "-T", "I3A", "sleep", "30"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
ev = events(sub, 3)
check(any(t == 0x80000003 and e["change"] == "new" and e["container"]["name"] in ("I3A", "") for t, e in ev), "window new event")
t, tree = req(4)
found = [n for n in walk(tree) if n.get("name") == "I3A"]
check(len(found) == 1 and found[0]["type"] in ("con", "floating_con"), "window in get_tree: id=%s" % [n["id"] for n in found])
if found:
    check(found[0]["id"] not in [n["id"] for n in walk(tree) if n is not found[0]] and found[0].get("app_id") is not None, "window id unique in tree, has app_id")
    wsn = [w for o in tree["nodes"] for w in o["nodes"] if any(n.get("name") == "I3A" for n in walk(w)) and w["type"] == "workspace"]
    check(len(wsn) == 1 and wsn[0]["focused"] or wsn[0]["visible"], "window sits under a visible workspace")

# workspace switch via run_command: exactly one focus event, state agrees
events(sub, 0.5)
t, r = req(0, "workspace 2")
check(r == [{"success": True}], "run_command workspace 2 -> %s" % r)
ev = [e for e in events(sub, 1.5) if e[0] == 0x80000000]
check(len(ev) == 1 and ev[0][1]["change"] == "focus" and ev[0][1]["current"]["num"] == 2, "one workspace focus event: %s" % [(e[1]["change"], e[1]["current"] and e[1]["current"]["num"]) for e in ev])
t, wss = req(1)
check([w["num"] for w in wss if w["focused"]] == [2], "get_workspaces agrees: focused is 2")
check(req(0, "workspace number 1")[1] == [{"success": True}], "workspace number 1")
events(sub, 1.0)
r = req(0, "workspace nope")[1]
check(r[0]["success"] is False and "error" in r[0], "bad workspace reported")
r = req(0, "exec true")[1]
check(r[0]["success"] is False, "exec denied by default")
r = req(0, "frobnicate")[1]
check(r[0]["success"] is False, "unsupported command reported")
for cmd in ('workspace  "2"', 'workspace --no-auto-back-and-forth "2"', 'workspace number 2',
            'workspace next_on_output', 'workspace prev_on_output', 'workspace "1"'):
    r = req(0, cmd)[1]
    check(r == [{"success": True}], "bar command accepted: %s" % cmd)
r = req(0, "workspace 2; workspace 1")[1]
check(len(r) == 2 and all(x["success"] for x in r), "chained commands")
events(sub, 1.0)

f1.terminate(); f1.wait()
ev = events(sub, 2)
check(any(t == 0x80000003 and e["change"] == "close" for t, e in ev), "window close event")

# oversize payload: disconnected, compositor survives
big = connect()
try:
    send(big, 0, "x" * (200 * 1024))
    r = recv(big)
except (ConnectionError, socket.timeout):
    r = None
check(r is None, "oversize payload disconnects")
check(req(7)[1]["major"] == 1, "still serving after oversize")
bad = connect(); bad.sendall(b"garbage-garbage-garbage")
check(bad.recv(10) == b"", "bad magic disconnects")

print("RESULT", "ALL OK" if not fails else "%d FAILED" % fails)
sys.exit(1 if fails else 0)
