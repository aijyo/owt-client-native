#!/usr/bin/env python3
# Copyright (C) <2018> Intel Corporation
# SPDX-License-Identifier: Apache-2.0
"""Apply the dependency patches required by the embedded WebRTC layout."""

import argparse
from pathlib import Path
import subprocess
import sys

from gen_deps_from_webrtc import pinned_revision


ROOT = Path(__file__).resolve().parents[1]
PATCH_DIR = ROOT / "talk/owt/patches/m151"


def apply_patches(check_only, before_sync):
    repo = ROOT / "third_party/webrtc"
    if not (repo / ".git").exists():
        if before_sync:
            return
        sys.exit("Missing third_party/webrtc checkout. Run gclient sync first.")
    git = ["git", "-C", str(repo)]
    head = subprocess.run(git + ["rev-parse", "--verify", "HEAD"], capture_output=True, text=True)
    if head.returncode:
        if before_sync and subprocess.run(git + ["symbolic-ref", "-q", "HEAD"],
                                          capture_output=True).returncode == 0:
            return  # An interrupted first fetch can leave an unborn branch.
        sys.exit(head.stderr.strip())
    if before_sync:
        # A clean older checkout may predate every patch in this SDK.
        diff = subprocess.run(git + ["diff", "--quiet", "HEAD", "--"])
        if diff.returncode == 0:
            return
        if diff.returncode != 1:
            diff.check_returncode()
    else:
        expected = pinned_revision()
        if head.stdout.strip() != expected:
            sys.exit(f"WebRTC revision {head.stdout.strip()} differs from the expected {expected}")

    git_apply = git + ["apply", "--whitespace=nowarn"]
    pending = []
    for name in ("webrtc-gn.patch", "webrtc-landmines.patch", "webrtc-gn-logs.patch",
                 "webrtc-encoded-audio-input.patch", "webrtc-custom-audio-fmtp.patch",
                 "webrtc-audio-processing-hooks.patch", "webrtc-track-pcm.patch"):
        patch = str(PATCH_DIR / name)
        reverse = subprocess.run(git_apply + ["--reverse", "--check", patch],
                                 capture_output=True)
        if reverse.returncode == 0:
            if before_sync:
                # Reverse only unstaged hunks. An equivalent change already in
                # the index belongs to the checkout or to its user.
                in_index = subprocess.run(git_apply + ["--cached", "--reverse", "--check", patch],
                                          capture_output=True)
                if in_index.returncode == 0:
                    continue
                baseline = subprocess.run(git_apply + ["--cached", "--check", patch],
                                          capture_output=True, text=True)
                if baseline.returncode:
                    sys.exit(f"Index conflicts with {name}; dependency files were left intact.")
                pending.append(patch)
            continue
        forward = subprocess.run(git_apply + ["--check", patch],
                                 capture_output=True, text=True)
        if forward.returncode:
            sys.exit(f"Cannot apply {name} to {repo}:\n{forward.stderr.strip()}")
        if not before_sync:
            pending.append(patch)
    if before_sync:
        if pending:
            subprocess.run(git_apply + ["--reverse", *reversed(pending)], check=True)
            print("Removed OWT dependency patches before sync.")
        return
    if pending and check_only:
        sys.exit("Missing dependency patches: " + ", ".join(Path(p).name for p in pending))
    if pending:
        subprocess.run(git_apply + pending, check=True)
    print("WebRTC dependency patches are in place.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="verify without modifying dependencies")
    mode.add_argument("--before-sync", action="store_true",
                      help="remove matching OWT working-tree patches before gclient sync")
    args = parser.parse_args()
    apply_patches(args.check, args.before_sync)
