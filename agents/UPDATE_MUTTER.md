# Updating the Mutter base from upstream

**Status:** Procedure. The commands are the established workflow.

Procedure (for an agent or a human) to pull upstream Mutter into this fork's `mutterland` branch, build it, and resolve problems. Which branch is updated for which GNOME version is decided in [VERSIONS.md](VERSIONS.md). Related: [MUTTERLAND.md](MUTTERLAND.md), [LAYER_SHELL.md](LAYER_SHELL.md), [XDG-DECORATION.md](XDG-DECORATION.md), `agents/test-run.sh`.

## Facts about this repo

- Remotes: `origin` = `git@github.com:icedman/mutter` (fork), `upstream` = `https://gitlab.gnome.org/GNOME/mutter`.
- Our work (Mutterland) lives on the `mutterland` branch: in-tree plugins under `src/compositor/mutterland/`, `agents/`, and small generic core hooks. It was branched from an upstream `gnome-NN` stable branch and is **merged**, never rebased (the history is shared with `origin`).
- Local `gnome-NN` branches track `origin/gnome-NN` and may carry fork-only commits (e.g. layer-shell protocol). Never use them as the "upstream" reference; always use `upstream/gnome-NN`.
- Build dir: `build/` (meson, `buildtype=debug`, prefix `/usr/local`). Nested test: `agents/test-run.sh`.

## Target version rule

The target is the **stable branch matching the installed GNOME**, not `main`.

```sh
rpm -q mutter gnome-shell          # e.g. mutter-50.6-2.fc44  -> major 50
```

- `MAJOR` = major version of the installed `mutter` (50 today; 51 once the OS ships GNOME 51).
- `TARGET` = tag `$MAJOR.<minor>` equal to the installed version if upstream has it (e.g. `50.6`), otherwise `upstream/gnome-$MAJOR` tip. Prefer the tag: it matches what the running gnome-shell was built against.
- Do **not** merge `upstream/main` or a newer major than the installed gnome-shell; ask the user instead.
- Moving to a new major (50 → 51) is a bigger job: do it only when the installed version moves, and follow the "Major bump" notes at the end.

## Workflow

Stop and ask the user (see "When to prompt") at any step marked **ASK**.

### 0. Preflight

```sh
git status --porcelain                 # must be clean; otherwise ASK (commit/stash?)
git rev-parse --abbrev-ref HEAD        # expect mutterland
git fetch origin
git fetch upstream --tags --prune
MAJOR=$(rpm -q --qf '%{VERSION}' mutter | cut -d. -f1)
VER=$(rpm -q --qf '%{VERSION}' mutter)               # e.g. 50.6
git rev-parse -q --verify "refs/tags/$VER" >/dev/null && TARGET=$VER || TARGET=upstream/gnome-$MAJOR
grep -m1 "version:" meson.build        # current base version
git merge-base mutterland $TARGET      # current common ancestor
git log --oneline mutterland..$TARGET | wc -l   # incoming commits
```

If there are 0 incoming commits, report "already up to date" and stop.
Record the pre-merge tip: `git tag -f pre-update-$(date +%Y%m%d) mutterland` (local rollback point).

### 1. Review what's coming

```sh
git diff --stat mutterland...$TARGET | tail -1
git diff --name-only mutterland...$TARGET > /tmp/upstream-changed.txt
git diff --name-only $(git merge-base mutterland $TARGET) mutterland > /tmp/ours-changed.txt
comm -12 <(sort /tmp/upstream-changed.txt) <(sort /tmp/ours-changed.txt)   # likely conflict set
```

Summarize the overlap to the user in a few lines (files + one-line reason). Overlap is typically `src/compositor/*`, `src/wayland/meta-wayland*.c`, `src/meson.build`, `src/compositor/mutterland/meson.build`, `meson.build`/`meson_options.txt`.

### 2. Merge on a scratch branch

Never merge directly into `mutterland`.

```sh
git switch -c update/$TARGET-$(date +%Y%m%d) mutterland
git merge --no-ff --no-commit $TARGET     # keep going on conflict
```

- Merge commit message: `Merge upstream $TARGET into mutterland` (+ the required `Co-Authored-By` trailer).
- Version bump in `meson.build` (`version: 'X.Y'`) must come out as upstream's value; keep nothing of ours there.

### 3. Resolve conflicts

Policy, in order:

