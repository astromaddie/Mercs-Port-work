# Steam Frame VR missions

The Linux OpenXR build opens Mission Select. Choose an original DOS mission, read its briefing, and launch it from the same headset session. The cockpit and world are drawn from both eyes after one simulation update. The mission HUD and menus sit on a seated panel.

The selector checks the retail archive for launchable scenes. It keeps authored player mechs and uses a stock Stalker where a scene expects the shell to provide a roster. That roster lives in memory. The desktop career uses its own saves and equipment.

## Build and install

Build with `make mercs-vr` using SDL3 with SDL GPU OpenXR support, plus the OpenXR SDK and loader. On an ARM64 cross-build, point `SDL3_DIR` and `OPENXR_DIR` at the matching target prefixes and set `CC=aarch64-linux-gnu-gcc`. The VR target uses its own object directory. Use a fresh build tree when changing the target architecture.

For direct eye rendering on the Frame, build the bundled SDL patch with `bash scripts/build_frame_sdl.sh SDL_CHECKOUT BUILD_DIR INSTALL_PREFIX`. The script checks the pinned SDL revision before applying the patch and cross-compiles the runtime. Use this install prefix for SDL when building and packaging the game.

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
| Right Grip | Hold for motion aim in Hybrid, hold to reposition in Motion |
| Left Grip | Point at a panel to interact, or squeeze away from panels to stop in Persistent throttle mode |
| Left Stick Click | Turn the legs to match the torso |
| Right Stick Click | Center the torso and level the aim |
| B | Target the nearest enemy |
| D-Pad Down | Select the contact under the reticle |

In Mission Select, D-pad up and down moves a row and left and right moves a page. A opens the briefing, then launches it. You can also point at a row or button and pull the right trigger. B or a short View press goes back. The pause panel has Resume Mission, Restart Mission, Mission Select, Game Options and Pilot Controls.

### Pilot Controls

To leave a mission, touch **Mission Menu** beside the heat gauge on the centre Systems panel or press Right Menu. Choose **End Mission / Mission Select** to return to the mission list. B resumes play from pause.

The reticle uses the game's aim distance and a separate projection for each eye. It shrinks at long range and when you zoom. The zoom display follows the sight.

Open Pilot Controls in the pause menu. D-pad up and down choose a row, left and right change it, and B goes back. A or a trigger click on a row advances its value. I share the settings across all three games through SDL's preferences folder, normally `~/.local/share/MechWarrior/Frame/pilot.toml`.

Hybrid starts with stick aiming. Let go of the stick to keep the current angle. Hold the right grip and rotate your wrist for smaller adjustments. Release it to rest your hand. Motion reverses the grip behaviour so you can aim continuously. Classic keeps the original stick behaviour for this port. I set motion sensitivity to 75% and smoothing to 25 ms by default.

Direct throttle follows the stick. Persistent throttle holds speed demand when you let go. To reverse, pull back to zero, release the stick, then pull back again. Away from the panels, left grip cuts throttle, and the mech slows according to its usual handling.

I ran `cc -std=c99 -Isrc tests/test_xr_pilot.c -lm -o /tmp/test-pilot && /tmp/test-pilot` at simulated rates of 60, 90 and 120 Hz. A 20° wrist turn across the angle wrap with an 8° downward tilt requested 15° right and 6° down at each rate. The test also checks grip release, tracking loss, stick centering and the zero throttle detent.

### Cockpit buttons

Look down to see three panels fixed to the seat. Point the right controller at a button, hold the left grip, then click the right trigger. With persistent throttle, squeeze while pointing at the panel. Squeezing elsewhere keeps the brake engaged until release.

For direct touch, bring the right controller toward a key without squeezing the left grip. The contact point sits 10 cm ahead along the aim ray. Pull back before pressing again. Both triggers stop firing while you interact. Release them before returning to combat.

| Panel | Controls |
| --- | --- |
| Navigation | Change range, toggle the satellite map, advance to the next nav point, toggle autopilot or show objectives. |
| Systems | Read heat and power state, open Mission Menu, Status or Comms, and choose rows or Back. Hold Power or Override for 0.8 seconds. Hold Eject for 1.5 seconds. Moving off the key cancels a hold. |
| Fire Control | Cycle selects the next weapon. Group 1, 2 and 3 assign it to a group. Link switches between chain and group fire. Zoom shows a magnified view on the right panel. |

### Gloves and Radar

Both gloves follow the Frame controllers. The right index finger straightens near the console and while pointing with the grip. Push the orange fingertip into a key to press it. The left hand is visual only. Each sleeve runs from the tracked cuff to an estimated elbow below the seat view. When tracking drops, the affected hand disappears until tracking returns.

