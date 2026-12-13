# MechWarrior 2: Mercenaries VR for Steam Frame

I adapted [BatMahn’s Mercs-Port](https://github.com/BatMahn/Mercs-Port) for seated VR. It runs directly on Steam Frame as a native ARM64 SteamOS app using OpenXR. You don’t need a PC to play.

Mission Select reads the playable DOS missions from your retail disc. You can fly them as practice sorties without touching your desktop career. If a mission needs a roster, I use a stock Stalker. Otherwise you get the mission’s own mech.

You’ll need your own copy of the original Mercenaries retail CD. The installer reads your files locally and sends them to your Frame over SSH.

## [Download the Steam Frame installer](https://github.com/astromaddie/Mercs-Port-work/releases/latest/download/Mercs-Steam-Frame.zip)

Extract `Mercs-Steam-Frame.zip` on your computer. You’ll need Python 3.9 or newer and the OpenSSH client. Check that `ssh steamos@HOSTNAME` works with your Frame’s address.

1. On Windows, double-click `Install.cmd`. On macOS or Linux, run `sh install.sh` in the extracted folder.
2. Enter the path to your game data. I use a ZIP with a single BIN/CUE pair. You can also choose the CUE beside its BIN, an ISO, an extracted disc or a game folder containing `cd/`.
3. Enter `steamos@HOSTNAME` or your SSH alias. Close any games on the Frame and confirm. The installer restarts Steam when it adds the shortcut. Updates keep your saves.

You can [check the download](https://github.com/astromaddie/Mercs-Port-work/releases/latest) with SHA-256. If you have several Steam profiles, see [the manual shortcut instructions](#install-on-the-frame).

## Mission Menu and sight

Touch **Mission Menu** beside the heat gauge on the centre Systems panel or press the right Menu button. Choose **End Mission / Mission Select** to leave the mission. Press B to resume.

The 0.1.1 sight uses the game’s aim distance and projects separately for each eye. It gets smaller at long range and when you zoom. The zoom display follows the sight.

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

Other Steam Frame ports · [31st Century Combat](https://github.com/astromaddie/MW2-Port-work) · [Ghost Bear’s Legacy](https://github.com/astromaddie/GBL-Port-work) · [MechWarrior 3](https://github.com/astromaddie/MechWarrior-3-VR-Steam-Frame) · [Pirate’s Moon](https://github.com/astromaddie/MechWarrior-3-Pirates-Moon-VR-Steam-Frame)

## Build the installer

The release ZIP includes `BUILD-METADATA.json` with the engine revision and hashes. Use the accompanying `SHA256SUMS` to check the download before extraction. On macOS run `shasum -a 256 -c SHA256SUMS` in the download folder.

On Ubuntu 24.04 or WSL2, start in a fresh clone of this repo. Set up SSH to the Frame and check that `ssh steamos@HOSTNAME` works. Replace `HOSTNAME` with your Frame’s address.

```sh
sudo apt install git curl make cmake ninja-build pkg-config python3 openssh-client \
  gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libvulkan-dev libwayland-dev
bash install.sh "/path/to/disc.cue" steamos@HOSTNAME
```

You can also pass a ZIP containing one BIN/CUE pair, an ISO, an extracted disc or a prepared game folder containing `cd/`. For mixed-mode discs use a single MODE1/2352 BIN and its CUE to keep the music. An ISO only has the data track.

The VR changes are already in this source tree. The script builds the mission executable in a temporary directory. It builds the patched SDL runtime and the OpenXR loader, then packages everything in `Install-Mercs-Frame.pyz`. Your original files stay untouched.

Close any games on the Frame before confirming. The installer checks the transfer before replacing the app. It keeps existing game files and saves. A new library entry needs a Steam restart. Existing shortcuts keep their settings. If you have several Steam profiles, use `--files-only` and follow the shortcut instructions under [Install on the Frame](#install-on-the-frame).

### Reuse the installer

Run `bash install.sh --build-only` to make the installer without connecting to a headset. You can move the resulting file to another computer with Python 3.9+ and OpenSSH. On Windows, use `py -3` in place of `python3`.

```sh
python3 Install-Mercs-Frame.pyz "/path/to/backup.zip" --check
python3 Install-Mercs-Frame.pyz "/path/to/backup.zip" steamos@HOSTNAME
```

The first command checks the installer and disc locally. The second asks before installing. For a disc image, allow about 2 GB of temporary space on your computer and 1 GB free on the Frame.

Run `bash install.sh --share` from a clean Git checkout to build the release ZIP. The packaging script checks the runtime file list and includes the dependency notices.

## Manual build

This repo contains the full port source. For the desktop game, see the [original README and credits](README.desktop.md).

```sh
git clone https://github.com/astromaddie/Mercs-Port-work.git mercs-frame
cd mercs-frame
```

### Build for Steam Frame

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

sed -i "s|^prefix=.*|prefix=$sdl|" "$sdl/lib/pkgconfig/sdl3.pc"
make -j8 mercs-vr CC=aarch64-linux-gnu-gcc \
  SDL3_DIR="$sdl" OPENXR_DIR="$xr"

mkdir -p package
install -m755 mercs-vr package/mercs-vr
install -m755 scripts/launch_frame_vr.sh package/
cp -L "$sdl/lib/libSDL3.so.0" "$xr/lib/libopenxr_loader.so.1" package/
```

Include the SDL and OpenXR license files from your dependency checkouts in `package/`.

### Install on the Frame

Use `~/.local/share/mercs-frame-vr/` as the base directory. Copy the contents of `package/` into `app/` under that directory and keep the executable permissions.

Copy the full disc into `game/cd/`. Keep the [original folder layout](FOLDER_SETUP.md) so these files land here.

```text
game/cd/PRODUCT.INI
game/cd/MERCS/MW2.PRJ
```

Optional WAV tracks go in `game/music/`. If you already have a game folder, you can point `MERCS_GAME_DIR` at the folder containing `cd/`.

Add `app/launch_frame_vr.sh` to Steam as a non-Steam VR shortcut. Select the ARM64 Steam Linux Runtime 4 (`SteamLinuxRuntime_4-arm64`). Leave the launch options empty for Mission Select, or pass `BET1SCN1` to jump straight into a mission.
