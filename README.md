# MechWarrior 2: Mercenaries on Steam Frame

I adapted [BatMahn’s Mercs-Port](https://github.com/BatMahn/Mercs-Port) for seated VR. It runs directly on Steam Frame as a native ARM64 SteamOS app using OpenXR. You don’t need a PC to play.

Mission Select reads the playable DOS missions from your retail disc. You can fly them as practice sorties without touching your desktop career. If a mission needs a roster, I use a stock Stalker. Otherwise you get the mission’s own mech.

You’ll need your original Mercenaries retail CD. This repo doesn’t include game data or a ready-to-run build.

## Get the source

This repo contains the full port source. For the desktop game, see the [original README and credits](README.desktop.md).

```sh
git clone https://github.com/astromaddie/Mercs-Port-work.git mercs-frame
cd mercs-frame
```

## Build for Steam Frame

I cross-compile on Linux. WSL2 works too. You’ll need Git, Make, CMake, Ninja, `pkg-config` and the `aarch64-linux-gnu` GCC and G++ cross-compilers.

Set `pulse` and `xr` below to your ARM64 development directories. The first needs `lib/pkgconfig/libpulse.pc` and the second needs the OpenXR headers and `lib/libopenxr_loader.so.1`. Use a fresh SDL checkout because the build script patches it to render directly to the OpenXR eye images.

```sh
pulse=/path/to/pulse-arm64
xr=/path/to/openxr-arm64
sdl="$PWD/../sdl-arm64"

git clone https://github.com/libsdl-org/SDL.git ../SDL
git -C ../SDL checkout --detach 4578269dbafef4b8bad41f42297d8516e5d1b223
PKG_CONFIG_PATH="$pulse/lib/pkgconfig" \
  bash scripts/build_frame_sdl.sh ../SDL ../sdl-build "$sdl"

make -j8 mercs-vr CC=aarch64-linux-gnu-gcc \
  SDL3_DIR="$sdl" OPENXR_DIR="$xr"

mkdir -p package
install -m755 mercs-vr package/mercs-vr
install -m755 scripts/launch_frame_vr.sh package/
cp -L "$sdl/lib/libSDL3.so.0" "$xr/lib/libopenxr_loader.so.1" package/
```

Include the SDL and OpenXR license files from your dependency checkouts in `package/`.

## Install on the Frame

Use `~/.local/share/mercs-frame-vr/` as the base directory. Copy the contents of `package/` into `app/` under that directory and keep the executable permissions.

Copy the full disc into `game/cd/`. Keep the [original folder layout](FOLDER_SETUP.md) so these files land here.

```text
game/cd/PRODUCT.INI
game/cd/MERCS/MW2.PRJ
```

Optional WAV tracks go in `game/music/`. If you already have a game folder, you can point `MERCS_GAME_DIR` at the folder containing `cd/`.

Add `app/launch_frame_vr.sh` to Steam as a non-Steam VR shortcut. Select the ARM64 Steam Linux Runtime 4 (`SteamLinuxRuntime_4-arm64`). Leave the launch options empty for Mission Select, or pass `BET1SCN1` to jump straight into a mission.

## First flight

Use the D-pad to choose a mission. Press A to read the briefing and A again to launch. Hold View on the left controller to recenter your seat.

| Control | In the cockpit |
| --- | --- |
| Left stick | Steer and change speed |
| Right stick | Turn the torso and aim up or down |
| Right grip in Hybrid mode | Hold and rotate your wrist to fine-tune your aim |
| Right / left trigger | Fire the selected weapon / weapon group |

Look down to see the live radar on the left panel. Press a key with the orange tip of your right index finger, then pull back to release it. You can also point at a key, hold the left grip and click the right trigger.

## Performance

I measured 120.00 stereo frames per second in `BET1SCN1` at 2064 × 2064 per eye with the Frame set to 120 Hz. That’s an eight-second average with scripted controller movement. Other missions and viewing angles can run differently.

[Frame controls and build notes](docs/STEAM_FRAME.md) · [Third-party notices](THIRD_PARTY.md)

Other Steam Frame ports · [31st Century Combat](https://github.com/astromaddie/MW2-Port-work) · [Ghost Bear’s Legacy](https://github.com/astromaddie/GBL-Port-work)