Navigation shows the contacts the HUD radar draws. Green circles are friendlies, red triangles are hostiles, white squares are neutral and amber diamonds are waypoints. White brackets mark the selection. I left space around the centre arrow so nearby contacts stay visible. The panel follows the HUD range and turns north-up on the satellite map. With no waypoint selected, the readout shows the contact count or Standby if the HUD supplied no radar. The HUD stays in place.

To rebuild the gloves, run `blender -b --factory-startup -P design/gloves.py -- /path/to/Mounted-Cockpit.blend src --mesh` from the MW2 Steam Frame checkout. Run `design/dashboard.py` with an output folder and no flags to make the Blender scene first. Copy `src/xr_gloves_mesh.h` to the other two games. Both gloves and sleeves use 3,304 triangles. Their vertices share the dashboard buffers. The renderer sends transforms and a finger bend value for each tracked hand.

I tested BET1SCN1 on Frame at 120 Hz with scripted controller poses. The eight-second window averaged 120.00 stereo frames per second at 2064 × 2064 per eye. The satellite map also averaged 120.00. In a separate stereo capture, I moved the right fingertip from 72 mm above Link to 3 mm below its rest position. Link toggled once, the key travelled 4.5 mm and the two nearby contacts stayed separate from the centre arrow. Both gloves disappeared on simulated tracking loss and returned when tracking resumed.

The side panels face inward by 29 degrees. The crossmember, canopy pillars and all 17 keys share one indexed mesh. I baked the shading into its vertices. The renderer draws the cockpit and HUD in each eye with a shared depth buffer. The keycaps move 4.5 mm while the contact planes stay at their rest positions. Both eyes use the same instrument texture. Zoom takes a crop of the left eye before either dashboard draws.

The generated headers ship with the source. To change the geometry, run `blender -b --factory-startup -P design/dashboard.py -- src --mesh` from the MW2 Steam Frame checkout with Blender 4.5. Copy `src/xr_dashboard_mesh.h` to the other two games. For shader changes, run `python3 scripts/bake_shaders.py` with `glslc` on PATH in each checkout.

Run `cc -std=c99 -Isrc tests/test_xr_console.c -lm -o /tmp/test-console && /tmp/test-console` to check presses and holds at 60, 90 and 120 Hz.

With the earlier flat panels, I tested BET1SCN1 with scripted controller poses and inputs. All 15 pointer clicks and one direct press registered. The run covered opening and closing the map, switching groups and entering and leaving Zoom. Physical reach, vibration and readability still need a wear test.

I ran the 3D dashboard through Steam at 120 Hz and 2064 × 2064 per eye. In BET1SCN1, the eight-second measurement window averaged 118.87 stereo frames per second across the front, side and rear views. The flat panels averaged 118.12 in a back-to-back run. The satellite map with the dashboard averaged 120.00. I checked the live displays in a separate capture build with readback enabled.

### Satellite map timing

The DOS satellite map now uses the cockpit's hardware clipping path in the OpenXR build. The overhead camera still uses the original orthographic projection and map palette. This avoids expanding each triangle into six vertices for software clipping.

I ran the cockpit timing check below with `MERCS_RADARMODE=2` through Steam at 120 Hz. OpenXR reported 2064 × 2064 per eye and the map stayed at 1024 × 768. From seconds 3 to 11, BET1SCN1 went from 40.00 to 120.00 fps. MED1SCN1 also ran at 120.00 fps. The 95th percentile for submission work was 2.50 ms in BET1SCN1 and 2.00 ms in MED1SCN1.

For a separate check I used the cockpit buttons in BET1SCN1 to open the map, zoom in twice, zoom out, close it, then open and close it again. The scripted run averaged 119.50 fps. I saw four 16.7 ms intervals back in the cockpit and none while the map was open.

## Menu and restart check

Launch the retail DOS build with `--vr-missions`. Open the first briefing and launch it, then pause and select Restart Mission. Open Mission Select and launch the second scene. Each launch should log the scene with a simulation clock of 0 ms. For unattended diagnostics set `MERCS_VR_SMOKE=1 MERCS_VR_MENU_SMOKE=1 MERCS_VR_PERF_ONLY=1` before launching this build. The scripted run makes the same transitions and logs the submitted stereo frames.

## Stereo render path

The Linux stereo shaders use hardware near-plane clipping. The desktop build keeps the original DOS span renderer. Regenerate the stereo SPIR-V with `python3 scripts/gen_shaders.py --xr-vulkan`.

