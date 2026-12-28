#!/usr/bin/env python3
"""Checks for the niri IPC transport, and the i3 `output * dpms` / `exit`
additions. Usage: ipc-niri-test.py NIRI_SOCKET I3_SOCKET WAYLAND_DISPLAY MODE
The real `niri msg` is the parser of record. Run with python3 -I."""
import json, os, shutil, socket, struct, subprocess, sys, time

path, i3path, display, mode = sys.argv[1:5]
env = dict(os.environ, WAYLAND_DISPLAY=display, NIRI_SOCKET=path)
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
    return s, s.makefile("r")

def req(r):
    s, f = connect()
    s.sendall((json.dumps(r) + "\n").encode())
    reply = json.loads(f.readline())
    s.close()
    return reply

def action(name, **args):
    return req({"Action": {name: args}})

def events(f, s, secs):
    out, end = [], time.time() + secs
    s.settimeout(0.2)
    buf = events.buf
    while time.time() < end:
        try:
            d = s.recv(65536)
        except socket.timeout:
            continue
        if not d:
            break
        buf += d
    *lines, events.buf = buf.split(b"\n")
    return [json.loads(l) for l in lines]
events.buf = b""

def cli(*args):
    if not shutil.which("niri"):
        return None
    p = subprocess.run(["niri", "msg", "-j", *args], env=env, capture_output=True, text=True, timeout=10)
    if p.returncode:
        print(p.stderr)
        return None
    return json.loads(p.stdout)

def windows():
    return {w["title"]: w for w in req("Windows")["Ok"]["Windows"]}

def spaces():
    return req("Workspaces")["Ok"]["Workspaces"]

sub = socket.socket(socket.AF_UNIX)
sub.connect(path)
sub.sendall(b'"EventStream"\n')
ev = events(None, sub, 1)
check(ev[0] == {"Ok": "Handled"}, "event stream accepted")
check([next(iter(e)) for e in ev[1:4]] == ["WorkspacesChanged", "WindowsChanged", "OverviewOpenedOrClosed"] and {"ConfigLoaded": {"failed": False}} in ev,
      "initial state: %s" % [next(iter(e)) for e in ev[1:]])

