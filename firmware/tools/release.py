#!/usr/bin/env python3
"""Prepare a MeowBox release (docs/firmware_v0.2.0.md, 3.2): manifest.json + meowbox-<ver>.bin [+ agent installer]
+ SHA2-256SUMS of those files (the PC agent refuses to run an installer it cannot check).

Run from firmware/ after `python web/build.py` and `idf.py build`:

  python tools/release.py --notes release_notes.json                 # writes dist/release/<ver>/, nothing published
  python tools/release.py --notes release_notes.json --publish       # + gh release create v<ver> (repo must be clean)
  python tools/release.py --notes n.json --base-url http://192.168.1.10:8000/   # local test server instead of GitHub
  python tools/release.py --notes n.json --body body.md --edit-body   # only replace the body of the published v<ver>

release_notes.json: {"vi": ["Giao diện web nhẹ hơn", ...], "en": ["Lighter web UI", ...], "min_ver": "0.1.0"}
(short lines shown on the web page; the long notes go in the GitHub release body, see --body).
The body is written from docs/release-template.md: {ver} is filled in, HTML comments are dropped, and a body with
"TODO" left in it is refused. --publish needs one.

The version comes from PROJECT_VER in CMakeLists.txt and must match the one inside build/meowbox.bin. The speaker
reads releases/latest/download/manifest.json, checks app.size and app.sha256 of what it wrote to flash, and only then
switches to the new image. Stdlib only (+ the gh CLI for --publish).
"""
import argparse, hashlib, json, os, re, shutil, struct, subprocess, sys, time

FW = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
REPO = "phuc4real/meowbox-esp32"
PROTO = 3  # PC agent <-> speaker protocol (docs/firmware_v0.2.0.md, 2.6); bump together with the agent (MB_PROTO)


def project_ver():
    m = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)', open(os.path.join(FW, "CMakeLists.txt"), encoding="utf-8").read())
    if not m:
        sys.exit("PROJECT_VER not found in CMakeLists.txt")
    return m.group(1)


def bin_version(path):
    """esp_app_desc_t sits right after the image header + first segment header (offset 0x20); version at +16."""
    b = open(path, "rb").read(0x20 + 256)
    magic = struct.unpack_from("<I", b, 0x20)[0]
    if b[0] != 0xE9 or magic != 0xABCD5432:
        sys.exit(f"{path}: not an ESP app image with an app descriptor")
    return b[0x20 + 16:0x20 + 48].split(b"\0")[0].decode()


def git(*a):
    return subprocess.run(["git", *a], cwd=FW, capture_output=True, text=True).stdout.strip()


def render_body(path, ver):
    """The release body from a copy of docs/release-template.md, or exit with what is still missing."""
    body = open(path, encoding="utf-8").read()
    body = re.sub(r"<!--.*?-->[ \t]*\n?", "", body, flags=re.S).replace("{ver}", ver)
    body = re.sub(r"\n{3,}", "\n\n", body).strip() + "\n"
    left = [ln.strip() for ln in body.splitlines() if "TODO" in ln or re.search(r"\{\w+\}", ln)]
    if left:
        sys.exit(f"{path}: fill in or delete these lines first:\n  " + "\n  ".join(left))
    return body


def write_body(out, body):
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, "body.md")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(body)
    return path


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--notes", required=True, help="release_notes.json with vi/en short lines (and optional min_ver)")
    ap.add_argument("--bin", default=os.path.join(FW, "build", "meowbox.bin"))
    ap.add_argument("--agent", help="MeowBoxAgent-Setup-<ver>.exe to attach")
    ap.add_argument("--base-url", help="where the files will be served (default: the GitHub release download URL)")
    ap.add_argument("--body", help="markdown file for the GitHub release body")
    ap.add_argument("--publish", action="store_true", help="create the GitHub release with gh (asks nothing)")
    ap.add_argument("--edit-body", action="store_true", help="only replace the body of the published v<ver>")
    a = ap.parse_args()
    if (a.publish or a.edit_body) and not a.body:
        sys.exit("--publish needs --body: copy docs/release-template.md and fill it in")

    ver = project_ver()
    tag = f"v{ver}"
    out = os.path.join(FW, "dist", "release", ver)
    body = render_body(a.body, ver) if a.body else None
    if a.edit_body:
        p = write_body(out, body)
        subprocess.run(["gh", "release", "edit", tag, "--repo", REPO, "--notes-file", p], check=True)
        print("body updated", f"https://github.com/{REPO}/releases/tag/{tag}")
        return 0
    bver = bin_version(a.bin)
    if bver != ver:
        sys.exit(f"build/meowbox.bin is {bver!r} but PROJECT_VER is {ver!r}: rebuild")
    notes = json.load(open(a.notes, encoding="utf-8"))
    if not (isinstance(notes.get("vi"), list) and isinstance(notes.get("en"), list)):
        sys.exit("notes need 'vi' and 'en' lists")
    base = a.base_url or f"https://github.com/{REPO}/releases/download/{tag}/"
    if not base.endswith("/"):
        base += "/"

    # speakers install only a signed firmware (components/net/ota_sig.c): sign with the release key
    signed = os.path.join(os.path.dirname(a.bin), f"meowbox-{ver}-signed.bin")
    subprocess.run([sys.executable, os.path.join(FW, "tools", "sign_fw.py"), "sign", a.bin, "-o", signed], check=True)
    data = open(signed, "rb").read()
    name = f"meowbox-{ver}.bin"
    manifest = {
        "ver": ver, "proto": PROTO, "date": time.strftime("%Y-%m-%d"),
        "notes": {"vi": notes["vi"], "en": notes["en"]},
        "app": {"file": name, "url": base + name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()},
        "min_ver": notes.get("min_ver", "0.1.0"),
        "page": f"https://github.com/{REPO}/releases/tag/{tag}",
        "commit": git("rev-parse", "--short", "HEAD"),
    }
    os.makedirs(out, exist_ok=True)
    shutil.copyfile(signed, os.path.join(out, name))
    files = [os.path.join(out, name), os.path.join(out, "manifest.json")]
    if a.agent:
        shutil.copy(a.agent, out)
        files.append(os.path.join(out, os.path.basename(a.agent)))
    json.dump(manifest, open(files[1], "w", encoding="utf-8"), ensure_ascii=False, indent=1)
    # the PC agent checks its installer against this before running it (pc-agent/src/update.rs)
    sums = os.path.join(out, "SHA2-256SUMS")
    with open(sums, "w", encoding="utf-8", newline="\n") as f:
        for p in files:
            f.write(f"{hashlib.sha256(open(p, 'rb').read()).hexdigest()}  {os.path.basename(p)}\n")
    files.append(sums)
    body_path = write_body(out, body) if body else None
    print(f"{tag}: {name} {len(data)} B sha256 {manifest['app']['sha256'][:16]}... -> {out}")

    if a.publish:
        if git("status", "--porcelain", "--untracked-files=no"):
            sys.exit("working tree has uncommitted changes: commit first")
        if git("tag", "-l", tag):
            sys.exit(f"tag {tag} already exists")
        cmd = ["gh", "release", "create", tag, *files, "--repo", REPO, "--title", f"MeowBox {ver}"]
        cmd += ["--notes-file", body_path]
        subprocess.run(cmd, check=True)
        print("published", manifest["page"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
