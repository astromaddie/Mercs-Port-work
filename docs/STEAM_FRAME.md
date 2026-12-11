# Steam Frame VR missions

The Linux OpenXR build enters a retail DOS mission with headset tracking and Frame controller input. It draws the cockpit and world from each eye after one simulation update. The mission HUD and pause menu use a seated panel. The desktop build has the career shell.

## Build and install

Build with `make mercs-vr` using the SDL3 headers and library with SDL GPU OpenXR support, plus the OpenXR SDK and loader. On an ARM64 cross-build, point `SDL3_DIR` and `OPENXR_DIR` at the matching target prefixes and set `CC=aarch64-linux-gnu-gcc`. The VR target uses its own object directory. Use a fresh build tree when changing the target architecture.

Put `mercs-vr`, `scripts/launch_frame_vr.sh`, `libSDL3.so.0` and `libopenxr_loader.so.1` together on the Frame. Keep the retail disc files in `~/.local/share/mercs-frame-vr/game/cd/` following [FOLDER_SETUP.md](../FOLDER_SETUP.md). You can also set `MERCS_GAME_DIR` to a prepared game folder. The launcher writes its log and port configuration in `~/.local/share/mercs-frame-vr/`.

Register the launcher as a regular non-Steam VR shortcut using the ARM64 Steam Linux Runtime. The launcher opens `MCC4SCN1` by default. Pass a different scene code as the first launch argument to fly that mission.

## Frame controls

| Control | Action |
| --- | --- |
| Left stick | Throttle and turn |
| Right stick | Aim the torso |
| Right trigger / left trigger | Fire weapon / fire group |
| A / X | Jump jets / next weapon |
| Y / right bumper | Target at reticle / inspect target |
| Left bumper | Next weapon group |
| D-pad right / left / up | Next nav point / clear target / toggle objectives |
| Right menu | Open or close the pause menu |
| D-pad / A / B in the menu | Move or change a setting / select / back |
| Hold left View | Recenter the seated view |