procs = []
for title in ("NA", "NB"):
    procs.append(subprocess.Popen(["foot", "-T", title, "sleep", "60"], env=env,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(1.5)
ev = events(None, sub, 1)
check(any("WindowOpenedOrChanged" in e for e in ev), "window open events")
check(any("WindowFocusChanged" in e for e in ev), "focus events")

w, ws = windows(), spaces()
ids = [s["id"] for s in ws]
# Without layout the workspaces are global and listed on the first output.
check(len(ids) == len(set(ids)) and len({s["output"] for s in ws}) == (2 if mode == "layout" else 1),
      "unique workspace ids, outputs: %s" % sorted({s["output"] for s in ws}))
check(sum(s["is_focused"] for s in ws) == 1, "one focused workspace")
check(set(w) >= {"NA", "NB"} and all(w[t]["workspace_id"] in ids for t in ("NA", "NB")), "windows on known workspaces")
check(w["NB"]["is_focused"] and not w["NA"]["is_focused"], "focus flags")
if mode == "layout":
    pa, pb = (w[t]["layout"]["pos_in_scrolling_layout"] for t in ("NA", "NB"))
    check(pa and pb and pa < pb, "column order: %s %s" % (pa, pb))

outs = cli("outputs")
check(outs is not None and len(outs) == 2 and all(o["logical"]["width"] == 1280 and o["current_mode"] == 0 for o in outs.values()),
      "niri msg parses outputs: %s" % (outs and sorted(outs)))
check(cli("workspaces") is not None, "niri msg parses workspaces")
check(cli("windows") is not None, "niri msg parses windows")
check(cli("focused-window") is not None, "niri msg parses focused-window")
check(cli("focused-output") is not None, "niri msg parses focused-output")
check(cli("version") is not None, "niri msg parses version")

# niri msg event-stream deserialises every line into its Event enum
p = subprocess.Popen(["niri", "msg", "-j", "event-stream"], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
time.sleep(1)
check(action("FocusWindow", id=w["NA"]["id"]) == {"Ok": "Handled"}, "FocusWindow")
time.sleep(1)
p.terminate()
out, err = p.communicate()
kinds = [next(iter(json.loads(l))) for l in out.splitlines()]
check("WindowFocusChanged" in kinds and "rror" not in err, "niri msg parses the event stream: %s %s" % (kinds, err))
check(windows()["NA"]["is_focused"], "focus moved")

if mode == "layout":
    check(action("FocusColumnRight") == {"Ok": "Handled"}, "FocusColumnRight")
    time.sleep(0.5)
    check(windows()["NB"]["is_focused"], "column focus moved")

if mode == "layout":
    here = next(s for s in spaces() if s["is_focused"])
    there = next(s for s in spaces() if s["output"] == here["output"] and s["idx"] == 2)
    events(None, sub, 0.5)
    check(action("FocusWorkspace", reference={"Id": there["id"]}) == {"Ok": "Handled"}, "FocusWorkspace by id")
    ev = events(None, sub, 1)
    changed = [e["WorkspacesChanged"]["workspaces"] for e in ev if "WorkspacesChanged" in e]
    check(changed and all(sum(s["is_focused"] for s in c) == 1 for c in changed)
          and all(sum(s["is_active"] for s in c if s["output"] == here["output"]) == 1 for c in changed),
          "switch is atomic (%d updates)" % len(changed))
    check(next(s for s in spaces() if s["is_focused"])["id"] == there["id"], "switched")
    check(next(s for s in spaces() if s["id"] == here["id"])["active_window_id"] is not None, "inactive workspace keeps its active window")
    action("FocusWorkspace", reference={"Id": here["id"]})

    # A bar click on another monitor takes the focus there.
    far = next(s for s in spaces() if s["output"] != here["output"] and s["idx"] == 3)
    check(action("FocusWorkspace", reference={"Id": far["id"]}) == {"Ok": "Handled"}, "FocusWorkspace on the other output")
    time.sleep(0.5)
    check([s["id"] for s in spaces() if s["is_focused"]] == [far["id"]], "focus followed to the other output: %s" % [s["id"] for s in spaces() if s["is_focused"]])
    action("FocusWorkspace", reference={"Id": here["id"]})
    time.sleep(0.5)
    check([s["id"] for s in spaces() if s["is_focused"]] == [here["id"]], "and back")

    other = next(s for s in spaces() if s["output"] != here["output"])
    check(action("FocusMonitor", output=other["output"]) == {"Ok": "Handled"}, "FocusMonitor by connector")
    time.sleep(0.5)
    check(next(s for s in spaces() if s["is_focused"])["output"] == other["output"], "monitor focus moved")
check("Err" in action("FocusMonitor", output="nope"), "unknown output refused")
check("Err" in action("ToggleOverview"), "unsupported action refused")
check("Err" in req("Nonsense"), "unknown request refused")
check("Err" in action("Spawn", command=["true"]), "spawn not offered")

check(action("PowerOffMonitors") == {"Ok": "Handled"}, "PowerOffMonitors")
check(action("PowerOnMonitors") == {"Ok": "Handled"}, "PowerOnMonitors")

events(None, sub, 0.5)
check(action("CloseWindow", id=w["NB"]["id"]) == {"Ok": "Handled"}, "CloseWindow")
ev = events(None, sub, 2)
check({"WindowClosed": {"id": w["NB"]["id"]}} in ev, "close event")

# A write to DMS's niri config is acknowledged, so DMS can write again.
events(None, sub, 1)
cfg = os.path.join(os.environ["XDG_CONFIG_HOME"], "niri", "dms")
os.makedirs(cfg, exist_ok=True)
with open(os.path.join(cfg, "layout.kdl"), "w") as fh:
    fh.write("// x\n")
check({"ConfigLoaded": {"failed": False}} in events(None, sub, 2), "config write acknowledged")

def i3(cmd):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(5)
    s.connect(i3path)
    s.sendall(b"i3-ipc" + struct.pack("=II", len(cmd), 0) + cmd.encode())
    d = s.recv(4096)
    s.close()
    return json.loads(d[14:])

check(i3("output * dpms off") == [{"success": True}], "i3 dpms off")
check(i3("output * dpms on") == [{"success": True}], "i3 dpms on")
check(i3("output Meta-0 dpms off")[0]["success"] is False, "i3 per-output dpms refused")

for f in procs:
    f.terminate()
# Last: ends the compositor.
check((i3("exit") if mode == "layout" else action("Quit")) in ([{"success": True}], {"Ok": "Handled"}), "quit")

print("RESULT", "ALL OK" if not fails else "%d FAILED" % fails)
sys.exit(1 if fails else 0)
