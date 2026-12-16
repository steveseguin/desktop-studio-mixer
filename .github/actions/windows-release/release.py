"""Read the exact GitHub signing run and prepare release files without rebuilding."""
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.parse import quote
from urllib.request import Request, urlopen
import zipfile

from packages import prepare, sha256, require, validate_files

OWNER = "steveseguin"
SIGN_WORKFLOW = ".github/workflows/windows-sign.yml"
STUDIO = "desktop-studio-mixer"
SSN = "ssn_app"


def number(raw):
    require(re.fullmatch(r"[1-9][0-9]{0,18}", raw), "Expected numeric GitHub ID")
    return int(raw)


def request(repo, path, *, dest=None):
    # All API calls in the preview are reads. gh handles short-lived artifact redirects.
    cmd = ["gh", "api", f"repos/{OWNER}/{repo}/{path}"]
    if dest and path.startswith("releases/assets/"):
        cmd += ["-H", "Accept: application/octet-stream"]
    if dest:
        with dest.open("xb") as out:
            subprocess.run(cmd, stdout=out, check=True)
        return
    if path.endswith("/logs") and os.getenv("GH_TOKEN"):
        # Read potentially coloured job logs as data only. The credential is for the API
        # request alone and must never follow the redirect to the log download.
        req = Request(f"https://api.github.com/repos/{OWNER}/{repo}/{path}")
        req.add_unredirected_header("Authorization", "Bearer " + os.environ["GH_TOKEN"])
        with urlopen(req, timeout=90) as response:
            return response.read().decode("utf-8-sig", errors="replace")
    data = subprocess.check_output(cmd)
    return data.decode("utf-8-sig", errors="replace") if path.endswith("/logs") else json.loads(data)


def checked_run(repo, run_id):
    base = f"actions/runs/{run_id}"
    run = request(repo, base)
    branch = "master" if repo == "electroncapture" else "main"
    require(run["id"] == run_id and run["path"] == SIGN_WORKFLOW
            and run["repository"]["full_name"] == run["head_repository"]["full_name"] == f"{OWNER}/{repo}"
            and run["actor"]["login"] == run["triggering_actor"]["login"] == OWNER
            and run["event"] == "workflow_dispatch" and run["head_branch"] == branch
            and run["status"] == "completed" and re.fullmatch("[a-f0-9]{40}", run["head_sha"]),
            "Require a completed owner-initiated signing workflow in this repo on its release branch")
    return run, request(repo, base + "/jobs?per_page=100")["jobs"]


def provenance(repo, signing, retry):
    run, jobs = checked_run(repo, signing)
    for name in ("build", "sign"):
        require([j["conclusion"] for j in jobs if j["name"] == name] == ["success"],
                f"The original {name} job must have succeeded")
    sha = run["head_sha"]
    name = f"desktop-studio-windows-{sha}" if repo == STUDIO else "signed-windows"
    artifacts = request(repo, f"actions/runs/{signing}/artifacts?per_page=100")["artifacts"]
    hits = [a for a in artifacts if a["name"] == name]
    require(len(hits) == 1, f"Expected one {name} artifact from the original signing run")
    artifact = hits[0]
    require(not artifact["expired"] and artifact["workflow_run"]["id"] == signing
            and artifact["workflow_run"]["head_sha"] == sha
            and re.fullmatch("sha256:[a-f0-9]{64}", artifact.get("digest") or ""),
            "Missing or expired artifact, wrong commit or missing SHA-256")
    if retry:
        require(repo != STUDIO and signing != retry, "Expected a distinct verification-only retry")
        run, jobs = checked_run(repo, retry)
        for step in ("build", "sign"):
            require([j["conclusion"] for j in jobs if j["name"] == step] == ["skipped"],
                    "A retry must skip both build and signing")
    require(run["conclusion"] == "success", "Provide a successful verification run for this artifact")
    if repo != STUDIO:
        checks = [j for j in jobs if j["name"] == "verify" or j["name"].startswith("verify (")]
        expected = {"verify"}
        if repo == "chunkcast-sdk" or (repo == "ssn-streamdeck" and len(checks) > 1):
            expected = {"verify (x64)", "verify (arm64)"}
        require({j["name"] for j in checks} == expected and all(j["conclusion"] == "success" for j in checks),
                "Missing successful verification jobs")
        # Workflow dispatch inputs are not exposed in the run metadata. Bind each retry to
        # the actual downloaded artifact using its immutable ID, run ID and service digest.
        if retry:
            for job in checks:
                log = request(repo, f"actions/jobs/{job['id']}/logs")
                require(re.search(rf"(?m)\brun-id: {signing}\s*$", log)
                        and any(f"{name} (ID: {artifact['id']}," in line and artifact["digest"] in line
                                for line in log.splitlines()),
                        "Retry does not demonstrate verification of this exact signed artifact")
    return sha, artifact


