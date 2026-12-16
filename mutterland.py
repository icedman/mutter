#!/usr/bin/env python3
"""Build and install Mutterland (this tree's mutter + plugin) and register a
Wayland session so it can be chosen from GDM.

  ./mutterland.py                       # build + install to /usr/local
  ./mutterland.py --prefix /opt/ml      # other prefix
  ./mutterland.py --no-session          # skip the GDM session entry
  ./mutterland.py --uninstall           # remove the session entry and plugin copy
"""
import argparse
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
PLUGIN_NAME = "libmutterland.so"

DESKTOP = """[Desktop Entry]
Name=Mutterland
Comment=A scrollable-tiling Wayland compositor
Exec={session}
Type=Application
DesktopNames=mutterland
"""


DATA = os.path.join(ROOT, "data", "mutterland")


def fill(name, out, **subs):
    text = open(os.path.join(DATA, name)).read()
    for k, v in subs.items():
        text = text.replace("@%s@" % k, v)
    with open(out, "w") as f:
        f.write(text)


def run(cmd, sudo=False, **kw):
    if sudo and os.geteuid() != 0:
        cmd = ["sudo"] + cmd
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


def writable(path):
    while path and not os.path.exists(path):
        path = os.path.dirname(path)
    return os.access(path, os.W_OK)


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--prefix", default="/usr/local", help="install prefix (default: %(default)s)")
    p.add_argument("--builddir", default=os.path.join(ROOT, "build"), help="meson build dir (default: ./build)")
    p.add_argument("--buildtype", default=None, help="meson buildtype for a new build dir (e.g. release)")
    p.add_argument("--session-dir", default="/usr/share/wayland-sessions",
                   help="where to write mutterland.desktop (default: %(default)s, which GDM reads)")
    p.add_argument("--unit-dir", default="/etc/systemd/user",
                   help="where to install the systemd user units (default: %(default)s)")
    p.add_argument("--portals-dir", default="/usr/share/xdg-desktop-portal",
                   help="where to install mutterland-portals.conf (default: %(default)s)")
    p.add_argument("--no-session", action="store_true", help="do not install the session .desktop file")
    p.add_argument("--no-build", action="store_true", help="skip meson setup/compile")
    p.add_argument("--uninstall", action="store_true", help="remove session entry and mutterland plugin")
    a = p.parse_args()

    prefix = os.path.abspath(a.prefix)
    build = os.path.abspath(a.builddir)
    session_file = os.path.join(a.session_dir, "mutterland.desktop")

    if a.uninstall:
        for f in [session_file,
                  os.path.join(a.unit_dir, "mutterland.service"),
                  os.path.join(a.unit_dir, "mutterland-shutdown.target"),
                  os.path.join(a.unit_dir, "xdg-desktop-portal.service.d", "mutterland.conf"),
                  os.path.join(a.portals_dir, "mutterland-portals.conf"),
                  os.path.join(prefix, "bin", "mutterland-session")]:
            if os.path.exists(f):
                run(["rm", "-f", f], sudo=not writable(f))
        print("Removed session entry. Installed binaries are left in place "
              "(run 'ninja -C %s uninstall' to remove them)." % build)
        return

    if not a.no_build:
        if not os.path.exists(os.path.join(build, "build.ninja")):
            cmd = ["meson", "setup", build, ROOT, "--prefix", prefix]
            if a.buildtype:
                cmd += ["--buildtype", a.buildtype]
            run(cmd, cwd=ROOT)
        else:
            run(["meson", "configure", build, "--prefix", prefix])
        run(["meson", "compile", "-C", build])

    run(["meson", "install", "-C", build, "--no-rebuild"], sudo=not writable(prefix))

    # Ask meson where things were installed (the plugin dir depends on the API
    # version and libdir; scanning the prefix can hit stale directories).
    inst = json.loads(subprocess.run(["meson", "introspect", build, "--installed"],
                                     capture_output=True, text=True, check=True).stdout)
    src_plugin = next(v for k, v in inst.items() if k.endswith("/libdefault.so"))
    src_lib = next(v for k, v in inst.items() if k.endswith("/libmutter-18.so.0.0.0"))
    mutter = next(v for k, v in inst.items() if k == os.path.join(build, "src", "mutter"))
    found = os.path.dirname(src_plugin)
    # Install a copy named mutterland; the stock libdefault.so stays.
    plugin = os.path.join(found, PLUGIN_NAME)
    run(["install", "-m", "755", src_plugin, plugin], sudo=not writable(found))
    # The mutter binary has no rpath for a non-system prefix, so without this it
    # would load the system libmutter (wrong version -> undefined symbols).
    libdir = os.path.dirname(src_lib)
    ldpath = ":".join([libdir, os.path.dirname(found)])

    if not os.path.exists(mutter):
        sys.exit("error: %s not found after install" % mutter)

    if not a.no_session:
        # Session script + systemd user units + portal config. The compositor
        # runs as mutterland.service so graphical-session.target is active
        # (xdg-desktop-portal requires it).
        sess = os.path.join(prefix, "bin", "mutterland-session")
        stage = os.path.join(build, "mutterland-session-files")
        os.makedirs(stage, exist_ok=True)
        files = {
            "mutterland-session": os.path.join(stage, "mutterland-session"),
            "mutterland.service": os.path.join(stage, "mutterland.service"),
        }
        fill("mutterland-session.in", files["mutterland-session"])
        fill("mutterland.service.in", files["mutterland.service"],
             MUTTER=mutter, PLUGIN=plugin, LDPATH=ldpath)
        run(["install", "-D", "-m", "755", files["mutterland-session"], sess],
            sudo=not writable(os.path.dirname(sess)))
        for name in ("mutterland.service",):
            run(["install", "-D", "-m", "644", files[name], os.path.join(a.unit_dir, name)],
                sudo=not writable(a.unit_dir))
        run(["install", "-D", "-m", "644", os.path.join(DATA, "mutterland-shutdown.target"),
             os.path.join(a.unit_dir, "mutterland-shutdown.target")], sudo=not writable(a.unit_dir))
        run(["install", "-D", "-m", "644", os.path.join(DATA, "xdg-desktop-portal-mutterland.conf"),
             os.path.join(a.unit_dir, "xdg-desktop-portal.service.d", "mutterland.conf")],
            sudo=not writable(a.unit_dir))
        run(["install", "-D", "-m", "644", os.path.join(DATA, "mutterland-portals.conf"),
             os.path.join(a.portals_dir, "mutterland-portals.conf")], sudo=not writable(a.portals_dir))

        tmp = os.path.join(build, "mutterland.desktop")
        with open(tmp, "w") as f:
            f.write(DESKTOP.format(session=sess))
        sudo = not writable(a.session_dir)
        run(["install", "-D", "-m", "644", tmp, session_file], sudo=sudo)

    print("\nInstalled:\n  compositor: %s\n  plugin:     %s" % (mutter, plugin))
    if not a.no_session:
        print("  session:    %s (runs %s via mutterland.service)" % (session_file, sess))
    print("Pick 'Mutterland' from the gear menu on the GDM login screen.")


if __name__ == "__main__":
    main()
