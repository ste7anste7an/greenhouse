#!/usr/bin/env python3
"""Publish two OTA releases per Greenhouse gateway to the VPS."""

import argparse
import hashlib
import html
import json
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


DEFAULT_HOST = "stefan@pt.ste7an.nl"
DEFAULT_ROOT = "/home/stefan/projects/esp32/firmware_microblocks_lvgl/greenhouse"
VERSION = re.compile(r"v\d+(?:\.\d+)*")
TARGETS = {
    # Board, catalog directory, file prefix, displayed version prefix, OTA slot size.
    "ttgo-lora-gateway-ota": (".", "", "", 0x140000),
    "ttgo-lora-relay-ota": ("relay", "relay-", "relay ", 0x1F0000),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def version_key(version):
    require(VERSION.fullmatch(version), f"Invalid version {version!r}. Use a value such as v1.19.")
    return tuple(map(int, version[1:].split(".")))


def image_entry(path, target, version):
    _, file_prefix, label_prefix, capacity = TARGETS[target]
    version_key(version)
    label = label_prefix + version
    image = path.read_bytes()
    require(0 < len(image) <= capacity and image[0] == 0xE9,
            f"{path}: invalid ESP32 app image or larger than the OTA slot")
    marker = target.encode() + b"\0"
    require(marker in image, f"{path}: expected a {target} firmware image")
    require(label.encode() + b"\0" in image, f"{path}: expected firmware version {label}")
    return {
        "version": label,
        "file": file_prefix + version + ".bin",
        "sha256": hashlib.sha256(image).hexdigest(),
        "size_bytes": len(image),
    }


def plan(root, stage, target, entries):
    subdirectory, prefix, _, _ = TARGETS[target]
    directory = root / subdirectory
    catalog = directory / "index.json"
    manifest = json.loads(catalog.read_bytes())
    require(manifest.get("schema") == 1 and manifest.get("target") == target
            and isinstance(manifest.get("releases"), list), f"Unexpected catalog: {catalog}")
    manifest["releases"] = entries
    catalog_data = (json.dumps(manifest, indent=2) + "\n").encode()
    require(len(catalog_data) <= 4096, f"Catalog exceeds the ESP32 limit: {catalog}")

    listing = directory / "index.html"
    listing_text = listing.read_text(encoding="utf-8")
    lists = [match for match in re.finditer(r"<ul(?:\s[^>]*)?>.*?</ul>", listing_text, re.S)
             if re.search(r'href=["\'][^"\']*\.bin["\']', match.group())]
    require(len(lists) == 1, f"Could not identify the firmware list in {listing}")
    current = lists[0]
    links = []
    for entry in entries:
        label = html.escape(entry["version"])
        size = f' · {entry["size_bytes"]:,} bytes' if subdirectory == "." else ""
        links.append(f'<li><a href="{entry["file"]}">{label}</a>{size}</li>')
    replacement = current.group().split(">", 1)[0] + ">\n" + "\n".join(links) + "\n</ul>"
    listing_data = (listing_text[:current.start()] + replacement + listing_text[current.end():]).encode()

    filenames = {entry["file"] for entry in entries}
    pattern = re.compile(re.escape(prefix) + VERSION.pattern + r"\.bin")
    obsolete = sorted(path for path in directory.glob("*.bin")
                      if path.name not in filenames and pattern.fullmatch(path.name))
    unrecognized = {path.name for path in directory.glob("*.bin")} - filenames - {p.name for p in obsolete}
    require(not unrecognized, f"Unexpected firmware filenames in {directory}: {', '.join(sorted(unrecognized))}")

    blobs = [(directory / name, (stage / name).read_bytes(), 0o644) for name in sorted(filenames)]
    blobs.extend(((listing, listing_data, listing.stat().st_mode & 0o777),
                  (catalog, catalog_data, catalog.stat().st_mode & 0o777)))
    return directory, filenames, blobs, obsolete


def install(root, stage, dry_run):
    # The VPS does a second validation against the metadata produced before transfer.
    import fcntl

    releases = json.loads((stage / "releases.json").read_bytes())
    require(set(releases) == set(TARGETS), "Both gateway targets are required")
    for target, entries in releases.items():
        require(len(entries) == 2, f"{target}: supply exactly two versions")
        _, prefix, label, _ = TARGETS[target]
        versions = [entry["version"].removeprefix(label) for entry in entries]
        require(version_key(versions[0]) > version_key(versions[1]), f"{target}: versions must be distinct")
        for version, entry in zip(versions, entries):
            source = stage / (prefix + version + ".bin")
            require(image_entry(source, target, version) == entry, f"Checksum or metadata mismatch: {source}")

    with (Path.home() / ".greenhouse-firmware-publish.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        plans = [plan(root, stage, target, entries) for target, entries in releases.items()]
        for directory, filenames, _, obsolete in plans:
            print(f"{directory}: keep {', '.join(sorted(filenames))}")
            print(f"  Remove {', '.join(path.name for path in obsolete) or 'nothing'}")
        if dry_run:
            return

        staged = []
        order = {".bin": 0, ".html": 1, ".json": 2}
        blobs = [blob for _, _, files, _ in plans for blob in files]
        try:
            for path, data, mode in sorted(blobs, key=lambda blob: order[blob[0].suffix]):
                if path.is_file() and path.read_bytes() == data:
                    continue
                with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".ota-publish-", delete=False) as handle:
                    pending = Path(handle.name)
                    staged.append((pending, path))
                    handle.write(data)
                pending.chmod(mode)
            for pending, path in staged:
                pending.replace(path)

            for path, data, _ in blobs:
                require(path.read_bytes() == data, f"Published file differs from the verified upload: {path}")
            for directory, filenames, _, obsolete in plans:
                for path in obsolete:
                    path.unlink()
                require({path.name for path in directory.glob("*.bin")} == filenames,
                        f"Unexpected firmware remains in {directory}")
        finally:
            for pending, _ in staged:
                pending.unlink(missing_ok=True)
        print("Published both catalogs and verified all four firmware images.")


def upload(args, stage):
    releases = {}
    files = []
    for target, inputs in zip(TARGETS, (args.wifi, args.ble)):
        require(len(inputs) == 2, f"{target}: supply exactly two versions")
        ordered = sorted(inputs, key=lambda entry: version_key(entry[0]), reverse=True)
        require(version_key(ordered[0][0]) > version_key(ordered[1][0]), f"{target}: versions must be distinct")
        entries = []
        for version, source in ordered:
            entry = image_entry(Path(source), target, version)
            filename = stage / entry["file"]
            shutil.copyfile(source, filename)
            files.append(filename)
            entries.append(entry)
        releases[target] = entries

    metadata = stage / "releases.json"
    metadata.write_text(json.dumps(releases), encoding="utf-8")
    publisher = stage / "publish.py"
    shutil.copyfile(__file__, publisher)
    files.extend((metadata, publisher))

    if args.control_path:
        options = ["-o", f"ControlPath={args.control_path}", "-o", "BatchMode=yes"]
    else:
        options = ["-o", f"ControlPath={stage}/control", "-o", "ControlMaster=auto", "-o", "ControlPersist=60"]
    options.extend(("-o", "StrictHostKeyChecking=yes", "-o", "ConnectTimeout=10"))
    ssh = ["ssh", *options, "--", args.host]
    remote = subprocess.check_output(
        [*ssh, "mktemp -d /tmp/greenhouse-publish.XXXXXXXX"], text=True
    ).strip()
    require(re.fullmatch(r"/tmp/greenhouse-publish\.[A-Za-z0-9]{8}", remote), "Unexpected VPS staging path")
    try:
        subprocess.run(["scp", *options, "--", *files, f"{args.host}:{remote}/"], check=True)
        command = ["python3", f"{remote}/publish.py", "--install", args.directory, remote]
        if args.dry_run:
            command.append("--dry-run")
        subprocess.run([*ssh, shlex.join(command)], check=True)
    finally:
        cleanup = ["rm", "-f", "--", *(f"{remote}/{file.name}" for file in files)]
        cleanup_command = shlex.join(cleanup) + " && " + shlex.join(["rmdir", "--", remote])
        result = subprocess.run([*ssh, cleanup_command], check=False)
        if result.returncode:
            print(f"Could not remove the temporary VPS upload directory {remote}.", file=sys.stderr)
        if not args.control_path:
            subprocess.run(["ssh", *options, "-O", "exit", "--", args.host],
                           check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wifi", action="append", nargs=2, metavar=("VERSION", "BIN"),
                        help="Wi-Fi gateway release. Supply twice.")
    parser.add_argument("--ble", action="append", nargs=2, metavar=("VERSION", "BIN"),
                        help="BLE/LoRa relay release. Supply twice.")
    parser.add_argument("--host", default=DEFAULT_HOST, help=f"SSH destination (default {DEFAULT_HOST})")
    parser.add_argument("--directory", default=DEFAULT_ROOT, help="Greenhouse firmware directory on the VPS")
    parser.add_argument("--control-path", help="Reuse an already authenticated SSH control socket")
    parser.add_argument("--dry-run", action="store_true", help="Check the files and show planned changes")
    parser.add_argument("--install", nargs=2, metavar=("DIRECTORY", "STAGE"), help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.install:
        install(*map(Path, args.install), args.dry_run)
    else:
        if not args.wifi or len(args.wifi) != 2 or not args.ble or len(args.ble) != 2:
            parser.error("Provide --wifi VERSION BIN twice and --ble VERSION BIN twice.")
        # Keep the SSH control socket within the platform's Unix socket path limit.
        with tempfile.TemporaryDirectory(prefix="gh-ota-", dir="/tmp") as directory:
            upload(args, Path(directory))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Firmware publish failed: {error}")
