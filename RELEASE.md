# Release procedure

Use the engine entries from a clean recursive checkout of the default branch.
The title holds identity, hook bodies and content data; it has no private
launcher, build or release script.

```text
python snesrecomp/tools/package_game.py --title . --rom <original-smw.sfc> --build-dir <release-build> --cache <shared-cache> --stage <new-stage> --output <archive>
```

This is the optimized HLE release profile, with developer rings off. The
packager refuses changed sources and stages the launcher, Mods catalog,
source-built owner-ROM helper, runtime libraries and notices. The input ROM,
save data and generated C are never packaged. Compiled game code is included.
Use `--metadata title-coop.json` for the IPS co-op variant. Native co-op is
available as a mod in stock builds; the two variants have separate identities.

Widescreen is enabled by default with Fit to screen. Turning it off restores
4:3. Saved Mods selections stay in mods/preloaded/state.toml. Captain Falcon
uses the player's original donor game through the launcher picker and shared
content helper; native co-op refuses a simultaneous character replacement.

Use `--appimage` on Linux for the existing AppImage format. macOS library
bundling and signing are owned by the same shared packager. Package on the
corresponding platform; retain one current archive per platform. Publishing
and merge decisions belong to the release maintainer.
