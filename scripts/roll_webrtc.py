#!/usr/bin/env python3
# Copyright (C) <2021> Intel Corporation
# SPDX-License-Identifier: Apache-2.0
"""Prepare a local DEPS update to a full upstream WebRTC commit hash."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

from gen_deps_from_webrtc import (
    ROOT, WEBRTC_URL, check_manifest, generate, pinned_revision, write_manifest,
)


def manifest_for_revision(repo, revision):
    if repo.is_dir():
        result = subprocess.run(["git", "-C", str(repo), "cat-file", "-t", revision],
                                capture_output=True, text=True)
        if result.returncode == 0 and result.stdout.strip() == "commit":
            return generate(repo, revision)
    with tempfile.TemporaryDirectory(prefix="owt-webrtc-roll-") as temporary:
        subprocess.run(["git", "init", "--bare", "--quiet", temporary], check=True)
        git = ["git", "-C", temporary]
        subprocess.run(git + ["remote", "add", "origin", WEBRTC_URL], check=True)
        subprocess.run(git + ["fetch", "--no-tags", "--depth=1", "--filter=blob:none",
                              "origin", revision], check=True)
        return generate(temporary, revision)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("revision", nargs="?", help="new 40-character WebRTC commit hash")
    mode.add_argument("--check", action="store_true", help="verify DEPS against its current pin")
    parser.add_argument("--webrtc-dir", type=Path, default=ROOT / "third_party/webrtc",
                        help="local Git checkout or mirror containing the commit")
    args = parser.parse_args()
    old_revision = pinned_revision()
    revision = old_revision if args.check else args.revision.lower()
    if not re.fullmatch(r"[0-9a-f]{40}", revision):
        parser.error("revision must be a full 40-character Git hash")
    text = manifest_for_revision(args.webrtc_dir, revision)
    if args.check:
        check_manifest(text)
        return
    write_manifest(text)
    print(f"WebRTC {old_revision} -> {revision} in DEPS.")


if __name__ == "__main__":
    main()
