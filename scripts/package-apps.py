#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Build and publish downloadable ztOS app bundles to GitHub Releases."""
from __future__ import annotations

import argparse
import base64
import hashlib
import io
import json
import os
import platform
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CATALOG_PATH = ROOT / "apps" / "catalog.json"
SDK_DIR = ROOT / "sdk"
DEFAULT_REPO = "WollyDev24/ztOS"
DEFAULT_TAG = "apps-latest"
ELF_MACHINES = {"aarch64": 183, "x86_64": 62}


class PackError(Exception):
    pass


def normalize_arch(arch: str) -> str:
    return {"arm64": "aarch64", "amd64": "x86_64"}.get(arch, arch)


def host_arch() -> str:
    return normalize_arch(platform.machine())


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def check_elf_arch(path: Path, expected_arch: str) -> None:
    if expected_arch not in ELF_MACHINES:
        raise PackError(f"unsupported target architecture: {expected_arch}")
    with path.open("rb") as f:
        hdr = f.read(20)
    if len(hdr) >= 20 and hdr[:4] == b"\x7fELF":
        machine = struct.unpack("<H", hdr[18:20])[0]
        want = ELF_MACHINES[expected_arch]
        if machine != want:
            got = {v: k for k, v in ELF_MACHINES.items()}.get(machine, f"e_machine={machine}")
            raise PackError(f"{path} is built for {got}, expected {expected_arch}")


def load_catalog() -> list[dict]:
    if not CATALOG_PATH.is_file():
        raise PackError(f"missing catalog: {CATALOG_PATH}")
    data = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
    apps = data.get("apps")
    if not isinstance(apps, list):
        raise PackError("catalog.json has no 'apps' list")
    return apps


def build_sdk_app(app: dict, arch: str) -> Path:
    app_dir = ROOT / app["dir"]
    if str(SDK_DIR) not in sys.path:
        sys.path.insert(0, str(SDK_DIR))
    from ztos_sdk import cli as sdk  # type: ignore

    project = sdk.find_project(str(app_dir))
    python_ver = f"{sys.version_info.major}.{sys.version_info.minor}"
    built = sdk.build(project, arch, python=python_ver)
    check_elf_arch(built, arch)
    dest = app_dir / app["exec"]
    if built.resolve() != dest.resolve():
        shutil.copy2(built, dest)
    return dest


def resolve_build_mode(mode: str, target_arch: str, rootfs: Path) -> str:
    if mode != "auto":
        return mode
    if host_arch() == target_arch:
        return "native"
    if (rootfs / "usr" / "bin" / "make").is_file():
        return "chroot"
    raise PackError(
        f"cannot build {target_arch} native C apps on {host_arch()} automatically "
        f"(no make in {rootfs}); pass --mode phone, --mode chroot --rootfs <path>, or --mode prebuilt"
    )


def build_make_native(app: dict, arch: str) -> None:
    app_dir = ROOT / app["dir"]
    subprocess.run(["make", "-C", str(app_dir), "clean", "all"], check=True)
    for opt in app.get("optional_binaries", []):
        subprocess.run(["make", "-C", str(app_dir), opt], check=False)