1. **Upstream-only files / hunks** (we never touched them): take upstream (`git checkout --theirs`, only for files with no fork changes).
2. **Fork-only files** (`agents/`, `src/compositor/mutterland/{layer-shell,layout,keybindings,window-border,...}`, fork IPC): keep ours.
3. **Both changed** (real conflict): merge by hand so upstream's refactor/rename is applied *and* our change is preserved. Typical cases:
   - upstream renamed/moved an API our plugin code calls → update our call sites to the new API (don't revert upstream);
   - build-file conflicts (`meson.build`, `src/meson.build`, `plugins/meson.build`) → take upstream's file, then re-add our source/plugin entries;
   - generated protocol lists (`src/wayland/*`, `meson.build` protocol tables) → union of both.
4. If a conflict is **ambiguous** (semantics of our feature vs upstream change unclear, or >~40 lines of interleaved logic): **ASK** — show the file, both sides, and your proposed resolution.
5. Never resolve by deleting a fork feature or a test to make the build pass.

After resolving: `git diff --name-only --diff-filter=U` must be empty and `grep -rn '^<<<<<<<\|^>>>>>>>' src agents meson* ` must find nothing.

### 4. Build

```sh
meson setup build --reconfigure 2>&1 | tail -30      # picks up new meson.build / option changes
meson compile -C build 2>&1 | tee /tmp/build.log | tail -60
```

Fix loop (max ~5 iterations of the same class of error, then **ASK**):

- **Configure errors** (new/renamed dependency, option removed): read upstream's `meson.build` diff; install missing `-devel` packages by *telling the user the `dnf install` command* (**ASK** — needs sudo); do not install silently.
- **Compile errors in fork code**: almost always an upstream API rename/signature change. Find it with `git log -S'<symbol>' $TARGET -- <file>` or `git diff <old>...$TARGET -- <header>`, then adapt our code. Prefer the smallest change.
- **Compile errors in upstream code**: indicates a bad merge — re-inspect the conflict resolution; don't patch upstream files.
- **Warnings that are new from our code** (`-Werror=…`): fix them.
- If the same error survives two different fixes: **ASK**, with log excerpt and what was tried.

### 5. Verify

```sh
meson test -C build --no-rebuild 2>&1 | tail -40      # at least the unit/ cogl/clutter suites if time-limited
```

Compare failures against the pre-update baseline: run the same tests on `pre-update-*` only if a failure looks unrelated to the merge (build in a separate dir, e.g. `git worktree add /tmp/mutter-base pre-update-… && meson setup /tmp/mutter-base-build`). Pre-existing failures are reported, not fixed.

Then a nested smoke test (the host session keeps running):

```sh
agents/test-run.sh display-4 &         # devkit viewer; TRACE=1 for logs
WAYLAND_DISPLAY=display-4 gtk4-layer-demo   # layer-shell still works
# fork scripts, if the nested session is up:
agents/test-layout.sh; agents/test-layout-tiling.sh; agents/test-ipc.sh   # see MUTTERLAND.md for the full list
```

Needs a human eye for the viewer window: run it, check the compositor starts and a client maps, then tell the user what to look at (tiling, layer-shell bar, xdg-decoration). Stop only processes you started, by PID.

### 6. Land it

1. Commit the merge (and any follow-up fix commits, one logical fix per commit: `plugins/layout: Adapt to <API> change`).
2. Fast-forward `mutterland` to the scratch branch: `git switch mutterland && git merge --ff-only update/…`. **ASK** before this if any ASK happened above or any test failed.
3. Do **not** push, and do not delete `pre-update-*`, unless the user says so. Suggest: `git push origin mutterland`.
4. Optionally refresh the fork's stable branch: `git branch -f` is **not** allowed; to sync `gnome-$MAJOR` with upstream, tell the user the command (`git push origin $TARGET^{commit}:refs/heads/gnome-$MAJOR` is destructive on the fork's branch if it carries fork-only commits).
5. Update docs touching version numbers (`agents/MUTTERLAND.md`, `agents/test-run.sh` paths) only if they changed.

### 7. Report

Final message: target (`$TARGET`, old → new `meson.build` version), # incoming commits, list of conflicted files and how each was resolved, build/test status (with failures quoted), API adaptations made in fork code, the rollback tag, and open questions.

## When to prompt the user

- Working tree is dirty at start, or the branch isn't `mutterland`.
- Target is ambiguous (no tag for the installed version and `upstream/gnome-$MAJOR` is missing; installed major changed).
- A conflict that needs a design decision (see §3.4).
- Missing system packages (sudo required).
- Build still failing after the retry budget; tests regress and the cause isn't clear.
- Before fast-forwarding `mutterland`, pushing, force-anything, or deleting branches/tags.

## Rollback

```sh
git switch mutterland                 # untouched until step 6.2
git branch -D update/…                # abandon a scratch merge
git merge --abort                     # mid-merge
git reset --hard pre-update-YYYYMMDD  # only if mutterland was already advanced, and with user consent
```

## Major bump (e.g. 50 → 51)

Same steps, plus: expect `meson.build` API-version bumps (`libmutter-N`, `mutter_api_version`), renamed headers in `src/meta/`, and new required deps; update any version notes in `agents/MUTTERLAND.md`. Prefer merging each upstream minor release in order (`50.4 → 50.6 → 51.0`) rather than one big jump when conflicts exceed ~15 files. Always **ASK** before starting a major bump.

## Agent notes

- Local `gnome-NN` branches may carry fork-only commits (for example the layer-shell protocol); always compare against `upstream/gnome-NN` or the tag.
- Merge, never rebase: history is shared with `origin`. Do the merge on a scratch branch `update/<target>-<date>` and fast-forward `mutterland` only at the end.
- Typical conflict hot spots: `src/compositor/*`, `src/wayland/meta-wayland*.c`, `src/meson.build`, `src/compositor/mutterland/meson.build`. Because the Mutterland code is mostly in new plugin files, conflicts tend to be in build files and in the few generic core hooks (for example `meta_compositor_set_capture_restricted()`).
- Compile errors in plugin code after a merge are almost always an upstream API rename. Adapt the plugin; do not patch upstream files.
- The build installs the plugin as `libmutterland.so` via `mutterland.py`; a merge does not affect that script, but re-run it after landing to refresh the installed copy.
- The nested smoke test needs a human to look at the viewer window; scripts alone do not cover tiling, layer-shell bar or decoration visuals.
