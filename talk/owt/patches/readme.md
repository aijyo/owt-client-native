# Dependency patches

The M151 Windows build uses `m151/webrtc-gn.patch` to embed WebRTC under
`third_party/webrtc`. It adjusts GN labels, include paths, visibility and the
JSON helper used by the OWT clients. `m151/webrtc-landmines.patch` locates the
Chromium build utilities in the enclosing source tree during `gclient sync`.
`m151/webrtc-gn-logs.patch` skips the standalone Siso log in embedded Ninja
builds and assigns the log to the default toolchain when needed.

The Windows bootstrap calls `python scripts/prepare_dev.py --before-sync`
before invoking gclient so it can update the detached dependency checkout.
The first hook in `DEPS` reapplies the patches. Use
`python scripts/prepare_dev.py --check` to verify an existing checkout. The
patches apply to the WebRTC commit pinned in `DEPS`.
The numbered patches in this directory belong to the earlier SDK build.
