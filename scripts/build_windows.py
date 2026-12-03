#!/usr/bin/env python3
"""Fetch the pinned dependencies and build the Windows x64 OWT native SDK."""

import argparse
import ast
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
WORKSPACE = ROOT.parent
SOLUTION_URL = "https://github.com/aijyo/owt-client-native.git"


def run(args, cwd=ROOT):
    args = [str(arg) for arg in args]
    print("+", subprocess.list2cmdline(args), flush=True)
    subprocess.run(args, cwd=cwd, check=True)


def setup_visual_studio():
    import winreg

    finder = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    command = [str(finder), "-latest", "-products", "*", "-version", "[17.0,19.0)",
               "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
               "-format", "json", "-utf8"]
    instances = json.loads(subprocess.check_output(command, encoding="utf-8-sig"))
    if not instances:
        raise ValueError("Install Visual Studio 2022 with Desktop development with C++.")
    location = instances[0]["installationPath"]
    year = {"17": "2022", "18": "2026"}[instances[0]["installationVersion"].split(".")[0]]
    os.environ.update(DEPOT_TOOLS_WIN_TOOLCHAIN="0", GYP_MSVS_OVERRIDE_PATH=location)
    os.environ[f"vs{year}_install"] = location
    if not os.environ.get("WINDOWSSDKDIR"):
        key = r"SOFTWARE\Microsoft\Windows Kits\Installed Roots"
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key, access=winreg.KEY_READ | winreg.KEY_WOW64_32KEY) as kits:
            os.environ["WINDOWSSDKDIR"] = winreg.QueryValueEx(kits, "KitsRoot10")[0]


def configure_workspace():
    if ROOT.name.lower() != "src":
        raise ValueError("Clone this branch as <workspace>/src (see the Windows build guide).")
    config = WORKSPACE / ".gclient"
    if not config.exists():
        solution = dict(name="src", url=SOLUTION_URL, managed=False, deps_file="DEPS")
        with config.open("x", encoding="utf-8") as f:
            f.write("solutions = " + repr([solution]) + "\n")
        return
    # Leave other solutions in a user's gclient workspace untouched.
    tree = ast.parse(config.read_text(encoding="utf-8-sig"))
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "solutions"
                                                for t in node.targets):
            solutions = ast.literal_eval(node.value)
            if (len(solutions) == 1 and solutions[0].get("name") == "src"
                    and solutions[0].get("managed") is False
                    and solutions[0].get("deps_file", "DEPS") == "DEPS"):
                return
    raise ValueError(f"{config} must describe a dedicated unmanaged 'src' solution.")


def bootstrap_depot_tools(url, revision):
    depot = WORKSPACE / (".owt-depot-tools-" + revision[:12])
    if not depot.exists():
        depot.mkdir()
    if not (depot / ".git").exists():
        if any(depot.iterdir()):
            raise ValueError(f"Expected an empty bootstrap directory: {depot}")
        run(["git", "init", "--quiet", depot])
    head = subprocess.run(["git", "rev-parse", "--verify", "HEAD"], cwd=depot,
                          capture_output=True, text=True)
    if head.returncode:
        run(["git", "fetch", "--depth=1", url, revision], depot)
        run(["git", "checkout", "--detach", revision], depot)
    elif head.stdout.strip() != revision:
        raise ValueError(f"Unexpected depot_tools checkout: {depot}")
    os.environ["PATH"] = str(depot) + os.pathsep + os.environ["PATH"]
    os.environ["DEPOT_TOOLS_UPDATE"] = "0"
    run([depot / "bootstrap/win_tools.bat"], depot)
    return depot


def sync_dependencies():
    configure_workspace()
    deps = (ROOT / "DEPS").read_text(encoding="utf-8")
    pinned = re.search(r"'src/third_party/depot_tools':\s*'([^']+)@([0-9a-f]{40})'", deps)
    if not pinned:
        raise ValueError("Missing depot_tools revision in DEPS")
    depot = bootstrap_depot_tools(*pinned.groups())
    prepare = [sys.executable, str(ROOT / "scripts/prepare_dev.py")]
    # gclient checks a detached dependency for local changes even if the
    # requested revision is unchanged. Remove only this SDK's own patches.
    was_prepared = subprocess.run(prepare + ["--check"], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL).returncode == 0
    run(prepare + ["--before-sync"])
    try:
        run([depot / "gclient.bat", "sync", "--no-history"], WORKSPACE)
    except (OSError, subprocess.CalledProcessError, KeyboardInterrupt):
        if was_prepared:
            # The hook checks HEAD before writing. An interrupted download
            # can therefore be retried or the previous build reused.
            subprocess.run(prepare, check=False)
        raise


