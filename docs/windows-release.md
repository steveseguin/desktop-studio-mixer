# Prepare a signed Windows release

Use **Actions → Prepare signed Windows release** (`windows-release.yml`) in the repository that signed the app. All 11 projects support a read-only rehearsal on GitHub. The job downloads the verified artifact, checks its SHA-256, validates the expected package files and Windows signatures, then records a release plan. It never rebuilds the app or signs it again.

## Rehearse first

1. Start with **Build and sign Windows** or **Build and sign Desktop Studio**. On the original run, verify the selected commit and the successful signing job. For a verification-only retry, keep the IDs of both runs.
2. Run **Prepare signed Windows release** from `main`, or `master` for Electron Capture only. For `signing_run`, copy the numeric ID after `/actions/runs/` in the original signing run URL. Enter `verify_run` only when a successful verification-only retry checked those exact downloads. The check matches the original run, artifact ID and SHA-256 against each retry job's download record.
3. Leave `draft_id` empty. Optionally enter `release_tag` to check the intended tag. The read-only job uploads `windows-release-plan.json` as **windows-release-plan** for 30 days. The actual signed downloads remain in the original signing run for seven days. Save the plan and original files separately.
4. Review the signing commit, intended version, required platforms, all file names, hashes and the `hold` field. A successful rehearsal can report an evaluation build on hold. Compare with current releases to avoid publishing an older build. The rehearsal verifies file integrity. Complete app-specific release checks, hardware checks and release approval separately.

For example, these PowerShell commands run a rehearsal with GitHub CLI. Replace the example selections with the intended repository and signing run.

```powershell
$repo = 'steveseguin/desktop-studio-mixer'
$signingRun = Read-Host 'Original successful signing job run ID'
gh workflow run windows-release.yml --repo $repo --ref main -f "signing_run=$signingRun"
gh run list --repo $repo --workflow windows-release.yml --limit 5
```

## Optional upload to an unpublished draft

This separate operation is available in the ten apps that distribute through their own repository. **SSN Desktop always uses its separate handoff below.**

1. After reviewing the plan, use the project's release process to prepare an unpublished draft in the same repo. Select the exact full signing commit as its target. A moving branch name is rejected. For projects that allow creating drafts directly, GitHub CLI can target the commit with `gh release create <tag> --repo <owner/repo> --draft --target <full-commit-sha> --title <title>`. Follow project-specific version and prerelease rules. Avoid starting tag-based automation while staging.
2. Find the numeric **release ID** in that repo with the read-only command below. Check the target SHA and tag. This ID differs from a workflow run or artifact ID.

```powershell
gh api --paginate "repos/$repo/releases?per_page=100" --jq '.[] | select(.draft) | [.id, .tag_name, .target_commitish]'
```

3. Re-run the preparation workflow using the original `signing_run`, the same optional `verify_run`, the exact `release_tag` and the numeric `draft_id`. Only this combination requests a write. Review the new plan and destination before approving **windows-signing**. This second approval permits draft uploads only in this workflow. It has no OIDC permission and makes no Azure signing call.
4. The upload job repeats the checks on a fresh runner and compares the new plan digest with the digest produced by the preview job. It requires an unpublished mutable draft with a matching tag and exact signing SHA. It checks any existing tag target and refuses conflicting assets. Identical files are skipped. New uploads are checked against GitHub's returned SHA-256. Keep the draft private until this finishes. A partial upload may leave files attached. Inspect the draft and retry with the same inputs to resume safely.
5. Verify the final list, other platforms, source archives, release notes and any required scans. Publication is manual. The preparation workflow contains no step to create or publish a release, create a tag, overwrite assets or delete files. Other legacy release workflows can still publish on a tag or an explicit publish request. Choose one release path for a version.

## Application differences

