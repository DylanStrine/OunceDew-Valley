#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The prebuilt Switch 2 CoreCLR: build.py downloads it instead of compiling the runtime.

    python3 tools/prebuilt.py id      # the runtime ID for this checkout
    python3 tools/prebuilt.py pack    # make the release archive from your own built runtime
    python3 tools/prebuilt.py fetch   # download, verify and unpack it (build.py does this)

The archive holds only the CoreCLR static libraries (debug info stripped), one generated
header, the CoreCLR fork's src/native headers (needed to compile the app) and their licence
files. No game files. It's unpacked into work/sts2, where "make coreclr" would have put it.

The runtime ID is a hash of everything the runtime is built from: the pinned commits in
tools/setup.sh and the runtime patches in patches/. prebuilt.txt (written by "pack", committed)
names the ID, the archive's SHA-256 and its URL. build.py uses the download only when that ID
is this checkout's, so after a patch changes it builds from source until a new archive is
packed and uploaded.
"""

import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STS2 = os.path.join(ROOT, "work", "sts2")
CORECLR = os.path.join(STS2, "build", "coreclr-switch2")
RUNTIME_SRC = os.path.join(STS2, "work", "dotnet-runtime")
INFO = os.path.join(ROOT, "prebuilt.txt")
MARKER = os.path.join(CORECLR, ".prebuilt-id")
FORMAT = "1"          # bump when the archive's layout or contents change
REPO = "DylanStrine/OunceDew-Valley"
PINS = ("STS2_COMMIT", "DEVKIT_COMMIT", "RUNTIME_COMMIT", "LIBOUNCE_COMMIT")

# The libraries host/Makefile links (CORECLR_LIBS), relative to the CoreCLR build directory.
LIBS = [
    "dlls/mscoree/coreclr/libcoreclr_static.a",
    "pal/src/libcoreclrpal.a",
    "nativeresources/libnativeresourcestring.a",
    "minipal/Unix/libcoreclrminipal.a",
    "gc/unix/libgc_pal.a",
    "libs-native/System.Globalization.Native/libSystem.Globalization.Native.a",
    "libs-native/System.IO.Compression.Native/libSystem.IO.Compression.Native.a",
    "pal/src/eventprovider/dummyprovider/libeventprovider.a",
    "palrt/libpalrt.a",
]
HEADERS = ["libs-native/Common/pal_config.h"]
LICENCES = ["LICENSE.TXT", "THIRD-PARTY-NOTICES.TXT", "PATENTS.TXT"]


def pins():
    text = open(os.path.join(ROOT, "tools", "setup.sh")).read()
    out = {}
    for name in PINS:
        m = re.search(rf"^{name}=([0-9a-f]{{40}})$", text, re.M)
        if not m:
            sys.exit(f"tools/setup.sh has no {name}= line")
        out[name] = m.group(1)
    return out


def patches():
    d = os.path.join(ROOT, "patches")
    return sorted(p for p in os.listdir(d) if p.endswith(".patch"))


def runtime_id():
    h = hashlib.sha256(f"format {FORMAT}\n".encode())
    for name, commit in sorted(pins().items()):
        h.update(f"{name} {commit}\n".encode())
    for p in patches():
        h.update(f"patch {p}\n".encode())
        h.update(open(os.path.join(ROOT, "patches", p), "rb").read())
    return h.hexdigest()[:16]


def read_info():
    if not os.path.isfile(INFO):
        return {}
    out = {}
    for line in open(INFO):
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def installed_id():
    """The ID of the prebuilt runtime unpacked in work/sts2 (None if it was built from source)."""
    try:
        return open(MARKER).read().strip()
    except OSError:
        return None


def available():
    """(usable, reason): is there a prebuilt runtime for this checkout?"""
    info = read_info()
    if not info.get("id") or not info.get("sha256") or not info.get("url"):
        return False, "no prebuilt runtime is listed in prebuilt.txt"
    if info["id"] != runtime_id():
        return False, "the runtime patches or pinned commits changed since prebuilt.txt was made"
    return True, ""


# ---- pack ------------------------------------------------------------------------------------

def git_head(path):
    r = subprocess.run(["git", "-C", path, "rev-parse", "HEAD"], capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def pack():
    rid, p = runtime_id(), pins()
    # The runtime must have been built from source, from exactly what the ID describes.
    if git_head(STS2) != p["STS2_COMMIT"]:
        sys.exit("work/sts2 isn't at STS2_COMMIT (tools/setup.sh); run make setup first")
    if git_head(RUNTIME_SRC) != p["RUNTIME_COMMIT"]:
        sys.exit("work/sts2/work/dotnet-runtime isn't a checkout at RUNTIME_COMMIT: build the runtime\n"
                 "from source (python3 build.py --from-source) before packing it")
    stamp = os.path.join(RUNTIME_SRC, ".ounce-applied-patches")
    applied = open(stamp).read().split() if os.path.isfile(stamp) else []
    missing = [x for x in patches() if x not in applied]
    if missing:
        sys.exit(f"these patches aren't applied to the runtime yet: {', '.join(missing)} (run make coreclr)")
    extra = [x for x in applied if x not in patches()]
    if extra:
        sys.exit(f"the runtime has patches that aren't in patches/ any more: {', '.join(extra)}\n"
                 "Rebuild it from a fresh checkout before packing.")
    newest_patch = max((os.path.getmtime(os.path.join(ROOT, "patches", x)) for x in patches()), default=0)
    for lib in LIBS:
        path = os.path.join(CORECLR, lib)
        if not os.path.isfile(path):
            sys.exit(f"missing {path}: run make coreclr")
        if os.path.getmtime(path) < newest_patch:
            sys.exit(f"{lib} is older than the newest patch: run make coreclr")
    if installed_id():
        sys.exit("the runtime in work/sts2 came from a prebuilt archive; pack only one built from source")

    out_dir = os.path.join(ROOT, "work", "prebuilt")
    stage = os.path.join(out_dir, "stage")
    shutil.rmtree(stage, ignore_errors=True)
    os.makedirs(stage)
    build_rel = "build/coreclr-switch2"

    # Strip debug info with the devkit's own strip (the symbols stay): about 660 MB -> 50 MB.
    for lib in LIBS:
        dst = os.path.join(stage, build_rel, lib)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(os.path.join(CORECLR, lib), dst)
    print("Stripping debug info...")
    r = subprocess.run(["docker", "run", "--rm", "-v", f"{stage}:/s", "ounce-devkit:latest", "sh", "-c",
                        ". /opt/devkitpro/switch2vars.sh >/dev/null 2>&1; cd /s/" + build_rel +
                        " && aarch64-none-elf-strip --strip-debug " + " ".join(LIBS)])
    if r.returncode != 0:
        sys.exit("strip failed (is Docker running, with the ounce-devkit:latest image?)")
    for hdr in HEADERS:
        dst = os.path.join(stage, build_rel, hdr)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(os.path.join(CORECLR, hdr), dst)

    lic = os.path.join(stage, build_rel, "LICENSES")
    os.makedirs(lic)
    for name in LICENCES:
        shutil.copy2(os.path.join(RUNTIME_SRC, name), os.path.join(lic, "dotnet-runtime-" + name))
    with open(os.path.join(stage, build_rel, "PREBUILT.txt"), "w") as f:
        f.write(f"Prebuilt Switch 2 CoreCLR for Ouncedew-Valley, runtime ID {rid}.\n\n"
                "Built with tools/setup.sh and 'make coreclr' from:\n")
        f.write(f"  ounce-the-spire-2  https://github.com/asuasu/ounce-the-spire-2  {p['STS2_COMMIT']}\n")
        f.write(f"  CoreCLR fork       https://github.com/asuasu/dotnet-runtime-ounce  {p['RUNTIME_COMMIT']}\n")
        f.write(f"  ounce-devkit       https://github.com/ouncebrew/ounce-devkit  {p['DEVKIT_COMMIT']}\n")
        f.write(f"  libounce           https://github.com/asuasu/libounce  {p['LIBOUNCE_COMMIT']}\n")
        f.write("with these patches from https://github.com/" + REPO + " (patches/):\n")
        for x in patches():
            f.write(f"  {x}\n")
        f.write("\nDebug info was stripped (aarch64-none-elf-strip --strip-debug).\n"
                "The .NET runtime is MIT-licensed (LICENSES/), with the third-party notices it ships.\n"
                "The libraries also include ounce-the-spire-2's runtime/switch2/coreclr_compat.c and\n"
                "coreclr_doublemapping.cpp, used under that repository's own terms (at the time of\n"
                "writing it has no LICENSE file).\n")
    with open(marker_in(stage), "w") as f:
        f.write(rid + "\n")

    name = f"coreclr-switch2-{rid}.tar.gz"
    archive = os.path.join(out_dir, name)
    print(f"Writing {os.path.relpath(archive, ROOT)}...")

    def clean(ti):
        ti.uid = ti.gid = 0
        ti.uname = ti.gname = ""
        return ti

    with tarfile.open(archive, "w:gz", compresslevel=9, dereference=True) as tar:
        tar.add(os.path.join(stage, "build"), arcname="build", filter=clean)
        # The CoreCLR fork's src/native: the app includes its headers (host/Makefile).
        native = os.path.join(RUNTIME_SRC, "src", "native")
        tar.add(native, arcname="work/dotnet-runtime/src/native", filter=clean)
    shutil.rmtree(stage)

    digest, size = sha256(archive), os.path.getsize(archive)
    url = f"https://github.com/{REPO}/releases/download/runtime-{rid}/{name}"
    with open(INFO, "w") as f:
        f.write("# The prebuilt Switch 2 CoreCLR that build.py downloads (written by tools/prebuilt.py pack).\n"
                "# Used only while 'python3 tools/prebuilt.py id' prints this id.\n")
        f.write(f"id={rid}\nsha256={digest}\nsize={size}\nurl={url}\n")
    print(f"\nDone: {archive} ({size / 1e6:.0f} MB)\nSHA-256 {digest}\n")
    print(f"prebuilt.txt is updated. Upload the archive to a GitHub release tagged runtime-{rid}\n"
          f"(so it's at {url}),\nthen commit prebuilt.txt.")


def marker_in(stage):
    return os.path.join(stage, "build", "coreclr-switch2", ".prebuilt-id")


# ---- fetch -----------------------------------------------------------------------------------

def safe_members(tar):
    allowed = ("build/coreclr-switch2/", "work/dotnet-runtime/src/native/")
    for m in tar.getmembers():
        n = m.name
        if n.startswith("/") or ".." in n.split("/") or not (m.isfile() or m.isdir()):
            raise ValueError(f"unexpected entry in the archive: {n}")
        if not any((n + "/").startswith(a) or a.startswith(n + "/") for a in allowed):
            raise ValueError(f"unexpected entry in the archive: {n}")
        yield m


def fetch(verbose=True):
    """Download, verify and unpack the prebuilt runtime. Returns (ok, reason)."""
    ok, why = available()
    if not ok:
        return False, why
    info = read_info()
    rid = info["id"]
    dl = os.path.join(ROOT, "work", "download")
    os.makedirs(dl, exist_ok=True)
    archive = os.path.join(dl, os.path.basename(info["url"]))
    if not (os.path.isfile(archive) and sha256(archive) == info["sha256"]):
        part = archive + ".part"
        for attempt in range(1, 4):
            if verbose:
                size = f" ({int(info['size']) / 1e6:.0f} MB)" if info.get("size", "").isdigit() else ""
                print(f"    downloading the prebuilt runtime{size}, attempt {attempt}...", flush=True)
            if os.path.exists(part):
                os.remove(part)
            r = subprocess.run(["curl", "-fL", "--retry", "3", "--connect-timeout", "30",
                                "--progress-bar", "-o", part, info["url"]])
            if r.returncode == 0 and sha256(part) == info["sha256"]:
                os.replace(part, archive)
                break
            if r.returncode == 0:
                print("    the download doesn't match prebuilt.txt's SHA-256", flush=True)
            if attempt < 3:
                time.sleep(5 * attempt)
        else:
            if os.path.exists(part):
                os.remove(part)
            return False, f"couldn't download a verified copy of {info['url']}"
    # Unpack into a fresh directory first, then move it into place.
    tmp = os.path.join(STS2, ".prebuilt-unpack")
    shutil.rmtree(tmp, ignore_errors=True)
    try:
        with tarfile.open(archive, "r:gz") as tar:
            tar.extractall(tmp, members=list(safe_members(tar)))
    except (tarfile.TarError, ValueError, OSError) as e:
        shutil.rmtree(tmp, ignore_errors=True)
        return False, f"couldn't unpack the prebuilt runtime: {e}"
    got = os.path.join(tmp, "build", "coreclr-switch2")
    try:
        if open(os.path.join(got, ".prebuilt-id")).read().strip() != rid:
            raise OSError("ID mismatch")
        for lib in LIBS + HEADERS:
            if not os.path.isfile(os.path.join(got, lib)):
                raise OSError(f"{lib} missing")
    except OSError as e:
        shutil.rmtree(tmp, ignore_errors=True)
        return False, f"the prebuilt archive isn't complete ({e})"
    os.makedirs(os.path.dirname(CORECLR), exist_ok=True)
    shutil.rmtree(CORECLR, ignore_errors=True)
    os.replace(got, CORECLR)
    native = os.path.join(RUNTIME_SRC, "src", "native")
    if not os.path.isdir(os.path.join(RUNTIME_SRC, ".git")):
        # Only headers: a source checkout (from --from-source) is left as it is.
        shutil.rmtree(native, ignore_errors=True)
        os.makedirs(os.path.dirname(native), exist_ok=True)
        os.replace(os.path.join(tmp, "work", "dotnet-runtime", "src", "native"), native)
    shutil.rmtree(tmp, ignore_errors=True)
    return True, ""


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "id":
        print(runtime_id())
    elif cmd == "pack":
        pack()
    elif cmd == "fetch":
        ok, why = fetch()
        print("prebuilt runtime unpacked" if ok else f"not used: {why}")
        sys.exit(0 if ok else 1)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