def ffmpeg_sdk(prefix, out, config):
    # Only expose FFmpeg headers to clang. A package-manager include root may
    # also contain another version of Abseil, libyuv or OpenSSL.
    prefix = prefix.resolve(strict=True)
    headers = []
    for name in ("libavcodec", "libavutil", "libavformat", "libswresample", "libswscale"):
        headers.extend(sorted((prefix / "include" / name).rglob("*.h")))
    lib_dir = prefix / "lib"
    if config == "debug" and (prefix / "debug/lib").is_dir():
        lib_dir = prefix / "debug/lib"
    inputs = [(path, path.relative_to(prefix)) for path in headers]
    libraries = ["avcodec.lib", "avutil.lib"]
    # A static FFmpeg with libvpx enabled also references these archives.
    libraries.extend(name for name in ("swresample.lib", "vpx.lib") if (lib_dir / name).is_file())
    inputs.extend((lib_dir / name, Path("lib") / name) for name in libraries)
    for name in ("libavcodec/avcodec.h", "libavutil/avutil.h"):
        if not (prefix / "include" / name).is_file():
            raise ValueError(f"Missing FFmpeg header: {name}")
    digest = hashlib.sha256()
    for path, relative in inputs:
        digest.update(relative.as_posix().encode() + b"\0")
        with path.open("rb") as handle:
            for data in iter(lambda: handle.read(1024 * 1024), b""):
                digest.update(data)
    dest = out / ("ffmpeg-" + digest.hexdigest()[:16])
    # Publish each file separately. Windows indexers and antivirus can hold
    # handles to children and prevent renaming an entire populated directory.
    for path, relative in inputs:
        copy = dest / relative
        if copy.is_file():
            continue
        copy.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=copy.parent, delete=False) as staging:
            temporary = Path(staging.name)
        try:
            shutil.copyfile(path, temporary)
            try:
                temporary.replace(copy)
            except PermissionError:
                if not copy.is_file():
                    raise
        finally:
            temporary.unlink(missing_ok=True)
    return dest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", choices=["release", "debug"], default="release")
    parser.add_argument("--jobs", type=int, default=8, help="parallel Ninja jobs (default: 8)")
    parser.add_argument("--skip-sync", action="store_true", help="reuse a prepared dependency tree")
    parser.add_argument("--tests", action="store_true", help="build and run the SDK unit tests")
    parser.add_argument("--ide", action="store_true", help="also generate a Visual Studio solution")
    parser.add_argument("--generate-only", action="store_true", help="stop after GN generation")
    parser.add_argument("--ffmpeg-root", type=Path, metavar="PREFIX",
                        help="enable the optional H.265 decoder using a Windows x64 FFmpeg prefix")
    args = parser.parse_args()
    if os.name != "nt" or args.jobs < 1:
        parser.error("Windows and a positive --jobs value are required")
    setup_visual_studio()
    if not args.skip_sync:
        sync_dependencies()
    run([sys.executable, ROOT / "scripts/prepare_dev.py"])

    profile = f"owt-{args.config}-x64" + ("-ffmpeg" if args.ffmpeg_root else "")
    out = ROOT / "out" / profile
    out.mkdir(parents=True, exist_ok=True)
    gn_args = dict(target_cpu="x64", is_debug=args.config == "debug", is_clang=True,
                   use_lld=True, use_custom_libcxx=False, rtc_include_tests=False,
                   rtc_build_examples=False, rtc_build_tools=False, rtc_enable_protobuf=False,
                   owt_include_tests=args.tests, treat_warnings_as_errors=False)
    if args.ffmpeg_root:
        gn_args.update(owt_ffmpeg_root=ffmpeg_sdk(args.ffmpeg_root, out, args.config).as_posix(),
                       rtc_use_h265=True)
    if not (ROOT / "third_party/owt_socketio/src/sio_client.h").is_file():
        raise ValueError("Missing Socket.IO headers; run the build without --skip-sync.")
    # args.gn avoids cmd.exe quoting and GN's command-line argument length limit.
    settings = "".join(f"{key} = " + json.dumps(value, ensure_ascii=False).replace("$", "\\$") + "\n"
                       for key, value in gn_args.items())
    args_file = out / "args.gn"
    if not args_file.exists() or args_file.read_text(encoding="utf-8") != settings:
        args_file.write_text(settings, encoding="utf-8")
    gn = ROOT / "buildtools/win/gn.exe"
    ninja = ROOT / "third_party/ninja/ninja.exe"
    command = [gn, "gen", out, "--fail-on-unused-args", "--script-executable=" + sys.executable]
    if args.ide:
        command.extend(["--ide=vs2022", "--sln=owt"])
    run(command)
    if args.generate_only:
        return
    targets = ["talk/owt:owt"]
    if args.tests:
        targets.append("talk/owt:owt_unittests")
    run([ninja, "-C", out, "-j", args.jobs, *targets])
    archive = out / "obj/talk/owt/owt.lib"
    with archive.open("rb") as f:
        if f.read(8) != b"!<arch>\n":
            raise ValueError(f"Expected a standalone static library: {archive}")
    if args.tests:
        run([out / "owt_unittests.exe"], out)
    print(f"OWT SDK: {archive}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Build failed: {error}")