def fetch(repo, artifact, root):
    packed = root / "github.zip"
    request(repo, f"actions/artifacts/{artifact['id']}/zip", dest=packed)
    require(packed.stat().st_size == artifact["size_in_bytes"] and
            "sha256:" + sha256(packed) == artifact["digest"], "GitHub artifact digest or size mismatch")
    files = root / "downloads"
    files.mkdir()
    with zipfile.ZipFile(packed) as z:
        entries = z.infolist()
        require(0 < len(entries) <= 40 and sum(i.file_size for i in entries) <= 10 * 1024**3,
                "Unexpected artifact contents")
        for entry in entries:
            # No extraction of directories, links or special paths. Never execute a package.
            require(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.+-]{0,180}", entry.filename)
                    and not entry.filename.endswith("."), "Unexpected artifact file name")
            with z.open(entry) as source, (files / entry.filename).open("xb") as dest:
                shutil.copyfileobj(source, dest, 1024**2)
    packed.unlink()
    return files


def inspect_draft(repo, plan):
    require(repo != SSN, "SSN releases belong to social_stream and are always handled separately")
    release_id = number(plan["draft_id"])
    draft = request(repo, f"releases/{release_id}")
    require(draft["id"] == release_id and draft["draft"] is True and not draft.get("immutable")
            and draft["tag_name"] == plan["tag"] and draft["target_commitish"] == plan["commit"],
            "Draft must be unpublished, mutable, and target the reviewed commit SHA and tag exactly")
    ref = "tags/" + draft["tag_name"]
    refs = request(repo, "git/matching-refs/" + ref)
    if any(r["ref"] == "refs/" + ref for r in refs):
        target = request(repo, "commits/refs/" + ref)
        require(target["sha"] == plan["commit"], "Existing tag points at another commit")
    existing = {asset["name"].casefold(): asset for asset in draft["assets"]}
    missing = []
    for name, digest in plan["files"].items():
        asset = existing.get(name.casefold())
        if not asset:
            missing.append(name)
        else:
            require(asset["name"] == name and asset["state"] == "uploaded"
                    and asset.get("digest") == "sha256:" + digest, f"Refusing to replace {name}")
    return missing


def send_file(repo, plan, path):
    # Only this endpoint can be written. No tag, release creation, PATCH, DELETE or publish call.
    conn = http.client.HTTPSConnection("uploads.github.com", timeout=300)
    url = f"/repos/{OWNER}/{repo}/releases/{number(plan['draft_id'])}/assets?name={quote(path.name)}"
    headers = {"Authorization": "Bearer " + os.environ["GH_TOKEN"], "User-Agent": "signed-windows-release",
               "Content-Type": "application/octet-stream", "Content-Length": str(path.stat().st_size)}
    try:
        with path.open("rb") as data:
            conn.request("POST", url, body=data, headers=headers)
        response = conn.getresponse()
        require(response.status == 201, f"Upload of {path.name} returned HTTP {response.status}")
        result = json.load(response)
        require(result["state"] == "uploaded" and result["name"] == path.name and
                result.get("digest") == "sha256:" + plan["files"][path.name], "Uploaded SHA-256 differs")
    finally:
        conn.close()


