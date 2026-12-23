#!/usr/bin/env python3
"""Collect the browser engine with everything it needs in a folder of its own: bundle.py OUT PROGRAM [PLUGIN…]"""
import glob, os, re, shutil, subprocess, sys
out, program = sys.argv[1:3]
L = "/usr/lib/aarch64-linux-gnu"
plugins = """adaptivedemux2 alsa app audioconvert audiofx audioparsers audioresample autodetect coreelements deinterlace
faad gio hls icydemux id3demux interleave isomp4 matroska mpegtsdemux mpg123 ogg opengl opus opusparse playback subparse
typefindfunctions video4linux2 videoconvertscale videofilter videoparsersbad volume vorbis vpx""".split()
files = [f"{L}/gstreamer-1.0/libgst{p}.so" for p in plugins]
missing = [f for f in files if not os.path.exists(f)]
if missing: sys.exit("missing " + " ".join(missing))
files += [f"{L}/wpe-webkit-2.0/{n}" for n in ("WPENetworkProcess", "WPEWebProcess", "WPEGPUProcess")]
files += glob.glob(f"{L}/wpe-webkit-2.0/injected-bundle/*.so")
files += glob.glob(f"{L}/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner") + glob.glob(f"{L}/gio/modules/libgiognutls.so")
files += [f"{L}/{n}" for n in ("libEGL_mesa.so.0", "gbm/dri_gbm.so", "libEGL.so.1", "libGLESv2.so.2", "libGLdispatch.so.0", "libnss_dns.so.2", "libnss_files.so.2")]
files += ["/usr/bin/bwrap", "/usr/bin/xdg-dbus-proxy", "/lib/ld-linux-aarch64.so.1", program]
files += [f for f in sys.argv[3:]]
done = set()
def put(path, target=None):
    target = out + (target or path)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    shutil.copyfile(path, target)
    os.chmod(target, 0o755 if os.access(path, os.X_OK) or ".so" in path else 0o644)
def add(path, target=None):
    if path in done: return
    done.add(path)
    put(path, target)
    names = subprocess.run(["ldd", path], capture_output=True, text=True).stdout
    if "not found" in names: sys.exit(path + ": " + names)
    for lib in re.findall(r"=> (/\S+)", names):
        add(lib.replace("/lib/", "/usr/lib/", 1) if lib.startswith("/lib/") else lib)
for f in files:
    if f == program: add(f, "/usr/bin/fos-screen")
    elif f in sys.argv[3:]: add(f, f"{L}/gstreamer-1.0/" + os.path.basename(f))
    elif f.startswith("/lib/"): put(f, "/usr" + f)
    else: add(f)
for d in ("/usr/share/X11/xkb", "/etc/fonts", "/usr/share/fontconfig/conf.avail", "/usr/share/fonts/truetype", "/usr/share/alsa", "/usr/share/mime", "/usr/share/glvnd/egl_vendor.d", "/usr/share/icu"):
    if os.path.isdir(d): shutil.copytree(d, out + d, dirs_exist_ok=True, symlinks=False, ignore_dangling_symlinks=True)
put("/etc/ssl/certs/ca-certificates.crt")
for link, target in (("lib", "usr/lib"), ("bin", "usr/bin"), ("sbin", "usr/bin")): os.path.lexists(f"{out}/{link}") or os.symlink(target, f"{out}/{link}")
for d in ("dev", "proc", "sys", "tmp", "run", "data", "home", "var/cache/fontconfig"): os.makedirs(f"{out}/{d}", exist_ok=True)
# Which packages of Debian all this comes from, with their licences.
packages = set()
for f in [f for f in done | {"/usr/share/X11/xkb", "/usr/share/alsa", "/usr/share/mime", "/etc/fonts"} | set(glob.glob("/usr/share/fonts/truetype/*/*")) if f != program and f not in sys.argv[3:]]:
    for name in (f, os.path.realpath(f), f.replace("/usr/lib/", "/lib/", 1)):
        found = subprocess.run(["dpkg", "-S", name], capture_output=True, text=True).stdout
        if found:
            packages |= {p.strip().split(":")[0] for line in found.splitlines() for p in line.rsplit(": ", 1)[0].split(",") if not line.startswith("diversion")}
            break
    else: sys.exit("no package has " + f)
for name in packages: put(f"/usr/share/doc/{name}/copyright") if os.path.exists(f"/usr/share/doc/{name}/copyright") else sys.exit("no licence of " + name)
shutil.copytree("/usr/share/common-licenses", out + "/usr/share/common-licenses", dirs_exist_ok=True)
versions = subprocess.run(["dpkg-query", "-W", "-f", "${Package} ${Version} source: ${source:Package} ${source:Version}\n", *sorted(packages)], capture_output=True, text=True).stdout
open(out + "/usr/share/doc/PACKAGES", "w").write(versions)
text = {"etc/passwd": "root:x:0:0::/:/bin/false\nweb:x:1000:1000::/data:/bin/false\n", "etc/group": "root:x:0:\nweb:x:1000:\n",
        "etc/nsswitch.conf": "passwd: files\ngroup: files\nhosts: files dns\n", "etc/hosts": "127.0.0.1 localhost\n", "etc/resolv.conf": "", "etc/asound.conf": "", "etc/machine-id": ""}
for n, t in text.items(): open(f"{out}/{n}", "w").write(t)
subprocess.run(["fc-cache", "-s", "-y", out], check=False, stderr=subprocess.DEVNULL)
