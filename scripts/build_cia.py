#!/usr/bin/env python3
import json
import os
import re
import stat
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

TOOLS_DIR = os.path.abspath("cia_tools")
os.makedirs(TOOLS_DIR, exist_ok=True)
TOKEN = os.environ.get("GH_TOKEN", "")


def make_headers(api=False):
    h = {"User-Agent": "Flash3DS-CI-Builder"}
    if api:
        h["Accept"] = "application/vnd.github+json"
    if TOKEN:
        h["Authorization"] = f"Bearer {TOKEN}"
    return h


def http_get_text(url):
    req = urllib.request.Request(url, headers=make_headers(api=False))
    with urllib.request.urlopen(req, timeout=30) as resp:
        return resp.read().decode("utf-8", errors="replace")


def http_get_json(url):
    req = urllib.request.Request(url, headers=make_headers(api=True))
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def download_file(url, dest_path):
    req = urllib.request.Request(url, headers=make_headers(api=False))
    with urllib.request.urlopen(req, timeout=60) as resp, open(dest_path, "wb") as out:
        out.write(resp.read())


def make_executable(path):
    st = os.stat(path)
    os.chmod(path, st.st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)


def find_binary_in_zip(zip_path, bin_name, dest_path):
    with zipfile.ZipFile(zip_path, "r") as zf:
        candidates = []
        for name in zf.namelist():
            if name.endswith("/"):
                continue
            base = os.path.basename(name)
            low = name.lower()
            if base == bin_name and not low.endswith(".exe"):
                score = 0
                if "linux-x86_64" in low or "linux_x86_64" in low or "ubuntu" in low:
                    score += 10
                elif "linux" in low:
                    score += 5
                elif any(x in low for x in ["macos", "darwin", "win", "arm", "i686", "32"]):
                    score -= 10
                candidates.append((score, name))
        if not candidates:
            return False
        candidates.sort(key=lambda x: x[0], reverse=True)
        chosen = candidates[0][1]
        print(f"Extracting {chosen} -> {dest_path}", flush=True)
        with zf.open(chosen) as src, open(dest_path, "wb") as dst:
            dst.write(src.read())
        make_executable(dest_path)
        return True


def binary_works(path, test_args):
    try:
        r = subprocess.run([path] + test_args, capture_output=True, text=True, timeout=10)
        combined = (r.stdout or "") + (r.stderr or "")
        return r.returncode not in (126, 127) and len(combined.strip()) > 0
    except Exception as e:
        print(f"Binary test failed for {path}: {e}", flush=True)
        return False


def fetch_makerom():
    dest = os.path.join(TOOLS_DIR, "makerom")
    try:
        releases = http_get_json("https://api.github.com/repos/3DSGuy/Project_CTR/releases?per_page=20")
        for rel in releases:
            for asset in rel.get("assets", []):
                name = asset.get("name", "").lower()
                if "makerom" in name and ("ubuntu" in name or "linux" in name) and "x86_64" in name and name.endswith(".zip"):
                    print(f"Downloading makerom: {asset['name']}", flush=True)
                    with tempfile.NamedTemporaryFile(suffix=".zip", delete=False) as tf:
                        zpath = tf.name
                    download_file(asset["browser_download_url"], zpath)
                    ok = find_binary_in_zip(zpath, "makerom", dest)
                    os.unlink(zpath)
                    if ok and binary_works(dest, ["-h"]):
                        print("Using prebuilt makerom!", flush=True)
                        return dest
    except Exception as e:
        print(f"makerom release download failed ({e}), building from source...", flush=True)

    src_dir = os.path.join(TOOLS_DIR, "Project_CTR")
    subprocess.run(["git", "clone", "--depth", "1", "https://github.com/3DSGuy/Project_CTR.git", src_dir], check=True)
    makerom_dir = os.path.join(src_dir, "makerom")
    subprocess.run(["make", "-C", makerom_dir, "deps"], check=True)
    subprocess.run(["make", "-C", makerom_dir], check=True)
    for cand in [os.path.join(makerom_dir, "bin", "makerom"), os.path.join(makerom_dir, "makerom")]:
        if os.path.isfile(cand):
            make_executable(cand)
            return cand
    raise RuntimeError("Failed to build makerom from source")


