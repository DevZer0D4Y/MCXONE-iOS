# MCXONE for iOS

A static recompiler and iOS runtime that turns **your own copy** of Minecraft: Xbox One Edition into a native ARM64
iPhone / iPad app. The x86-64 code is translated to C ahead of time; there is no interpreter or JIT. Graphics run on Metal.

**No game files or game code are in this repository, and no prebuilt IPA is offered.** The app you build contains a
translation of the game's executable and shaders, plus Microsoft runtime code, so it is for your own devices only.
Please don't share it.

Unofficial. Not affiliated with or endorsed by Mojang or Microsoft.

## You need

- A Mac with Xcode (and its Metal toolchain), and Python 3.12 with `pip install capstone==5.0.7`
- Your own extracted `Mount` folder of the game
- An iPhone or iPad on iOS / iPadOS 16.4 or later, and a way to sign and sideload apps

## Build

1. Clone this repository.

2. Have your `Mount` folder at hand. The build reads these three files from it:

   ```
   Mount/Minecraft.Client.exe
   Mount/mssdurango.dll
   Mount/Miles/binkadurango.asi
   ```

3. Copy these x64 DLLs from `C:\Windows\System32` of a Windows PC you own into `recomp/sysdlls/`:

   ```
   ucrtbase.dll  msvcp140.dll  vcruntime140.dll  vcruntime140_1.dll  concrt140.dll  vccorlib140.dll
   ```

   `(cd recomp/sysdlls && shasum -a 256 -c SHA256SUMS)` compares them with the versions used in development.
   Other versions are untested.

4. Build, giving the **absolute** path of the `Mount` folder:

   ```
   MOUNT="/absolute/path/to/Mount" sh recomp/build_ios.sh
   ```

   The first build compiles a lot of generated code and takes a while. Installing `ccache` speeds up later builds;
   `SKIP_GEN=1` reuses the generated C. The result is `build-xr/ios/MCXONE.ipa`.

Optional icon: on Windows, `recomp/ios/prepare_icons.ps1 -Source <image>` makes an icon catalog from an image of your own.

## Install and add the game files

1. Sign and install your IPA with your usual sideloading tool. Keep the *Increased Memory Limit* and
   *Extended Virtual Addressing* entitlements if your certificate allows them.
2. Open the app once. It shows "Game files not found" and creates a `Mount` folder. Close it.
3. In the Files app, copy the **whole contents** of your `Mount` folder to
   **On My iPhone (or iPad) > MCXONE > Mount**:

   ```
   MCXONE/
     Mount/
       Minecraft.Client.exe      <- directly inside Mount, not in a second Mount folder
       mssdurango.dll
       Miles/
       Common/  Durango/  Sound/  Tutorial/  DLC/  ...
     userdata/                   <- created by the app: saves and settings
     mcxr.log                    <- log of the last run
   ```

4. Open the app again. Use the same game files you built from: the app contains code translated from that executable.

## Controls

The app starts in **Menu pad** mode (D-pad, A, B, LB/RB, LT/RT, X/Y, stick clicks). **Play touch** switches to
gameplay controls:

- Left arrows move; swipe the right side to look
- Quick tap attacks, long press mines; Jump, Mine and Use have their own buttons
- Craft, Bag, Run, Sneak and slot previous / next sit at the edges
- View opens Host Options; Pause opens the pause menu
- **Zoom** switches between Fit (full frame) and Fill (cropped)

Touch controls hide while a physical controller is connected.

## Troubleshooting

- **"Game files not found"**: check that `Mount/Minecraft.Client.exe` is at exactly that place.
- **Crash or black screen**: read `mcxr.log` in the app's folder, and check that the `Mount` copy finished.
- **Build says "missing ..."**: a file from step 2 or 3 isn't where the script expects it.
- **Build says "recompilation failed"**: see `generated/xr/*.log`; check that capstone is installed.

Don't attach game files, DLLs, generated code or IPAs to issues.

## Layout

| Path | Contents |
|---|---|
| `recomp/*.py` | x86-64 to C recompiler and metadata tools |
| `recomp/shader/` | DXBC to Metal shader translator |
| `recomp/runtime/` | Platform runtime: kernel, WinRT, D3D11 on Metal, audio, input |
| `recomp/ios/` | iOS app shell and touch controls |
| `recomp/conformance/` | Tests |
| `recomp/sysdlls/` | Where your copies of the system DLLs go |