def build_make_chroot(app: dict, arch: str, rootfs: Path) -> None:
    if not rootfs.is_dir():
        raise PackError(f"rootfs does not exist: {rootfs}")
    app_dir = ROOT / app["dir"]
    ztmetro_dir = ROOT / "ztmetro"
    build_root = rootfs / "tmp" / "ztos-app-build"
    if build_root.exists():
        shutil.rmtree(build_root, ignore_errors=True)

    app_rel = Path(app["dir"])
    opt_targets = " ".join(shlex.quote(o) for o in app.get("optional_binaries", []))
    opt_cmd = ""
    if opt_targets:
        opt_cmd = f"for t in {opt_targets}; do make -C /tmp/ztos-app-build/{app_rel} \"$t\" || true; done; "

    script = (
        f"set -eu\n"
        f"mkdir -p {shlex.quote(str(rootfs / 'tmp'))}\n"
        f"mount --bind {shlex.quote(str(rootfs))} {shlex.quote(str(rootfs))}\n"
        f"mount --rbind /dev {shlex.quote(str(rootfs / 'dev'))}\n"
        f"mount -t proc proc {shlex.quote(str(rootfs / 'proc'))}\n"
        f"mount -t tmpfs tmpfs {shlex.quote(str(rootfs / 'tmp'))}\n"
        f"mkdir -p {shlex.quote(str(rootfs / 'tmp/ztos-app-build/apps'))}\n"
        f"cp -a --no-preserve=ownership {shlex.quote(str(ztmetro_dir))} {shlex.quote(str(rootfs / 'tmp/ztos-app-build/ztmetro'))}\n"
        f"rm -rf {shlex.quote(str(rootfs / 'tmp/ztos-app-build/ztmetro/ref'))}\n"
        f"cp -a --no-preserve=ownership {shlex.quote(str(app_dir))} {shlex.quote(str(rootfs / 'tmp/ztos-app-build' / app_rel))}\n"
        f"chroot {shlex.quote(str(rootfs))} /usr/bin/env -i PATH=/usr/local/sbin:/usr/local/bin:/usr/bin HOME=/root LANG=C.UTF-8 "
        f"sh -c 'cd /tmp/ztos-app-build/{app_rel} && make clean >/dev/null 2>&1 || true; make -j\"$(nproc)\" all; {opt_cmd}'\n"
    )
    # Extract built binaries before tmpfs unmounts
    out_bins = [*app.get("binaries", []), *app.get("optional_binaries", [])]
    copy_lines = []
    for b in out_bins:
        src = rootfs / "tmp" / "ztos-app-build" / app_rel / b
        dst = app_dir / b
        copy_lines.append(f"if [ -f {shlex.quote(str(src))} ]; then cp -f {shlex.quote(str(src))} {shlex.quote(str(dst))}; fi")
    full_script = script + "\n".join(copy_lines) + "\n"

    unshare_cmd = ["unshare", "--mount", "--fork", "--pid"] if os.geteuid() == 0 else [
        "unshare", "--map-auto", "--map-root-user", "--mount", "--fork", "--pid"
    ]
    subprocess.run([*unshare_cmd, "sh", "-c", full_script], check=True)


def _phone_payload_filter(ti: tarfile.TarInfo) -> tarfile.TarInfo | None:
    name = ti.name
    if any(part in ("__pycache__", ".git", "dist", "build", "ref") for part in Path(name).parts):
        return None
    if name.endswith((".o", ".png")):
        return None
    return ti


def build_phone_payload(app_dir: Path, app_name: str) -> bytes:
    buf = io.BytesIO()
    ztmetro = ROOT / "ztmetro"
    with tarfile.open(fileobj=buf, mode="w:gz") as tf:
        for rel in ("Makefile", "VERSION", "core", "retro", "browser"):
            src = ztmetro / rel
            if src.exists():
                tf.add(src, arcname=f"ztmetro/{rel}", filter=_phone_payload_filter)
        tf.add(app_dir, arcname=f"apps/{app_name}", filter=_phone_payload_filter)
    return buf.getvalue()


def _ssh_run(user: str, pw: str, host: str, remote_cmd: str, **kwargs) -> subprocess.CompletedProcess:
    askpass = SDK_DIR / "bin" / "ztos-askpass"
    if not askpass.is_file():
        raise PackError(f"missing {askpass}")
    env = dict(os.environ)
    env["ZTOS_PASSWORD"] = pw
    env["SSH_ASKPASS"] = str(askpass)
    env["SSH_ASKPASS_REQUIRE"] = "force"
    env.setdefault("DISPLAY", ":0")
    cmd = [
        "ssh",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "LogLevel=ERROR",
        "-o", "ConnectTimeout=10",
        "-o", "NumberOfPasswordPrompts=1",
        f"{user}@{host}",
        remote_cmd,
    ]
    return subprocess.run(cmd, env=env, start_new_session=True, check=True, **kwargs)