def fetch_bannertool():
    dest = os.path.join(TOOLS_DIR, "bannertool")
    try:
        releases = http_get_json("https://api.github.com/repos/Epicpkmn11/bannertool/releases?per_page=10")
        for rel in releases:
            for asset in rel.get("assets", []):
                name = asset.get("name", "").lower()
                if name.endswith(".zip") and ("bannertool" in name or "linux" in name):
                    print(f"Downloading bannertool: {asset['name']}", flush=True)
                    with tempfile.NamedTemporaryFile(suffix=".zip", delete=False) as tf:
                        zpath = tf.name
                    download_file(asset["browser_download_url"], zpath)
                    ok = find_binary_in_zip(zpath, "bannertool", dest)
                    os.unlink(zpath)
                    if ok and binary_works(dest, []):
                        print("Using prebuilt bannertool!", flush=True)
                        return dest
    except Exception as e:
        print(f"bannertool prebuilt fetch failed ({e}), building from source...", flush=True)

    src_dir = os.path.join(TOOLS_DIR, "3ds-bannertool")
    subprocess.run(["git", "clone", "--depth", "1", "--recursive", "https://github.com/carstene1ns/3ds-bannertool.git", src_dir], check=True)
    bdir = os.path.join(src_dir, "build")
    subprocess.run(["cmake", "-S", src_dir, "-B", bdir], check=True)
    subprocess.run(["cmake", "--build", bdir], check=True)
    for root, _, files in os.walk(bdir):
        if "bannertool" in files:
            cand = os.path.join(root, "bannertool")
            make_executable(cand)
            return cand
    raise RuntimeError("Failed to build bannertool")


def prepare_verified_rsf():
    with open("cia.rsf", "r", encoding="utf-8") as f:
        rsf_text = f.read()

    # Auto-check Project_CTR's exheader.c to verify whether Priority gets +0x20 offset or is direct
    try:
        exhdr_src = http_get_text("https://raw.githubusercontent.com/3DSGuy/Project_CTR/master/makerom/src/exheader.c")
        prio_lines = [ln.strip() for ln in exhdr_src.splitlines() if "Priority" in ln or "priority" in ln]
        adds_offset = any(("+ 0x20" in ln or "+ 32" in ln or "+= 0x20" in ln or "+= 32" in ln) for ln in prio_lines)
        target_prio = "16" if adds_offset else "48"
        print(f"Verified makerom Priority rule from exheader.c: adds_offset={adds_offset} -> Priority={target_prio}", flush=True)
        rsf_text = re.sub(r"(Priority\s*:\s*)\d+", rf"\g<1>{target_prio}", rsf_text)
    except Exception as e:
        print(f"Could not inspect exheader.c ({e}); keeping local Priority setting.", flush=True)

    with open("cia_build.rsf", "w", encoding="utf-8", newline="\n") as f:
        f.write(rsf_text)
    return "cia_build.rsf"


def main():
    for req_file in ["Flash3DS.elf", "Flash3DS.smdh", "banner.png", "banner.wav", "cia.rsf"]:
        if not os.path.isfile(req_file):
            sys.exit(f"Missing required input file: {req_file}")

    bannertool = fetch_bannertool()
    makerom = fetch_makerom()
    rsf_file = prepare_verified_rsf()

    print("Generating banner.bin...", flush=True)
    r1 = subprocess.run(
        [bannertool, "makebanner", "-i", "banner.png", "-a", "banner.wav", "-o", "banner.bin"],
        capture_output=True, text=True
    )
    print(r1.stdout, r1.stderr, flush=True)
    if r1.returncode != 0:
        sys.exit(f"bannertool failed with code {r1.returncode}")

    print("Packaging Flash3DS.cia...", flush=True)
    r2 = subprocess.run([
        makerom,
        "-f", "cia",
        "-o", "Flash3DS.cia",
        "-rsf", rsf_file,
        "-target", "t",
        "-exefslogo",
        "-elf", "Flash3DS.elf",
        "-icon", "Flash3DS.smdh",
        "-banner", "banner.bin",
        "-major", "1",
        "-minor", "0",
        "-micro", "0",
    ], capture_output=True, text=True)
    print(r2.stdout, r2.stderr, flush=True)
    if r2.returncode != 0:
        sys.exit(f"makerom failed with code {r2.returncode}")

    if not os.path.isfile("Flash3DS.cia") or os.path.getsize("Flash3DS.cia") == 0:
        sys.exit("Flash3DS.cia was not created properly.")

    print(f"SUCCESS! Built Flash3DS.cia ({os.path.getsize('Flash3DS.cia')} bytes)", flush=True)


if __name__ == "__main__":
    main()
