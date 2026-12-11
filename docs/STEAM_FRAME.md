# Steam Frame VR missions

The Linux OpenXR build opens Mission Select. Choose an original DOS mission, read its briefing, and launch it from the same headset session. The cockpit and world are drawn from both eyes after one simulation update. The mission HUD and menus sit on a seated panel.

The selector checks the retail archive for launchable scenes. It keeps authored player mechs and uses a stock Stalker where a scene expects the shell to provide a roster. That roster lives in memory. The desktop career uses its own saves and equipment.

## Build and install

Build with `make mercs-vr` using SDL3 with SDL GPU OpenXR support, plus the OpenXR SDK and loader. On an ARM64 cross-build, point `SDL3_DIR` and `OPENXR_DIR` at the matching target prefixes and set `CC=aarch64-linux-gnu-gcc`. The VR target uses its own object directory. Use a fresh build tree when changing the target architecture.

Put `mercs-vr`, `scripts/launch_frame_vr.sh`, `libSDL3.so.0` and `libopenxr_loader.so.1` together on the Frame. Keep the retail disc files in `~/.local/share/mercs-frame-vr/game/cd/` following [FOLDER_SETUP.md](../FOLDER_SETUP.md). The original WAV tracks go under `game/music/`. You can set `MERCS_GAME_DIR` to a prepared game folder. The launcher writes its log and configuration in `~/.local/share/mercs-frame-vr/`.

Register the launcher as a regular non-Steam VR shortcut using the ARM64 Steam Linux Runtime. Pass a scene code as its first launch argument to open a supported mission directly.

## Frame controls

| Control | Flight |
| --- | --- |
| Left Stick | Throttle and turn |
| Right Stick | Aim the torso |
| Right Trigger / Left Trigger | Fire weapon / fire group |
| A / X | Jump jets / next weapon |
| Y / D-Pad Left | Next target / previous target |
| Right Bumper / Left Bumper | Inspect target / next weapon group |
| D-Pad Right / Up | Next nav point / toggle objectives |
| Right Menu | Open or close the pause menu |
| Hold Left View | Recenter the seated view |

In Mission Select, D-pad up and down moves a row and left and right moves a page. A opens the briefing, then launches it. You can also point at a row or button and pull the right trigger. B or a short View press goes back. The pause panel has Resume Mission, Restart Mission, Mission Select, and Game Options.

## Menu and restart check

Launch the retail DOS build with `--vr-missions`. Open the first briefing and launch it, then pause and select Restart Mission. Open Mission Select and launch the second scene. Each launch should log the scene with a simulation clock of 0 ms. For unattended diagnostics set `MERCS_VR_SMOKE=1 MERCS_VR_MENU_SMOKE=1 MERCS_VR_PERF_ONLY=1` before launching this build. The scripted run makes the same transitions and logs the submitted stereo frames.

## Stereo render path

The Linux stereo shaders use hardware near-plane clipping. The desktop and flat-panel paths keep the original DOS span renderer. Regenerate the stereo SPIR-V with `python3 scripts/gen_shaders.py --xr-vulkan`.

On the Frame at 1728 Ã— 1728 and 72 Hz, a native OpenXR menu check completed mission launch, restart, and mission switching in one session. The steady BET1SCN1 run submitted 62 stereo frames over 12.11 seconds. A hardware-clipping prototype submitted 103 over 12.32 seconds at the same size. The capture comparison for the stereo shader split matched all 160,000 pixels per eye on the desktop smoke scene.

I ran the menu smoke check through Steam at 72 Hz and 1728 Ã— 1728 per eye. The menu reused its black eye images on 410 frames. The Turnip trace showed one render pass and one image copy on those menu frames, for the panel.

For cockpit timing, set `MERCS_VR=1 MERCS_VR_SMOKE=1 MERCS_VR_PERF_ONLY=1 MERCS_VR_PRACTICE=1` and launch `--mission BET1SCN1 --edition dos`. At the same display settings, two runs through Steam delivered 67.2 to 68.6 stereo frames per second from seconds 3 through 11. The timing log includes the actual submission rate and the p50 and p95 work for each stage.

The stereo DOS shaders now fix the existing subpixel mode at build time. I got 71.5 stereo frames per second in both 72 Hz runs of BET1SCN1 at 1728 × 1728 per eye. The two builds matched all 2,985,984 pixels per eye with the same fixed starting view.

I also tried separate backdrop and ground buffers for each eye in BET1SCN1. That cut the usual render pass count from nine to seven, but Turnip tiled more often. The application command buffer went from 14.39 ms to 16.58 ms at p95, and two runs fell to 68.2–68.5 stereo frames per second. I kept the faster buffer path.