def build_make_phone(app: dict, arch: str) -> None:
    user = os.environ.get("ZT_USER", "ztos")
    pw = os.environ.get("ZT_PW", "ztos")
    phone = os.environ.get("PHONE", "172.16.42.1")

    app_dir = ROOT / app["dir"]
    app_name = app_dir.name
    remote_root = "~/ztos-app-build"
    payload = build_phone_payload(app_dir, app_name)

    opt_targets = " ".join(shlex.quote(o) for o in app.get("optional_binaries", []))
    opt_cmd = f"for t in {opt_targets}; do make \"$t\" || true; done; " if opt_targets else ""
    bins = " ".join(shlex.quote(b) for b in [*app.get("binaries", []), *app.get("optional_binaries", [])])

    print(f"  uploading sources ({len(payload) // 1024} KB) & building on {user}@{phone}...", flush=True)
    build_cmd = (
        f"set -e; rm -rf {remote_root}; mkdir -p {remote_root}; "
        f"tar -xz -C {remote_root}; "
        f"cd {remote_root}/apps/{shlex.quote(app_name)}; "
        f"make clean >/dev/null 2>&1 || true; make -j\"$(nproc)\" all; {opt_cmd}"
    )
    _ssh_run(user, pw, phone, build_cmd, input=payload)

    print(f"  fetching built binaries from {user}@{phone}...", flush=True)
    fetch_cmd = (
        f"set -e; cd {remote_root}/apps/{shlex.quote(app_name)}; "
        f"files=''; for b in {bins}; do [ -f \"$b\" ] && files=\"$files $b\"; done; "
        f"tar -czf - $files; rm -rf {remote_root}"
    )
    proc = _ssh_run(user, pw, phone, fetch_cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE)
    with tarfile.open(fileobj=io.BytesIO(proc.stdout), mode="r:gz") as tf:
        for m in tf.getmembers():
            if m.isreg() and "/" not in m.name and ".." not in m.name:
                data = tf.extractfile(m).read()
                (app_dir / m.name).write_bytes(data)


def package_app(app: dict, arch: str, out_dir: Path, url_base: str, mode: str, rootfs: Path) -> tuple[dict, Path]:
    app_id = app["id"]
    app_dir = ROOT / app["dir"]
    version = app["version"]
    staged_cleanup: list[Path] = []

    if app["type"] == "sdk":
        if mode == "prebuilt":
            cand = app_dir / "dist" / app["desktop_id"]
            if not cand.is_file():
                raise PackError(f"missing prebuilt SDK binary: {cand}")
            check_elf_arch(cand, arch)
            exec_dest = app_dir / app["exec"]
            if cand.resolve() != exec_dest.resolve():
                shutil.copy2(cand, exec_dest)
                staged_cleanup.append(exec_dest)
        else:
            built = build_sdk_app(app, arch)
            staged_cleanup.append(built)
    elif app["type"] == "make":
        resolved = resolve_build_mode(mode, arch, rootfs)
        if resolved == "native":
            build_make_native(app, arch)
        elif resolved == "chroot":
            build_make_chroot(app, arch, rootfs)
        elif resolved == "phone":
            build_make_phone(app, arch)
        elif resolved == "prebuilt":
            pass
        else:
            raise PackError(f"unknown build mode: {resolved}")
    else:
        raise PackError(f"unknown app build type: {app['type']}")

    try:
        file_list: list[tuple[str, Path, int]] = []
        for b in app.get("binaries", []):
            p = app_dir / b
            if not p.is_file():
                raise PackError(f"missing binary for {app_id}: {p}")
            check_elf_arch(p, arch)
            file_list.append((b, p, 0o755))

        present_optional: list[str] = []
        for b in app.get("optional_binaries", []):
            p = app_dir / b
            if p.is_file():
                try:
                    check_elf_arch(p, arch)
                    file_list.append((b, p, 0o755))
                    present_optional.append(b)
                except PackError:
                    pass

        for svc in app.get("services", []):
            sf = app_dir / svc["file"]
            if not sf.is_file():
                raise PackError(f"missing service file for {app_id}: {sf}")
            file_list.append((svc["file"], sf, 0o644))

        icon_path = app_dir / app["icon"]
        if not icon_path.is_file():
            raise PackError(f"missing icon for {app_id}: {icon_path}")
        icon_b64 = base64.b64encode(icon_path.read_bytes()).decode("ascii")

        bundle_meta = {
            "schema": 1,
            "id": app_id,
            "desktop_id": app["desktop_id"],
            "name": app["name"],
            "version": version,
            "summary": app["summary"],
            "author": app["author"],
            "licence": app["licence"],
            "source": app["source"],
            "permissions": app.get("permissions", []),
            "arch": arch,
            "exec": app["exec"],
            "wm_class": app.get("wm_class", app["desktop_id"]),
            "categories": app.get("categories", "Utility;"),
            "binaries": app.get("binaries", []),
            "optional_binaries": present_optional,
            "services": app.get("services", []),
            "data_dirs": app.get("data_dirs", []),
        }

        out_dir.mkdir(parents=True, exist_ok=True)
        tar_name = f"ztos-app-{app_id}-{version}-{arch}.tar.gz"
        tar_path = out_dir / tar_name
        tmp_tar = out_dir / f".{tar_name}.tmp"

        with tarfile.open(tmp_tar, "w:gz") as tf:
            def add_bytes(arcname: str, payload: bytes, perm: int) -> None:
                ti = tarfile.TarInfo(arcname)
                ti.size = len(payload)
                ti.mode = perm
                ti.mtime = 0
                ti.uid = 0
                ti.gid = 0
                ti.uname = "root"
                ti.gname = "root"
                tf.addfile(ti, io.BytesIO(payload))

            add_bytes("bundle.json", (json.dumps(bundle_meta, indent=2) + "\n").encode("utf-8"), 0o644)
            add_bytes("icon.svg", icon_path.read_bytes(), 0o644)
            for name, src, perm in file_list:
                add_bytes(f"files/{name}", src.read_bytes(), perm)

        os.replace(tmp_tar, tar_path)
    finally:
        for p in staged_cleanup:
            p.unlink(missing_ok=True)

    digest = sha256_file(tar_path)
    size = tar_path.stat().st_size
    manifest_entry = {
        "id": app_id,
        "desktop_id": app["desktop_id"],
        "name": app["name"],
        "version": version,
        "summary": app["summary"],
        "author": app["author"],
        "licence": app["licence"],
        "source": app["source"],
        "permissions": app.get("permissions", []),
        "icon_b64": icon_b64,
        "arches": {
            arch: {
                "filename": tar_name,
                "url": f"{url_base.rstrip('/')}/{tar_name}",
                "sha256": digest,
                "size": size,
            }
        },
    }
    return manifest_entry, tar_path


