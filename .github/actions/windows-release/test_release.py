"""Exercise release decisions locally. All GitHub operations are substituted."""
import copy
import hashlib
import io
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import release
from packages import aliases, check_sums

SHA = "a" * 40
REPO = "game-capture"
DIGEST = hashlib.sha256(b"verified").hexdigest()


def run(n=12, conclusion="success"):
    owner = {"login": "steveseguin"}
    repo = {"full_name": "steveseguin/" + REPO}
    return dict(id=n, actor=owner, triggering_actor=owner, repository=repo, head_repository=repo,
                event="workflow_dispatch", head_branch="main", path=release.SIGN_WORKFLOW,
                head_sha=SHA, conclusion=conclusion, status="completed")


def job(name, result="success"):
    return dict(id=56, name=name, conclusion=result)


class Provenance(unittest.TestCase):
    def setUp(self):
        self.api = {
            "actions/runs/12": run(),
            "actions/runs/12/jobs?per_page=100": [job("build"), job("sign"), job("verify")],
            "actions/runs/12/artifacts?per_page=100": {"artifacts": [
                dict(id=231, name="signed-windows", expired=False, digest="sha256:" + DIGEST,
                     workflow_run={"id": 12, "head_sha": SHA})]},
            "actions/runs/13": run(13),
            "actions/runs/13/jobs?per_page=100": [job("sign", "skipped"), job("build", "skipped"), job("verify")],
            "actions/jobs/56/logs": f"  run-id: 12\n- signed-windows (ID: 231, Expected Digest: sha256:{DIGEST})",
        }
        def read(repo, path):
            self.assertEqual(repo, REPO)
            value = self.api[path]
            return {"jobs": value} if isinstance(value, list) else value
        self.enterContext(patch.object(release, "request", read))

    def test_wrong_source_or_missing_verification(self):
        self.assertEqual(release.provenance(REPO, 12, None)[0], SHA)
        for key, value in (("path", "other.yml"), ("head_branch", "other"),
                           ("event", "push"), ("actor", {"login": "other"}), ("conclusion", "failure")):
            with patch.dict(self.api["actions/runs/12"], {key: value}), self.assertRaises(ValueError):
                release.provenance(REPO, 12, None)
        self.api["actions/runs/12/jobs?per_page=100"].pop()
        with self.assertRaises(ValueError):
            release.provenance(REPO, 12, None)

    def test_retry_requires_original_id_and_digest(self):
        self.api["actions/runs/12"] = run(conclusion="cancelled")
        self.assertEqual(release.provenance(REPO, 12, 13)[1]["id"], 231)
        key = "actions/jobs/56/logs"
        for field in ("231", "12", DIGEST):
            with patch.dict(self.api, {key: self.api[key].replace(field, "0")}), self.assertRaises(ValueError):
                release.provenance(REPO, 12, 13)
        self.api["actions/runs/12/artifacts?per_page=100"]["artifacts"][0]["expired"] = True
        with self.assertRaises(ValueError):
            release.provenance(REPO, 12, 13)