On the Frame at 1728 Ã— 1728 and 72 Hz, a native OpenXR menu check completed mission launch, restart, and mission switching in one session. The steady BET1SCN1 run submitted 62 stereo frames over 12.11 seconds. A hardware-clipping prototype submitted 103 over 12.32 seconds at the same size. The capture comparison for the stereo shader split matched all 160,000 pixels per eye on the desktop smoke scene.

I ran the menu smoke check through Steam at 72 Hz and 1728 Ã— 1728 per eye. The menu reused its black eye images on 410 frames. The Turnip trace showed one render pass and one image copy on those menu frames, for the panel.

For cockpit timing, set `MERCS_VR=1 MERCS_VR_SMOKE=1 MERCS_VR_PERF_ONLY=1 MERCS_VR_PRACTICE=1` and launch `--mission BET1SCN1 --edition dos`. At the same display settings, two runs through Steam delivered 67.2 to 68.6 stereo frames per second from seconds 3 through 11. The timing log includes the actual submission rate and the p50 and p95 work for each stage.

The stereo DOS shaders now fix the existing subpixel mode at build time. I got 71.5 stereo frames per second in both 72 Hz runs of BET1SCN1 at 1728 × 1728 per eye. The two builds matched all 2,985,984 pixels per eye with the same fixed starting view.

I also tried separate backdrop and ground buffers for each eye in BET1SCN1. That cut the usual render pass count from nine to seven, but Turnip tiled more often. The application command buffer went from 14.39 ms to 16.58 ms at p95, and two runs fell to 68.2–68.5 stereo frames per second. I kept the faster buffer path.

The Frame renderer uses separate shaders for the DOS backdrop and nearest texture filtering. With the bundled SDL build, it can also render into the OpenXR eye images and skip two full-size copies. The original copy path still works with stock SDL or when a frame needs to sample an eye target. The Frame launcher defaults to Turnip's sysmem path.

I tested at 120 Hz and 1728 × 1728 per eye through the Steam shortcut, using the cockpit timing command above with BET1SCN1, BET2SCN1, and MED1SCN1. Over seconds 3 through 11 they submitted 119.75, 120.00, and 120.00 stereo frames per second. The previous build submitted 68.52 in BET1SCN1 at the same settings. Both fixed-start eye images matched the previous build across all 2,985,984 pixels per eye. The menu smoke run launched BET1SCN1, restarted it, then switched to BET2SCN1.

I also tried raising the eye size at 120 Hz through the same Steam shortcut. The installed renderer held 119.75 fps in BET1SCN1 and 120.00 fps in BET2SCN1 and MED1SCN1 at 1824 × 1824 per eye. BET1SCN1 delivered 119.00 fps at 1920 and 113.37 fps at 2160. The 2160 GPU trace showed the two world passes running longest in the rear cockpit view. That put the previous build's 120 Hz eye size at 1824.

The DOS ground now gets its own nearest-filtering shader in VR. It uses the same palette, lighting and shadows and has no fragment discards. It keeps depth writes off so terrain dips still draw over the ground. At 1968 × 1968 per eye and 120 Hz, the three cockpit checks reached 119.87, 120.00 and 120.00 fps. I compared both eyes at 2160 in fixed front and rear views and got identical pixels to the previous renderer.

I packed the resolved palette color alongside each LUMA index for the VR shader. The ground still follows the original index table when shadows overlap. At the new 2064 × 2064 setting and 120 Hz, BET1SCN1 reached 119.75 fps and BET2SCN1 and MED1SCN1 reached 120.00 fps. In a 36-second BET1SCN1 run with repeated head turns and firing, the steady 32-second window averaged 119.94 fps. The 2112 and 2160 runs missed more frames in the rear view, so I set the per-app override to 2064. Both eyes matched the previous renderer pixel for pixel at 2160 in the fixed front and rear captures.

I tried a separate shader for untextured DOS faces and deferred the first-corner read when the lighting could skip it. At 2160, submission work still took 9.50 ms at p95 in BET1SCN1. In the baseline trace, median application GPU time reached 9.28 ms in the last second of the rear view. I kept the installed renderer and the 2064 setting.

The bundled SDL build now loads the Frame's PulseAudio client. Point `PKG_CONFIG_PATH` at the ARM64 PulseAudio development prefix when running `scripts/build_frame_sdl.sh`. With the stereo playback stream open and the CD track and effects mixing, BET1SCN1 delivered 119.75 fps at 2064 per eye and 120 Hz, with 3.50 ms submission work at p95.