def merge_manifest(out_dir: Path, new_entries: list[dict], repo: str, tag: str) -> Path:
    manifest_path = out_dir / "manifest.json"
    existing_apps: dict[str, dict] = {}
    if manifest_path.is_file():
        try:
            old = json.loads(manifest_path.read_text(encoding="utf-8"))
            for item in old.get("apps", []):
                if isinstance(item, dict) and isinstance(item.get("id"), str):
                    existing_apps[item["id"]] = item
        except Exception:
            pass

    for entry in new_entries:
        app_id = entry["id"]
        prev = existing_apps.get(app_id)
        if prev and prev.get("version") == entry["version"]:
            arches = dict(prev.get("arches") or {})
            arches.update(entry["arches"])
            merged = dict(entry)
            merged["arches"] = arches
            existing_apps[app_id] = merged
        else:
            existing_apps[app_id] = entry

    order = [a["id"] for a in load_catalog()]
    ordered_apps = sorted(
        existing_apps.values(),
        key=lambda a: (order.index(a["id"]) if a["id"] in order else 999, a["id"]),
    )
    manifest = {
        "schema": 1,
        "repo": repo,
        "tag": tag,
        "apps": ordered_apps,
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest_path


def write_sha256sums(out_dir: Path) -> Path:
    lines = []
    for p in sorted(out_dir.glob("*.tar.gz")):
        lines.append(f"{sha256_file(p)}  {p.name}")
    sums_path = out_dir / "SHA256SUMS"
    sums_path.write_text("\n".join(lines) + ("\n" if lines else ""), encoding="utf-8")
    return sums_path


def cmd_build(args: argparse.Namespace) -> int:
    arch = normalize_arch(args.arch)
    catalog = load_catalog()
    wanted = [x.strip() for x in args.apps.split(",") if x.strip()] if args.apps else [a["id"] for a in catalog]
    by_id = {a["id"]: a for a in catalog}
    for w in wanted:
        if w not in by_id:
            raise PackError(f"unknown app id in --apps: {w}")

    out_dir = Path(args.out).resolve()
    url_base = args.url_base or f"https://github.com/{args.repo}/releases/download/{args.tag}"
    rootfs = Path(args.rootfs).resolve()

    entries: list[dict] = []
    for app_id in wanted:
        print(f"packaging {app_id} ({arch}, mode={args.mode})...", flush=True)
        entry, tar_path = package_app(by_id[app_id], arch, out_dir, url_base, args.mode, rootfs)
        entries.append(entry)
        info = entry["arches"][arch]
        print(f"  -> {tar_path.name} ({info['size']} bytes, sha256={info['sha256'][:12]}...)")

    manifest_path = merge_manifest(out_dir, entries, args.repo, args.tag)
    sums_path = write_sha256sums(out_dir)
    print(f"wrote {manifest_path}")
    print(f"wrote {sums_path}")
    return 0


def cmd_publish(args: argparse.Namespace) -> int:
    out_dir = Path(args.dir).resolve()
    manifest_path = out_dir / "manifest.json"
    sums_path = out_dir / "SHA256SUMS"
    if not manifest_path.is_file():
        raise PackError(f"missing {manifest_path}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema") != 1 or not isinstance(manifest.get("apps"), list):
        raise PackError("invalid manifest.json")

    assets: list[Path] = [manifest_path]
    if sums_path.is_file():
        assets.append(sums_path)

    seen_files: set[Path] = set()
    for app in manifest["apps"]:
        arches = app.get("arches") or {}
        for arch, info in arches.items():
            fname = info.get("filename")
            if not fname:
                continue
            fpath = out_dir / fname
            if not fpath.is_file():
                raise PackError(f"manifest references missing archive: {fpath}")
            actual = sha256_file(fpath)
            if actual != info.get("sha256"):
                raise PackError(f"sha256 mismatch for {fname} ({actual} != {info.get('sha256')})")
            if fpath not in seen_files:
                seen_files.add(fpath)
                assets.append(fpath)

    if args.dry_run:
        print(f"dry-run: verified {len(assets)} asset(s) for {args.repo}@{args.tag}:")
        for a in assets:
            print(f"  {a.name}")
        return 0

    if shutil.which("gh") is None:
        raise PackError("gh CLI is not installed")

    view = subprocess.run(
        ["gh", "release", "view", args.tag, "--repo", args.repo],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    if view.returncode != 0:
        subprocess.run(
            [
                "gh", "release", "create", args.tag,
                "--repo", args.repo,
                "--title", args.title,
                "--notes", "Downloadable on-demand ztOS applications.",
            ],
            check=True,
        )

    subprocess.run(
        ["gh", "release", "upload", args.tag, *[str(a) for a in assets], "--clobber", "--repo", args.repo],
        check=True,
    )
    print(f"published {len(assets)} asset(s) to {args.repo} release {args.tag}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build and publish ztOS on-demand app packages.")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_build = sub.add_parser("build", help="Build app tarballs and manifest.json")
    p_build.add_argument("--apps", default="", help="Comma-separated app ids (default: all)")
    p_build.add_argument("--arch", default="aarch64", choices=["aarch64", "x86_64"], help="Target architecture")
    p_build.add_argument("--out", default=str(ROOT / "out" / "apps"), help="Output directory")
    p_build.add_argument("--repo", default=DEFAULT_REPO, help="GitHub repo (owner/name)")
    p_build.add_argument("--tag", default=DEFAULT_TAG, help="GitHub release tag")
    p_build.add_argument("--mode", default="auto", choices=["auto", "native", "chroot", "phone", "prebuilt"],
                         help="How to build native C apps")
    p_build.add_argument("--rootfs", default=str(ROOT / "build" / "ztos" / "dreamlte" / "root"),
                         help="Rootfs path for --mode chroot")
    p_build.add_argument("--url-base", default="", help="Override download URL base in manifest.json")

    p_pub = sub.add_parser("publish", help="Upload built bundles and manifest.json to GitHub Releases")
    p_pub.add_argument("--dir", default=str(ROOT / "out" / "apps"), help="Directory with manifest.json and tarballs")
    p_pub.add_argument("--repo", default=DEFAULT_REPO, help="GitHub repo (owner/name)")
    p_pub.add_argument("--tag", default=DEFAULT_TAG, help="GitHub release tag")
    p_pub.add_argument("--title", default="ztOS On-Demand Apps", help="Release title if creating release")
    p_pub.add_argument("--dry-run", action="store_true", help="Verify assets without uploading")

    args = parser.parse_args(argv)
    try:
        if args.cmd == "build":
            return cmd_build(args)
        if args.cmd == "publish":
            return cmd_publish(args)
        return 2
    except (PackError, subprocess.CalledProcessError) as e:
        print(f"package-apps: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
