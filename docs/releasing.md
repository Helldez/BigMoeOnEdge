# Releasing

A release is built by CI from its tag and attached to a **draft**; a person publishes the draft once
every asset is on it. Nobody downloading from the releases page, the install scripts or the app's
update feed ever sees a release with half its files. This is how llama.cpp's own release works:
build everything, attach at the end, then the release appears whole.

## Steps

1. **Versions and changelog in one PR.** `CHANGELOG.md` gets the dated `## [X.Y.Z]` section, the
   top-level `CMakeLists.txt` and the Android app's `versionCode`/`versionName` move with it
   (`scripts/check-version.sh` compares them). Validate on a device first when the engine or the app
   changed.
2. **If the release moves llama.cpp, wait for the GPU modules.** The CUDA and HIP modules are built
   once per llama.cpp commit by `gpu-modules.yml` on main and kept in the Actions cache; a release
   whose module is not cached builds it itself, and the CUDA module for Windows takes three to four
   hours. Ask before tagging:

   ```bash
   bash scripts/gpu-cache-check.sh     # one line per module; exit 1 if one is missing
   ```

   If one is missing, wait for the `gpu-modules` run on main to finish.
3. **Push the tag, then draft the release on it:**

   ```bash
   git tag vX.Y.Z <merged commit> && git push origin vX.Y.Z
   gh release create vX.Y.Z --draft --verify-tag --title vX.Y.Z --notes-file notes.md
   ```

   The tag starts `release-apk` (the APKs) and `release-host` (installers, command-line archives,
   backend packs, the iOS simulator harness, the signed feed). `release-host` says at its top whether
   a GPU module is being built. The title is the bare version.
4. **Publish the draft** when both runs are green and every asset is on it, as a pre-release or as
   the latest release. Publishing triggers nothing.

## When something fails

- A job that failed for a reason outside the code (a runner that never came, a mirror down): re-run
  the failed jobs; the run attaches everything again at its end, over what is there.
- A release to rebuild by hand, or an old tag: run `release-apk` or `release-host` from the Actions
  tab with the tag and `upload` set, which attaches to that tag's release, drafted or published. With
  `upload` off it is a dry run, the files kept as workflow artifacts.
- No draft when a run ends: the attaching job says so; draft the release and re-run that job.

## Why no workflow creates or publishes a release

A release created with a workflow's own token fires no event for other workflows, and a release
published before its files are built goes out without them. The tag starts the builds, a person
drafts and publishes, and the workflows only attach.
