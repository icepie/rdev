#!/usr/bin/env python3
"""Download, verify, and atomically deploy a GitHub Release of rdev-server.

Designed for direct systemd hosts (e.g. /opt/mingshu/rdev + /usr/local/bin/rdev-server).
Preserves backups and rolls back automatically if health checks fail.

Usage:
  python3 scripts/deploy/deploy-rdev.py v0.2.199
  python3 scripts/deploy/deploy-rdev.py v0.2.199 --data-dir /opt/mingshu/rdev --binary /usr/local/bin/rdev-server --service rdev.service
  python3 scripts/deploy/deploy-rdev.py v0.2.199 --sync-all-assets
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request


DEFAULT_REPO = "icepie/rdev"


def run(*args: str, check: bool = True) -> str:
    result = subprocess.run(args, capture_output=True, text=True)
    if check and result.returncode != 0:
        raise RuntimeError(f"{' '.join(args)} failed ({result.returncode}): {result.stderr.strip()[:400]}")
    return result.stdout.strip()


def fetch_json(url: str, token: str | None = None) -> dict:
    headers = {"Accept": "application/vnd.github+json", "User-Agent": "rdev-deploy/1"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.load(resp)


def download_file(url: str, dest: pathlib.Path, token: str | None = None) -> None:
    headers = {"User-Agent": "rdev-deploy/1"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, headers=headers)
    tmp = dest.with_suffix(dest.suffix + ".part")
    with urllib.request.urlopen(req, timeout=180) as resp, tmp.open("wb") as out:
        shutil.copyfileobj(resp, out)
    os.replace(tmp, dest)


def read_env_token(env_file: pathlib.Path) -> str:
    if not env_file.is_file():
        return ""
    for line in env_file.read_text().splitlines():
        line = line.strip()
        if line.startswith("RDEV_ADMIN_TOKEN="):
            return line.split("=", 1)[1].strip().strip('"').strip("'")
    return ""


def wait_for_health(http_url: str, admin_token: str, expected_version: str, binary: pathlib.Path, service: str, user_systemd: bool) -> dict:
    headers = {"X-RDev-Token": admin_token} if admin_token else {}
    last_error: Exception | None = None
    for _ in range(30):
        try:
            for endpoint in ("healthz", "readyz"):
                req = urllib.request.Request(f"{http_url.rstrip('/')}/{endpoint}", headers=headers)
                with urllib.request.urlopen(req, timeout=5) as resp:
                    if resp.status != 200:
                        raise RuntimeError(f"/{endpoint} returned HTTP {resp.status}")
            req = urllib.request.Request(f"{http_url.rstrip('/')}/api/health", headers=headers)
            with urllib.request.urlopen(req, timeout=5) as resp:
                health = json.load(resp)
            if health.get("status") != "ok":
                raise RuntimeError(f"unhealthy status: {health}")
            reported = run(str(binary), "--version")
            if reported != expected_version:
                raise RuntimeError(f"binary reports {reported!r}, expected {expected_version!r}")
            sc = ["systemctl", "--user"] if user_systemd else ["systemctl"]
            if run(*sc, "is-active", service) != "active":
                raise RuntimeError(f"{service} is not active")
            return health
        except Exception as exc:  # noqa: BLE001
            last_error = exc
            time.sleep(1)
    raise RuntimeError(f"health verification timed out: {last_error}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Atomic GitHub Release deployer for rdev-server")
    parser.add_argument("version", help="Release tag to deploy, e.g. v0.2.199")
    parser.add_argument("--repo", default=DEFAULT_REPO, help=f"GitHub repo (default: {DEFAULT_REPO})")
    parser.add_argument("--data-dir", default="/opt/mingshu/rdev", help="rdev data directory")
    parser.add_argument("--binary", default="/usr/local/bin/rdev-server", help="rdev-server binary path")
    parser.add_argument("--service", default="rdev.service", help="systemd unit name")
    parser.add_argument("--user-systemd", action="store_true", help="Use systemctl --user instead of system systemd")
    parser.add_argument("--http-url", default="http://127.0.0.1:8480", help="Local HTTP URL for health checks")
    parser.add_argument("--server-asset", default="rdev-server-linux-amd64", help="Server asset name in release")
    parser.add_argument("--sync-all-assets", action="store_true", help="Download all client/server release assets into <data-dir>/releases/<version>")
    parser.add_argument("--stage-dir", default="", help="Use an existing pre-staged directory instead of downloading from GitHub")
    args = parser.parse_args()

    version = args.version
    data_dir = pathlib.Path(args.data_dir)
    releases_dir = data_dir / "releases"
    backups_dir = data_dir / "backups"
    binary = pathlib.Path(args.binary)
    sc = ["systemctl", "--user"] if args.user_systemd else ["systemctl"]
    gh_token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")

    releases_dir.mkdir(parents=True, exist_ok=True)
    backups_dir.mkdir(parents=True, mode=0o700, exist_ok=True)

    stage = pathlib.Path(args.stage_dir) if args.stage_dir else releases_dir / f".deploy-{version}"
    if not args.stage_dir:
        if stage.exists():
            shutil.rmtree(stage)
        stage.mkdir(parents=True, mode=0o755)
        release = fetch_json(f"https://api.github.com/repos/{args.repo}/releases/tags/{version}", gh_token)
        assets = release.get("assets", [])
        if not assets:
            raise SystemExit(f"Release {version} has no assets")
        wanted = (
            assets
            if args.sync_all_assets
            else [a for a in assets if a["name"] in {args.server_asset, f"{args.server_asset}.sig"}]
        )
        if not any(a["name"] == args.server_asset for a in wanted):
            raise SystemExit(f"Asset {args.server_asset} not found in release {version}")
        for asset in wanted:
            dest = stage / asset["name"]
            print(f"Downloading {asset['name']} ({asset.get('size', 0)} bytes)...", flush=True)
            download_file(asset["browser_download_url"], dest, gh_token)

    new_server = stage / args.server_asset
    if not new_server.is_file():
        raise SystemExit(f"Missing server binary in stage: {new_server}")
    new_server.chmod(0o755)
    reported = run(str(new_server), "--version")
    if reported != version:
        raise SystemExit(f"Staged binary reports {reported!r}, expected {version!r}")

    # Record SHA256SUMS for staged payload
    payload = sorted(p for p in stage.iterdir() if p.is_file() and p.name != "SHA256SUMS")
    sums = stage / "SHA256SUMS"
    sums.write_text("".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n" for p in payload))

    admin_token = os.environ.get("RDEV_ADMIN_TOKEN") or read_env_token(data_dir / "server.env")
    stamp = time.strftime("%Y%m%d%H%M%S")
    backup = backups_dir / f"{version}-{stamp}"
    backup.mkdir(parents=True, mode=0o700)
    if binary.is_file():
        shutil.copy2(binary, backup / "rdev-server")
    print(f"BACKUP {backup}", flush=True)

    run(*sc, "stop", args.service)
    try:
        with tarfile.open(backup / "state.tar.gz", "w:gz") as archive:
            for path in data_dir.iterdir():
                if path.name in {"backups", "deploy-backups", "releases", "release-cache"} or path.name.startswith("deploy-backup-"):
                    continue
                archive.add(path, arcname=path.name)
        candidate = binary.with_name(f"{binary.name}.{version}.{stamp}.new")
        shutil.copy2(new_server, candidate)
        candidate.chmod(0o755)
        os.replace(candidate, binary)
        run(*sc, "start", args.service)
        health = wait_for_health(args.http_url, admin_token, version, binary, args.service, args.user_systemd)
        print("DEPLOY_OK", version, json.dumps(health), flush=True)
    except BaseException:
        print("ROLLBACK", flush=True)
        prev = backup / "rdev-server"
        if prev.is_file():
            shutil.copy2(prev, binary)
            binary.chmod(0o755)
        run(*sc, "start", args.service, check=False)
        raise

    target_release = releases_dir / version
    if target_release.exists():
        shutil.rmtree(target_release)
    os.replace(stage, target_release)
    print(f"PROMOTED {target_release} ({len(payload)} files)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
