# Legacy IPS co-op variant

The normal app provides native co-op through Mods. The historical IPS co-op
variant remains a separate app built from `title-coop.json` through the engine's
`tools/build_game.py --metadata title-coop.json` entry and packaged through its
`tools/package_game.py --metadata title-coop.json` entry.

Select the original Super Mario World (USA) image in the launcher. The app
verifies it and applies the bundled patch in memory. It never writes a patched
ROM to disk. Installed patch assets resolve from the app installation, including
inside an AppImage. The original input stays unchanged.

This variant uses `saves/ips-coop/`, the `coop` state-slot prefix and a separate
native-co-op selection namespace. Existing stock/native-co-op saves are not
moved or imported automatically. Keep existing saves before changing versions.

The IPS variant retains its original 4:3 renderer. Network players need the same
app/build and original image; use Netplay in the launcher. Multiplayer behavior
is pending qualification.