- **Desktop Studio** supplies stable names for the installer, portable ZIP and FFmpeg source information. The source information is hash-pinned to the qualified runtime in `prepare-hosted-package.ps1`. Change the runtime pin and source information together. **Game Capture** also stages stable file names. Both regenerate `SHA256SUMS.txt` for the full set. Signed executables and ZIPs stay byte-identical.
- **SSN Desktop** uses **steveseguin/social_stream** for releases. Never create a release or tag in `ssn_app`. For a numbered build, supply the tested full Social Stream beta commit as `social_stream_sha` to the signing workflow. A blank input builds from main for evaluation. Use the same beta commit for Linux, Mac and the draft target. The plan separates seven Windows downloads from `windows-rollout.txt` and `social-stream-revision.txt`. Download the original files from the signing run. Retain the revision for comparison and put the signed rollout comment in the notes. Use the [SSN release guide](https://github.com/steveseguin/ssn_app/blob/main/RELEASE.md) for the cross-repository draft, updater validation, required platform checks and scans. The preparation workflow is read-only and has no cross-repository write credential.
- **SSN Stream Deck** now verifies pushes without publishing. Use a new fourth version component via `build_number`. The preparation workflow holds development builds ending in `.0`. Use the matching four-part tag. Review the two pinned Windows native modules when changing dependencies.
- **Electron Capture** requires a separate signing run and plan per variant. Use one source revision when combining variants. **OBS** includes both legacy and current Windows variants. Preserve other platforms and regenerate combined checksums from the actual release assets. The legacy OBS tag flow stops if Windows files already exist.
- **VST3**, **VDO Cable** and **Electron Capture** keep existing Windows asset names on older tag workflows. Check the exact release files manually if a prior draft already contains Windows assets. The legacy workflows retain their own publication behavior.
- **Arcane** accepts the matching version with an optional preview suffix. Check both engine choices. **Webcam** expects a `usb-webcam-v…` tag. Its asset names are unversioned, so confirm the app version separately. **Chunkcast** expects a `go/v…` tag matching both Windows ZIPs.

## Maintenance

Each project pins the [shared release action](https://github.com/steveseguin/desktop-studio-mixer/tree/main/.github/actions/windows-release) by a full Studio commit. Review the package rules whenever download names or installer formats change. Run `python -B .github/actions/windows-release/test_release.py` with Python 3.11 or later for the offline guards. Push reviewed action changes first, update the pinned revisions in the affected workflows, and run a fresh rehearsal. Keep signing and release action pins independent. See the GitHub references for [workflow artifacts](https://docs.github.com/en/rest/actions/artifacts), [release metadata](https://docs.github.com/en/rest/releases/releases) and [release asset uploads](https://docs.github.com/en/rest/releases/assets).

## Workflow directory and rehearsal results

These links open each app's manual workflow and its read-only rehearsal of the original signed files on 16 December 2026. Historical artifacts expire. These runs did not publish, exercise production draft writes or replace application release checks.

| Repository | Rehearsal | Download files |
|---|---|---:|
| [desktop-studio-mixer](https://github.com/steveseguin/desktop-studio-mixer/actions/workflows/windows-release.yml) | [49732694638](https://github.com/steveseguin/desktop-studio-mixer/actions/runs/49732694638) | 7 |
| [game-capture](https://github.com/steveseguin/game-capture/actions/workflows/windows-release.yml) | [49732571105](https://github.com/steveseguin/game-capture/actions/runs/49732571105) | 9 |
| [ssn_app](https://github.com/steveseguin/ssn_app/actions/workflows/windows-release.yml) | [49732557886](https://github.com/steveseguin/ssn_app/actions/runs/49732557886) | 7 |
| [mobile_help_page](https://github.com/steveseguin/mobile_help_page/actions/workflows/windows-release.yml) | [49732590354](https://github.com/steveseguin/mobile_help_page/actions/runs/49732590354) | 5 |
| [electroncapture](https://github.com/steveseguin/electroncapture/actions/workflows/windows-release.yml) | [49732564962](https://github.com/steveseguin/electroncapture/actions/runs/49732564962) | 4 |
| [arcane-desktop](https://github.com/steveseguin/arcane-desktop/actions/workflows/windows-release.yml) | [49732590471](https://github.com/steveseguin/arcane-desktop/actions/runs/49732590471) | 7 |
| [ninja-obs-plugin](https://github.com/steveseguin/ninja-obs-plugin/actions/workflows/windows-release.yml) | [49732591696](https://github.com/steveseguin/ninja-obs-plugin/actions/runs/49732591696) | 4 |
| [Ninja-VST3-Plugin](https://github.com/steveseguin/Ninja-VST3-Plugin/actions/workflows/windows-release.yml) | [49732590776](https://github.com/steveseguin/Ninja-VST3-Plugin/actions/runs/49732590776) | 2 |
| [vdocable](https://github.com/steveseguin/vdocable/actions/workflows/windows-release.yml) | [49732557885](https://github.com/steveseguin/vdocable/actions/runs/49732557885) | 6 |
| [chunkcast-sdk](https://github.com/steveseguin/chunkcast-sdk/actions/workflows/windows-release.yml) | [49732557652](https://github.com/steveseguin/chunkcast-sdk/actions/runs/49732557652) | 3 |
| [ssn-streamdeck](https://github.com/steveseguin/ssn-streamdeck/actions/workflows/windows-release.yml) | [49732688435](https://github.com/steveseguin/ssn-streamdeck/actions/runs/49732688435) | 2 |
