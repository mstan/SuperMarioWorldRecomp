# Super Mario World

Native Super Mario World with adaptive widescreen, native simultaneous co-op,
MSU-1 music, Gameplay Diagnostics and the optional Captain Falcon controller.
The engine owns building, the launcher and release packaging.

```
python snesrecomp/tools/build_game.py --help
python snesrecomp/tools/package_game.py --help
```

Build dependencies are declared in `build-requirements.txt`. The shared build
bundles the Falcon asset extractor. Select the original supported Super Mario
World image in the launcher. For Falcon, select your supported Super Smash Bros.
image in Mods; the application extracts its required content automatically.
MSU-1 music is selected through its Mods resource picker.

Generation runs renderer hooks, native co-op hooks and guarded Falcon overrides,
in that order. Generated code and original game images stay outside Git.

Native co-op remains a mod in the ordinary executable. The older experimental
IPS co-op executable uses the same engine entry with `--metadata title-coop.json`
and a separate build directory. Its CFG is assembled in the build tree and its
committed IPS is applied only to the in-memory cartridge. Its existing
widescreen limitation remains; this source migration does not qualify that mode.
