# GNOME version management

**Status:** Procedure and policy. `mutterland-g50` exists (pushed to `origin`); `mutterland-g51` is not started.

How Mutterland tracks GNOME/Mutter versions across branches. The mechanics of one upstream merge are in [UPDATE_MUTTER.md](UPDATE_MUTTER.md); this document decides *which branch gets what, and when*. Overview: [MUTTERLAND.md](MUTTERLAND.md).

## Branch model

| Branch | Based on | Purpose |
|---|---|---|
| `mutterland` | upstream `gnome-N` where N = the dev machine's GNOME major | Development trunk. All new features land here first. |
| `mutterland-g50` | upstream `gnome-50` | Release line for GNOME 50. Frozen snapshot of `mutterland` plus back-ported fixes. |
| `mutterland-g51` | upstream `gnome-51` | Release line for GNOME 51. Same idea. |
| `gnome-NN` (local) | mirror of `origin/gnome-NN` | May carry fork-only commits. Never use as the upstream reference; use `upstream/gnome-NN` or the tag. |

Rules:

1. **`mutterland` never gets ahead of the dev machine.** Its base major equals `rpm -q mutter` on this machine (50 today). Never merge `upstream/main` or a newer major into it. A newer major may only be merged once the OS ships it (see [Moving trunk](#moving-trunk-to-a-new-gnome-major)).
2. **`mutterland-gNN` is the only branch built against GNOME NN.** Its `meson.build` version is upstream's `NN.x`.
3. **Merge, never rebase** (history is shared with `origin`). Fixes move between lines with `git cherry-pick -x` or merges, never force-pushes.
4. Each line is updated to new upstream point releases (`50.6 → 50.7`) by [UPDATE_MUTTER.md](UPDATE_MUTTER.md) on a scratch branch `update/<target>-<date>`, then fast-forwarded.
5. Release lines `mutterland-gNN` stay supported while a GNOME NN is a supported stable release; after that they are frozen (tag `mutterland-gNN-final`) and receive nothing.

## Sync rule

Trunk first, release line follows. How `mutterland-gNN` is kept current depends on whether trunk still has the same GNOME major.

**Phase 1: trunk is on the same major (today: `mutterland` and `mutterland-g50`, both GNOME 50).**

```sh
git switch mutterland-g50
git merge --ff-only mutterland      # if it refuses, the line diverged: ASK
```

- Everything on trunk flows to the line, features included. No cherry-picks.
- Do the sync after landing work on trunk (and after each upstream point-release update, which is done on trunk first).

**Phase 2: trunk has moved to the next major (trunk on 51, `mutterland-g50` frozen at its last 50 base).**

- **Never merge `mutterland` into `mutterland-gNN`**: it would bring the newer Mutter base into the old line.
- Before the move, fast-forward the line to the last trunk commit that is still on the old major (see [Moving trunk](#moving-trunk-to-a-new-gnome-major) step 1). That is its freeze point.
- Afterwards the line gets only: fixes cherry-picked with `-x` from trunk, and upstream point-release merges for its own major ([UPDATE_MUTTER.md](UPDATE_MUTTER.md)). Features stay on trunk unless the user asks for a back-port.
- The same pattern repeats for each line: `mutterland-g51` follows trunk until trunk moves to 52.

Quick check of where a line stands: `git log --oneline mutterland-gNN..mutterland` (what it is missing) and `git log --oneline mutterland..mutterland-gNN` (line-only commits; should be empty in phase 1).

## Where does a change go?

| Change | Goes to | Then |
|---|---|---|
| New feature, refactor, docs | `mutterland` | Phase 1: fast-forward the line ([Sync rule](#sync-rule)). Phase 2: back-port only if the user asks. |
| Bug fix in plugin code | `mutterland` | Cherry-pick (`-x`) to each active `mutterland-gNN` that has the bug. |
| Upstream point-release merge | the line whose major matches | Do not carry it to other lines (different base). |
| Adaptation to a new Mutter API | the line that needs it | Keep it out of older lines; see [API drift](#api-drift). |
| Docs only | `mutterland` | Cherry-pick to lines only if the text applies there. |

Prefer commits that are small and single-purpose so they cherry-pick cleanly. Keep version-specific adaptations in their own commit (`plugins: Adapt to <API> change in 51`).

## Bootstrap

Done once, when the layout is adopted (GNOME 50 is the current base):

```sh
git fetch origin && git fetch upstream --tags --prune
git status --porcelain                      # must be clean
git branch mutterland-g50 mutterland        # local release line for GNOME 50
# push only when the user says so:
#   git push -u origin mutterland-g50
```

At this point `mutterland` and `mutterland-g50` are identical; they diverge as soon as the trunk gets a feature or moves to 51.

## Routine upkeep (same major)

Per upstream point release, on the line that matches:

1. `git switch mutterland-gNN` (or `mutterland` if NN is the trunk major).
2. Run [UPDATE_MUTTER.md](UPDATE_MUTTER.md) with `TARGET` = tag `NN.x`.
3. Ideally keep trunk and its own release line the same commit until the first divergence; while they are identical, update one and fast-forward the other.

## Adding a new release line (e.g. GNOME 51)

Preparing 51 before the dev machine runs it is allowed but best-effort: the line builds, but it cannot be run-tested here, so docs must not claim it works at runtime.

```sh
git fetch upstream --tags --prune
git rev-parse -q --verify refs/tags/51.0 || git rev-parse upstream/gnome-51   # target exists?
git branch mutterland-g51 mutterland        # start from the trunk's plugin work
git switch mutterland-g51
# then follow UPDATE_MUTTER.md with TARGET=51.x, as a "Major bump" (ASK first)
```

- Use a separate build dir (`meson setup build-g51`) so the trunk's `build/` stays valid, or a worktree: `git worktree add ../mutter-g51 mutterland-g51`.
- Record status in the [Status table](#status-table) as *builds* or *run-tested*; do not claim more than was verified.
- `mutterland` stays on 50 until the machine moves.

## Moving trunk to a new GNOME major

Do this only when `rpm -q mutter` reports the new major (e.g. after a Fedora upgrade to GNOME 51):

1. Make sure the outgoing line exists and is current: `mutterland-g50` must contain everything on `mutterland` (`git log mutterland-g50..mutterland` empty). If not, create/advance it first so no trunk work is lost.
2. If `mutterland-g51` already exists, fast-forward or merge it into `mutterland`: `git switch mutterland && git merge mutterland-g51` (ASK before). Otherwise run the "Major bump" in [UPDATE_MUTTER.md](UPDATE_MUTTER.md) on `mutterland` directly.
3. Re-run the test scripts listed in [MUTTERLAND.md](MUTTERLAND.md#test-scripts) and the nested smoke test.
4. Update the [Status table](#status-table), and version notes in [MUTTERLAND.md](MUTTERLAND.md).
5. Re-run `./mutterland.py` to refresh the installed plugin.

Prefer merging each upstream minor in order (`50.6 → 51.0`) if conflicts exceed ~15 files.

## Cleanup after an approved update

Scratch left by an update or merge is removed only **after the user has approved the result** (the first build/test of the merged line was reviewed and `mutterland`/`mutterland-gNN` was fast-forwarded). Never clean up before approval: the scratch branch and rollback tag are the rollback path.

Checklist, in order. Look at each target before deleting it, and ASK before anything that is not clearly ours.

```sh
git status --porcelain                          # clean; nothing unmerged
git branch --merged mutterland | grep 'update/' # scratch branches already landed
git tag -l 'pre-update-*'                       # local rollback tags
git worktree list                               # extra worktrees (/tmp/mutter-base, ../mutter-gNN)
ls -d build-g* /tmp/mutter-base-build 2>/dev/null   # extra build dirs
```

1. **Scratch branches:** `git branch -d update/<target>-<date>` (lowercase `-d` refuses unmerged branches; if it refuses, stop and ASK, do not use `-D`).
2. **Rollback tags:** `git tag -d pre-update-<date>` once the user confirms they no longer want the rollback point. Keep the newest one until the *next* update lands.
3. **Worktrees:** `git worktree remove <path>` (no `--force`), then `git worktree prune`.
4. **Build dirs and logs:** remove only extra dirs you created (`build-gNN`, `/tmp/mutter-base-build`, `/tmp/build.log`, `/tmp/upstream-changed.txt`, `/tmp/ours-changed.txt`). Never delete the main `build/` without asking; if the merge changed `meson.build` options, `meson setup build --reconfigure` instead.
5. **Test leftovers:** stop only the compositor/devkit processes you started (by PID); remove stale sockets or temp dirs the test scripts created, only if no process is using them.
6. **Remote branches:** deleting `origin/update/...` is outward-facing; ASK first and only if it was ever pushed.
7. **Report:** list what was removed and what was deliberately kept.

## API drift

Compile errors after a major merge are almost always upstream API changes. To keep lines cherry-pickable:

- Put version-specific code behind the smallest wrapper possible; avoid `#if` forests. If a compat shim is unavoidable, use `MUTTER_MAJOR_VERSION`-style checks (from the installed `meta-version.h`) and note it in the Status table.
- Plugin code must not patch upstream files; generic core hooks (for example `meta_compositor_set_capture_restricted()`) are carried on every line, so keep them small.
- A fix that does not compile on an older line because of drift: adapt in the cherry-pick commit and say so in the message.

## Status table

Update when a line changes. "Verified" means evidence, not expectation.

| Line | Upstream base | Build | Verified |
|---|---|---|---|
| `mutterland` (trunk) | 50.7 | builds | full test suite (2 failures, see note), headless fork scripts |
| `mutterland-g50` | 50.7 | builds (same commit as trunk) | not separately run |
| `mutterland-g51` | not started | n/a | n/a |

50.7 test failures: `wayland-layer-shell` loads `plugins/libdefault.so`, which no longer holds layer-shell (all 69 cases pass against `libmutterland.so`); `cogl-test-offscreen-texture-formats-gl3` is off by one on NVIDIA.

## Agent notes

- Always read the dev machine's version first: `rpm -q mutter gnome-shell`. That, not `main` or the newest upstream tag, decides the trunk's base.
- The branch name carries the GNOME major (`-g50`), not the Mutter library API version; check `meson.build` for both when a bump changes `libmutter-N`.
- A local `update/<target>-<date>` scratch branch from an earlier merge may still exist (for example `update/50.6-20261215`); check whether it was landed before starting a new one.
- Scratch cleanup follows [Cleanup after an approved update](#cleanup-after-an-approved-update); the stale `update/50.6-20261215` branch is its first candidate once confirmed landed.
- Pushes, branch deletions and fast-forwards of `mutterland` need the user's go-ahead (see [UPDATE_MUTTER.md](UPDATE_MUTTER.md#when-to-prompt-the-user)).
- Open question for the user: whether release lines should be pushed to `origin` and whether `gnome-NN` local branches should keep carrying fork-only commits once `mutterland-gNN` exists.