class Draft(unittest.TestCase):
    def setUp(self):
        self.files = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.plan = dict(files={"a.exe": DIGEST, "b.exe": DIGEST}, draft_id="10", commit=SHA,
                         tag="v1.0.1", hold="")
        self.digest = release.plan_digest(self.plan)
        for name in self.plan["files"]:
            (self.files / name).write_bytes(b"verified")
        self.draft = dict(id=10, draft=True, immutable=False, target_commitish=SHA, tag_name="v1.0.1", assets=[])
        self.calls = []
        def read(repo, path):
            if path == "releases/10":
                return copy.deepcopy(self.draft)
            self.assertEqual(path, "git/matching-refs/tags/v1.0.1")
            return []
        def upload(repo, plan, path):
            self.calls.append(path.name)
            self.draft["assets"].append(dict(name=path.name, state="uploaded", digest="sha256:" + DIGEST))
        self.enterContext(patch.object(release, "request", read))
        self.enterContext(patch.object(release, "send_file", upload))

    def attach(self, repo=REPO):
        release.attach(repo, self.plan, self.files, self.digest)

    def test_approved_upload_and_retry_are_idempotent(self):
        self.attach()
        self.attach()
        self.assertEqual(self.calls, ["a.exe", "b.exe"])

    def test_block_public_wrong_commit_tag_id_and_collisions(self):
        for key, value in (("draft", False), ("immutable", True), ("tag_name", "v1.0.2"),
                           ("target_commitish", "main"), ("id", 11),
                           ("assets", [dict(name="b.exe", state="uploaded", digest="changed")])):
            with patch.dict(self.draft, {key: value}), self.assertRaises(ValueError):
                self.attach()
        with self.assertRaises(ValueError):
            self.attach("ssn_app")
        self.assertFalse(self.calls)

    def test_plan_or_file_changes(self):
        with patch.dict(self.plan, draft_id="11"), self.assertRaises(ValueError):
            self.attach()
        (self.files / "a.exe").write_bytes(b"changed")
        with self.assertRaises(ValueError):
            self.attach()
        self.assertFalse(self.calls)

    def test_stop_if_draft_becomes_public_during_upload(self):
        original = release.send_file
        def publish_after_first(*args):
            original(*args)
            self.draft["draft"] = False
        with patch.object(release, "send_file", publish_after_first), self.assertRaises(ValueError):
            self.attach()
        self.assertEqual(self.calls, ["a.exe"])

    def test_existing_tag_must_resolve_to_signed_commit(self):
        read = release.request

        def changed_tag(repo, path):
            if path.startswith("git/matching-refs/"):
                return [{"ref": "refs/tags/v1.0.1"}]
            if path == "commits/refs/tags/v1.0.1":
                return {"sha": "b" * 40}
            return read(repo, path)

        with patch.object(release, "request", changed_tag), self.assertRaises(ValueError):
            self.attach()
        self.assertFalse(self.calls)

    def test_bad_alias_and_checksum(self):
        (self.files / "app-1.2.3-setup.exe").write_bytes(b"one")
        (self.files / "app-setup.exe").write_bytes(b"two")
        with self.assertRaises(ValueError):
            aliases(self.files, "app", "1.2.3", ["setup.exe"])
        (self.files / "SHA256SUMS.txt").write_text("invalid")
        with self.assertRaises(ValueError):
            check_sums(self.files)


class AssetTransfer(unittest.TestCase):
    def test_http_contract_and_remote_digest(self):
        plan = dict(draft_id="10", files={"app.exe": DIGEST})
        expected = "/repos/steveseguin/game-capture/releases/10/assets?name=app.exe"
        with tempfile.TemporaryDirectory() as folder, patch.dict(os.environ, GH_TOKEN="fixture"), \
                patch.object(release.http.client, "HTTPSConnection") as connection:
            path = Path(folder) / "app.exe"
            path.write_bytes(b"verified")
            requests = []

            def receive(method, url, *, body, headers):
                requests.append((method, url, body.read(), headers["Content-Length"]))

            client = connection.return_value
            client.request.side_effect = receive
            for code, digest in ((201, DIGEST), (201, "different"), (422, DIGEST)):
                result = dict(name=path.name, state="uploaded", digest="sha256:" + digest)
                response = io.BytesIO(json.dumps(result).encode())
                response.status = code
                client.getresponse.return_value = response
                if code == 201 and digest == DIGEST:
                    release.send_file(REPO, plan, path)
                else:
                    with self.assertRaises(ValueError):
                        release.send_file(REPO, plan, path)
                self.assertEqual(requests[-1], ("POST", expected, b"verified", "8"))
                connection.assert_called_with("uploads.github.com", timeout=300)
            self.assertEqual(len(requests), 3)
            self.assertEqual(client.close.call_count, 3)


if __name__ == "__main__":
    unittest.main()
