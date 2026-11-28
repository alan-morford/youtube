#!/usr/bin/env python3
"""Build a webOS .ipk for a PDK app, keeping native binaries executable.

palm-package resets every file to 0644, so a PDK binary in its output can't be
exec'd. This produces the same layout palm-package does (package format v2):

  debian-binary              "2.0\n"
  control.tar.gz             ./control
  data.tar.gz                ./usr/palm/applications/<id>/...
                             ./usr/palm/packages/<id>/packageinfo.json (+ icon)

Usage: mkipk.py <staged-app-dir> <out-dir> [--exec PATH ...]
appinfo.json's "main" is always marked executable; --exec adds more
(paths relative to the app dir). All other files get 0644 and dirs 0755.
"""
import argparse
import gzip
import io
import json
import os
import sys
import tarfile
import time

MTIME = int(time.time())


def tar_add_dir(tf, name):
    ti = tarfile.TarInfo(name)
    ti.type = tarfile.DIRTYPE
    ti.mode = 0o755
    ti.mtime = MTIME
    ti.uname = ti.gname = "root"
    tf.addfile(ti)


def tar_add_bytes(tf, name, data, mode):
    ti = tarfile.TarInfo(name)
    ti.size = len(data)
    ti.mode = mode
    ti.mtime = MTIME
    ti.uname = ti.gname = "root"
    tf.addfile(ti, io.BytesIO(data))


def targz(build):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.GNU_FORMAT) as tf:
        build(tf)
    out = io.BytesIO()
    with gzip.GzipFile(fileobj=out, mode="wb", mtime=MTIME) as gz:
        gz.write(raw.getvalue())
    return out.getvalue()


def ar_archive(members):
    out = io.BytesIO()
    out.write(b"!<arch>\n")
    for name, data in members:
        hdr = "%-16s%-12d%-6d%-6d%-8o%-10d`\n" % (name, MTIME, 0, 0, 0o100644, len(data))
        out.write(hdr.encode("ascii"))
        out.write(data)
        if len(data) % 2:
            out.write(b"\n")
    return out.getvalue()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("appdir")
    ap.add_argument("outdir")
    ap.add_argument("--exec", action="append", default=[], dest="execs")
    a = ap.parse_args()

    with open(os.path.join(a.appdir, "appinfo.json")) as f:
        info = json.load(f)
    app_id, version = info["id"], info["version"]
    execs = {info["main"], *a.execs}

    files = []
    for root, dirs, names in os.walk(a.appdir):
        dirs.sort()
        for n in sorted(names):
            full = os.path.join(root, n)
            files.append(os.path.relpath(full, a.appdir).replace(os.sep, "/"))
    missing = [e for e in execs if e not in files]
    if missing:
        sys.exit("mkipk: executable(s) not in app dir: %s" % ", ".join(missing))

    app_prefix = "./usr/palm/applications/%s" % app_id
    pkg_prefix = "./usr/palm/packages/%s" % app_id
    pkginfo = {
        "app": app_id,
        "icon": info.get("icon", "icon.png"),
        "id": app_id,
        "loc_name": info.get("title", app_id),
        "package_format_version": 2,
        "vendor": info.get("vendor", "vitayt"),
        "version": version,
    }
    total = 0

    def build_data(tf):
        nonlocal total
        made = set()
        for d in ["./usr", "./usr/palm", "./usr/palm/applications", app_prefix,
                  "./usr/palm/packages", pkg_prefix]:
            tar_add_dir(tf, d)
            made.add(d)
        for rel in files:
            parts = rel.split("/")[:-1]
            for i in range(1, len(parts) + 1):
                d = app_prefix + "/" + "/".join(parts[:i])
                if d not in made:
                    tar_add_dir(tf, d)
                    made.add(d)
            with open(os.path.join(a.appdir, rel), "rb") as f:
                data = f.read()
            total += len(data)
            tar_add_bytes(tf, app_prefix + "/" + rel, data, 0o755 if rel in execs else 0o644)
        icon = os.path.join(a.appdir, pkginfo["icon"])
        if os.path.exists(icon):
            with open(icon, "rb") as f:
                tar_add_bytes(tf, pkg_prefix + "/" + os.path.basename(icon), f.read(), 0o644)
        tar_add_bytes(tf, pkg_prefix + "/packageinfo.json",
                      json.dumps(pkginfo, indent=2).encode(), 0o644)

    data_tgz = targz(build_data)
    control = (
        "Package: %s\nVersion: %s\nSection: misc\nPriority: optional\n"
        "Architecture: all\nInstalled-Size: %d\nMaintainer: N/A <nobody@example.com>\n"
        "Description: %s\nwebOS-Package-Format-Version: 2\nwebOS-Packager-Version: 3.0.5b38\n"
        % (app_id, version, (total + 1023) // 1024, info.get("title", app_id))
    )
    control_tgz = targz(lambda tf: tar_add_bytes(tf, "./control", control.encode(), 0o644))

    os.makedirs(a.outdir, exist_ok=True)
    out = os.path.join(a.outdir, "%s_%s_all.ipk" % (app_id, version))
    for old in os.listdir(a.outdir):  # keep only the newest build of this app
        if old.startswith(app_id + "_") and old.endswith("_all.ipk") and old != os.path.basename(out):
            os.remove(os.path.join(a.outdir, old))
    with open(out, "wb") as f:
        f.write(ar_archive([("debian-binary", b"2.0\n"),
                            ("control.tar.gz", control_tgz),
                            ("data.tar.gz", data_tgz)]))
    print(out)


if __name__ == "__main__":
    main()
