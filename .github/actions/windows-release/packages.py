"""The expected Windows downloads for each signed project."""
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import zipfile

VERSION = r"([0-9]+\.[0-9]+\.[0-9]+)"
STUDIO_FFMPEG_INFO = "69c1bc79578333fed757338063340f035c984479c3e7c50414d18c6dca71b32e"
STUDIO_RUNTIME = "93845109a1a2f347b61cf0aacc21b3dc6392c0f273ac67d96b3faa04df97d9ae"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def sha256(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def exact(files, expected):
    actual = {p.name for p in files.iterdir()}
    require(actual == set(expected), f"Package file set mismatch: {sorted(actual ^ set(expected))}")


def version(files, pattern):
    found = [m[1] for p in files.iterdir() if (m := re.fullmatch(pattern, p.name))]
    require(len(found) == 1, "Expected exactly one versioned file matching " + pattern)
    return found[0]


def check_sums(files):
    sums = files / "SHA256SUMS.txt"
    if sums.exists():
        require(sums.stat().st_size < 65536, "Invalid checksum file")
        lines = sums.read_text(encoding="utf-8-sig").splitlines()
        entries = {}
        for line in lines:
            m = re.fullmatch(r"([0-9a-fA-F]{64})  ([A-Za-z0-9_.+-]+)", line)
            require(m and m[2] not in entries, "Invalid or duplicate SHA256SUMS entry")
            entries[m[2]] = m[1].lower()
        require(entries == {p.name: sha256(p) for p in files.iterdir() if p != sums}, "Checksum mismatch")


def aliases(files, prefix, v, tails):
    for tail in tails:
        src = files / f"{prefix}-{v}-{tail}"
        dest = files / f"{prefix}-{tail}"
        if not dest.exists():
            shutil.copyfile(src, dest)
        require(sha256(src) == sha256(dest), f"Different bytes for stable alias {dest.name}")


def prepare(repo, files, sha, api):
    """Return the expected release tag pattern, checks inside archives and any release hold."""
    nested = []
    hold = ""
    sums = "SHA256SUMS.txt"
    check_sums(files)
    if repo in ("desktop-studio-mixer", "game-capture", "vdocable"):
        prefix = "desktop-studio" if repo == "desktop-studio-mixer" else repo
        v = version(files, prefix + "-" + VERSION + r"-setup\.exe")
        tag = re.escape("v" + v)
        tails = ["setup.exe"]
        if repo == "desktop-studio-mixer":
            tails.append("windows-x64.zip")
            exact(files, [sums] + [f"{prefix}-{v}-{t}" for t in tails])
            # The signing workflow restores this exact runtime. Only use its companion source info.
            meta = api(repo, f"contents/native-qt/qa/prepare-hosted-package.ps1?ref={sha}")
            require(STUDIO_RUNTIME.encode() in base64.b64decode(meta["content"]),
                    "Update the FFmpeg source pin for the newly qualified runtime")
            rel = api(repo, "releases/tags/v0.10.1")
            info = next(a for a in rel["assets"] if a["name"] == "desktop-studio-0.10.1-ffmpeg-source-info.zip")
            dest = files / f"{prefix}-{v}-ffmpeg-source-info.zip"
            api(repo, f"releases/assets/{info['id']}", dest=dest)
            require(sha256(dest) == STUDIO_FFMPEG_INFO, "FFmpeg source information changed")
            tails.append("ffmpeg-source-info.zip")
            nested.append((f"{prefix}-{v}-windows-x64.zip", "desktop-studio-portable/desktop-studio.exe"))
        else:
            tails += ["win64.zip", "portable.exe"]
            nested.append((f"{prefix}-{v}-win64.zip", prefix + ".exe"))
            if repo == "game-capture":
                tails.append("ffmpeg-source-info.zip")
                exact(files, [f"{prefix}-{v}-{t}" for t in tails])
            else:
                exact(files, [f"{prefix}-{t}" for t in tails] + [f"{prefix}-{v}-{t}" for t in tails])
        aliases(files, prefix, v, tails)
        if repo != "vdocable":
            (files / sums).write_text("".join(f"{sha256(p)}  {p.name}\n" for p in sorted(files.iterdir())
                                                if p.name != sums), encoding="ascii", newline="\n")
    elif repo == "ssn_app":
        v = version(files, "socialstreamninja-setup-" + VERSION + r"\.exe")
        setup = f"socialstreamninja-setup-{v}.exe"
        portable = "socialstreamninja-portable.exe"
        nested = [(f"socialstreamninja_win_v{v}_installer.zip", setup),
                  (f"socialstreamninja_win_v{v}_portable.zip", portable)]
        expected = {setup, setup + ".sig", setup + ".blockmap", "latest.yml", portable,
                    "windows-rollout.txt", *(z for z, _ in nested)}
        source = files / "social-stream-revision.txt"
        if source.exists():
            require(re.fullmatch("[a-f0-9]{40}", source.read_text().strip()), "Invalid Social Stream revision")
            expected.add(source.name)
        else:
            hold = "No pinned Social Stream beta commit. Rebuild for numbered distribution."
        exact(files, expected)
        tag = re.escape("v" + v)
    elif repo == "electroncapture":
        v = version(files, r"elecap_win(?:11)?_v" + VERSION + r"(?:_arm64)?_installer\.zip")
        if (files / f"elecap_win_v{v}_arm64_installer.zip").exists():
            stem = f"elecap_win_v{v}_arm64"
            pair = [f"elecap-{v}-win-arm64-{part}.exe" for part in ("setup", "portable")]
        else:
            suffix = "11" if (files / f"elecap_win11_v{v}_installer.zip").exists() else ""
            stem = f"elecap_win{suffix}_v{v}"
            ending = "-win11" if suffix else ""
            pair = [f"elecap-{v}{ending}.exe", f"elecap{ending}.exe"]
        nested = [(stem + "_" + part + ".zip", name) for part, name in zip(("installer", "portable"), pair)]
        exact(files, pair + [z for z, _ in nested])
        tag = re.escape("v" + v)
    elif repo == "mobile_help_page":
        stem = "VDO.Ninja-Webcam-Windows"
        ffmpeg = version(files, r"(FFmpeg-[a-f0-9]+-source\.tar\.gz)")
        nested.append((stem + "-x64.zip", stem + "-x64-Setup.exe"))
        exact(files, [*nested[0], stem + "-source.zip", ffmpeg, sums])
        tag = r"usb-webcam-v\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?"
    elif repo == "arcane-desktop":
        v = version(files, "ArcaneDesktop-Setup-x64-" + VERSION + r"\.exe")
        engines = [version(files, rf"(Arcane-Setup-x64-{arch}-\d+\.\d+\.\d+\.exe)") for arch in ("b70", "xe-lpg")]
        exact(files, ["ArcaneDesktop.exe", f"ArcaneDesktop-Setup-x64-{v}.exe", f"Arcane-Setup-x64-{v}.exe",
                      f"Arcane-Worker-{v}.zip", sums, *engines])
        tag = re.escape("v" + v) + r"(?:-[0-9A-Za-z.-]+)?"
    elif repo == "ninja-obs-plugin":
        package = api(repo, f"contents/package.json?ref={sha}")
        v = json.loads(base64.b64decode(package["content"]))["version"]
        tag = re.escape("v" + v)
        stems = ["obs-vdoninja-windows-x64", "obs-vdoninja-windows-x64-obs32.0-32.1"]
        exact(files, [s + ext for s in stems for ext in (".zip", "-setup.exe")])
        nested = [(s + ".zip", "obs-plugins/64bit/obs-vdoninja.dll") for s in stems]
    elif repo == "Ninja-VST3-Plugin":
        v = version(files, "webrtc_vst-v" + VERSION + r"-windows-vst3\.zip")
        tag = re.escape("v" + v)
        name = f"webrtc_vst-v{v}-windows-vst3.zip"
        exact(files, [name, "webrtc_vst-windows-setup.exe"])
        nested.append((name, "webrtc_vst.vst3/Contents/x86_64-win/webrtc_vst.vst3"))
    elif repo == "chunkcast-sdk":
        v = version(files, r"chunkcast-publish-(v[0-9][0-9a-zA-Z.-]*)-windows-x64\.zip")
        tag = "go/" + re.escape(v)
        nested = [(f"chunkcast-publish-{v}-windows-{arch}.zip", "chunkcast-publish.exe")
                  for arch in ("x64", "arm64")]
        exact(files, [sums] + [z for z, _ in nested])
    elif repo == "ssn-streamdeck":
        name = "ninja.socialstream.streamdeck.streamDeckPlugin"
        exact(files, [name, sums])
        plugin = "ninja.socialstream.streamdeck.sdPlugin"
        with zipfile.ZipFile(files / name) as archive:
            v = json.loads(archive.read(plugin + "/manifest.json").decode("utf-8-sig"))["Version"]
        require(re.fullmatch(r"\d+\.\d+\.\d+\.\d+", v), "Missing four-part manifest version")
        if v.endswith(".0"):
            hold = f"Development version {v}. Use build_number in a fresh signing run."
        tag = re.escape("v" + v)
        nested = [(name, f"{plugin}/node_modules/@node-datachannel/win32-{arch}-msvc/node_datachannel.node")
                  for arch in ("x64", "arm64")]
    else:
        raise ValueError("Unsupported release repository")
    return tag, nested, hold


def validate_files(files, nested):
    """Verify top-level signatures and selected embedded binaries without launching them."""
    check_sums(files)
    signatures = files.parent / "signatures"
    signatures.mkdir()
    for path in files.glob("*.exe"):
        os.link(path, signatures / path.name)
    for i, (archive, entry) in enumerate(nested):
        leaf = Path(entry).name
        dest = signatures / f"{i}-{leaf}"
        with zipfile.ZipFile(files / archive) as z:
            items = [f for f in z.infolist() if f.filename.replace("\\", "/").casefold() == entry.casefold()]
            require(len(items) == 1 and items[0].file_size < 2 * 1024**3, f"Expected one {entry} in {archive}")
            with z.open(items[0]) as source, dest.open("xb") as out:
                shutil.copyfileobj(source, out, 1024**2)
        if (files / leaf).exists():
            require(sha256(dest) == sha256(files / leaf), f"ZIP payload differs: {leaf}")
    # Keep the runner's PowerShell 7 module path compatible with the signature cmdlet.
    shell = shutil.which("pwsh.exe") or "powershell.exe"
    subprocess.run([shell, "-NoProfile", "-NonInteractive", "-Command", r"""
        $ErrorActionPreference = 'Stop'
        $binaries = @(Get-ChildItem -LiteralPath . -File)
        if (!$binaries.Count) { throw 'Expected signed Windows files' }
        foreach ($file in $binaries) {
            $s = Get-AuthenticodeSignature -LiteralPath $file.FullName
            if ($s.Status -ne 'Valid' -or !$s.TimeStamperCertificate -or
                $s.SignerCertificate.GetNameInfo('SimpleName', $false) -cne 'Steve Seguin') {
                throw "Invalid signature or missing timestamp on $($file.Name)"
            }
            Write-Host "Verified $($file.Name)"
        }
    """], cwd=signatures, check=True, env={k: v for k, v in os.environ.items() if k != "GH_TOKEN"})
