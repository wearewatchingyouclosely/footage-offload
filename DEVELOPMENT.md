# Development

## Branches
| Branch | What |
|---|---|
| `main` | Releases only. Every commit on `main` is a released version or a docs-only fix to one. Public (GitHub, Store `source_repo`) |
| `<area>/<topic>` | One branch per piece of work, e.g. `engine/hash-thread`, `ui/keep-result`, `browse/file-manager`. Branched from `main`, merged into `main` only at release time |

- Start every session with `git status` and `git branch -vv`. Commit leftovers to their own branch before new work.
- Feature branches stay on this machine until they are merged; only `main` and release tags are pushed.
- Never commit build output, `.cache/`, `dist/`, the phone demo videos (`screenshots/*.mp4`) or local notes
  (`PLAN.md`, `NEW_SESSION_PROMPT.md`).
- Commit identity (set in this repo): `WAWYC <236709630+wearewatchingyouclosely@users.noreply.github.com>`.

## Versions
One app version, in **both** `CMakeLists.txt` (`project(... VERSION x.y.z)`) and `app-builder.json` (`version`).

| Change | Bump |
|---|---|
| Fix | patch x.y.**Z** at the next release |
| New feature or changed behaviour | minor x.**Y**.0 at the next release |
| Tests, docs, notes | none |

Bump once per release, on the release commit, and name it in the message ("0.1.0 → 0.2.0"). 1.0 only when called
released. Add the entry to `CHANGELOG.md` in the same commit.

## Checks before merging a branch
```bash
cmake --preset linux-x86-64 && cmake --build build/linux-x86-64 --config Debug
./build/linux-x86-64/Debug/footage-offload_tests        # as a normal user; must print "0 failed"
cmake --workflow --preset cp0-cross-package              # dist/footage-offload_<ver>_rev1_arm64.deb
```
Engine changes: also run the tests on the device with the drive on a real stick
(`FO_TEST_DRIVE_DIR=/media/pi/<drive>`), and a short real-card copy.

## Release
1. On the branch: bump the version in both files, update `CHANGELOG.md`, build, test, install on the device.
2. `git checkout main && git merge --no-ff <branch>`.
3. `git tag -a vX.Y.Z -m "Footage Offload X.Y.Z"`, then `git push origin main vX.Y.Z`.
4. GitHub release for the tag, with `footage-offload_X.Y.Z_rev1_arm64.deb` and its `.sha256` attached.
5. Store: `czdev publish --deb dist/footage-offload_X.Y.Z_rev1_arm64.deb` (later versions merge automatically).
   If it fails with 404 at "Creating branch", fast-forward the `packages` fork's `main` to upstream over SSH first.