def attach(repo, plan, files, reviewed_digest):
    require(repo != SSN and not plan["hold"] and plan["tag"] and plan["draft_id"], "Draft upload blocked")
    require(plan_digest(plan) == reviewed_digest, "Release plan changed after review")
    for name in inspect_draft(repo, plan):
        path = files / name
        require(sha256(path) == plan["files"][name], "Local bytes changed")
        if name in inspect_draft(repo, plan):
            send_file(repo, plan, path)
    require(not inspect_draft(repo, plan), "Incomplete draft. Inspect before retrying.")


def plan_digest(plan):
    return hashlib.sha256(json.dumps(plan, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def main():
    env = os.environ
    owner, repo = env["GITHUB_REPOSITORY"].split("/")
    branch = "master" if repo == "electroncapture" else "main"
    require(owner == env["GITHUB_ACTOR"] == env["GITHUB_TRIGGERING_ACTOR"] == OWNER
            and env["GITHUB_REF"] == "refs/heads/" + branch and env["GITHUB_EVENT_NAME"] == "workflow_dispatch",
            "Only the owner may run this on the release branch")
    signing = number(env["SIGNING_RUN"])
    retry = number(env["VERIFY_RUN"]) if env.get("VERIFY_RUN") else None
    draft_id = env.get("DRAFT_ID", "")
    tag = env.get("RELEASE_TAG", "")
    mode = env["RELEASE_MODE"]
    require(mode in ("preview", "attach"), "Unknown mode")
    if draft_id:
        number(draft_id)
        require(repo != SSN and tag, "Both numeric draft ID and exact tag are required")
    require(not tag or re.fullmatch(r"(?:go/)?[A-Za-z0-9][a-zA-Z0-9.-]{0,100}", tag), "Invalid release tag")
    sha, artifact = provenance(repo, signing, retry)
    with tempfile.TemporaryDirectory(dir=env["RUNNER_TEMP"]) as temp:
        files = fetch(repo, artifact, Path(temp))
        tag_pattern, nested, hold = prepare(repo, files, sha, request)
        validate_files(files, nested)
        require(not tag or re.fullmatch(tag_pattern, tag), "Tag does not match the signed package")
        hashes = {p.name: sha256(p) for p in sorted(files.iterdir())}
        notes = {}
        if repo == SSN:
            for name in ("windows-rollout.txt", "social-stream-revision.txt"):
                if name in hashes:
                    notes[name] = hashes.pop(name)
        if draft_id:
            require(not hold, hold)
        plan = dict(source=env["GITHUB_REPOSITORY"], commit=sha, signing_run=signing, verification_run=retry or signing,
                    artifact_id=artifact["id"], artifact_digest=artifact["digest"], draft_id=draft_id,
                    tag=tag, hold=hold, files=hashes, notes_only=notes)
        if mode == "attach":
            attach(repo, plan, files, env["REVIEWED_DIGEST"])
            print("All draft files match. Draft left unpublished.")
            return
        report = Path(env["GITHUB_WORKSPACE"]) / "windows-release-plan.json"
        with report.open("x", encoding="utf-8") as out:
            json.dump(plan, out, sort_keys=True, indent=2)
        with open(env["GITHUB_OUTPUT"], "a", encoding="utf-8") as out:
            print("digest=" + plan_digest(plan), file=out)
        with open(env["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
            print(f"## Verified Windows files for {repo}\n\nSigned commit \x60{sha}\x60", file=summary)
            print(f"\nSigning run {signing}, verification {retry or signing}, artifact {artifact['id']}.", file=summary)
            if sha != env["GITHUB_SHA"]:
                print("\n**Earlier commit.** Confirm the intended source. The workflow commits differ.", file=summary)
            if hold:
                print("\n**Release held.** " + hold, file=summary)
            if repo == SSN:
                print("\nSocial Stream handoff only. Keep the rollout text in the release notes.", file=summary)
            if draft_id:
                print(f"\nReview request for draft {draft_id}, tag \x60{tag}\x60. Check the exact target before approving.", file=summary)
            else:
                print("\nRehearsal only. No release changes.", file=summary)
            print("\n| Download | SHA-256 |\n|---|---|", file=summary)
            for name, digest in hashes.items():
                print(f"| {name} | \x60{digest}\x60 |", file=summary)


if __name__ == "__main__":
    main()
