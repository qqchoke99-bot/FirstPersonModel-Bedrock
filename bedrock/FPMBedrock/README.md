# FPMBedrock (phase 1 for 26.62, not yet tested on a device)
Client-only native mod. Target: MC Bedrock 26.62 arm64, LeviLauncher.

## Build (no PC toolchain needed)
1. Create a PRIVATE GitHub repo and upload the contents of this folder (including `.github`).
2. Actions tab > build > Run workflow. Download the `FPMBedrock` artifact.

Install: mods/FPMBedrock/{manifest.json, libFPMBedrock.so}
Disable BetterViewBobbing while testing (same functions are hooked).

## Settings (v0.5, not yet tested on a device)
Mod Menu: same options as Java FPM. "Open item & settings screen" opens the dex screen with item lists.
Camera offsets: 0 = vanilla view. Body offset moves the camera forward instead of the body.
Not ported: stuck arrows, skip-while-swimming. TODO: sleeping, riptide, spyglass.
Build runs java/build_dex.sh first (needs ANDROID_HOME).

## Device test
1. Enter a world holding nothing, then items (this used to crash).
2. Open the screen from Mod Menu; add the held item to a list.
3. Change a value, reopen both menus, restart: values must match.

## Credits
First Person Model (tr7zw, MIT), HeadHide (MIT), signatures from BetterViewBobbing (TheRealBatu).
