# WristDoom

**The classic open-source Doom engine on a round Wear OS watch.** The engine is [doomgeneric](https://github.com/ozkl/doomgeneric) built with the Android NDK; the game data is [Freedoom: Phase 1](https://freedoom.github.io), a free replacement for the original levels, art and sounds. Tilt the watch to walk, turn the crown to look around, tap to shoot.

[**⬇ Download APK**](https://github.com/iachimciucprojects-netizen/WristDoom/releases/latest/download/WristDoom-0.1.0.apk) · [**Install**](#install) · [**Report an issue**](https://github.com/iachimciucprojects-netizen/WristDoom/issues/new)

<p align="center">
  <img src="assets/screens.png" width="900" alt="Freedoom title screen, the first level, the automap and the menu on a TicWatch Pro 5">
</p>

From the same family as [WristEyes](https://github.com/iachimciucprojects-netizen/WristEyes), [Air Move](https://github.com/iachimciucprojects-netizen/AirMove), DropBuddy, FocusBuddy and AgentBuddy. Works fully offline, no account, no phone app. Built and tested on a TicWatch Pro 5 (Wear OS 4, 466×466).

## Controls

| On the watch | In the game | In the menu |
| --- | --- | --- |
| Tilt the top edge away / towards you | Walk forward / back | |
| Tilt the right / left edge down | Strafe right / left | |
| Turn the crown | Turn right / left | Move between items |
| Tap, or hold | Fire (hold for automatic weapons) | Select |
| Double tap | Use: open doors, press switches | Select |
| Swipe left / right | Previous / next weapon | Slider left / right |
| Swipe up | Automap on / off | Back to the previous menu |
| Swipe down | Open the menu | Close the menu ("no" in yes/no questions) |

- Tilt is measured from how you hold the watch when the game starts, resumes, or the menu closes, so any comfortable wrist angle is "standing still". There is a small dead zone of about 6°; full running speed is at about 25°.
- On the title screen, tap to open the menu and pick **New Game**. When you die, tap to restart the level.
- The watch buzzes when you are hit: the harder the hit, the longer the buzz.
- Sound effects play through the watch speaker. There is no music yet.
- Leave the game with the crown button. It pauses and continues where you were when you come back.

## How it works

- `app/src/main/cpp/doomgeneric/` is the doomgeneric engine with four small changes: analog movement and crown turning are added to the player's command each tic (`g_game.c`), quitting and fatal errors go back to the app instead of calling `exit()` (`i_system.c`), the SDL include is gone from `i_sound.c`, and the previous/next weapon keys are bound (`m_controls.c`).
- `wristdoom.c` is the platform layer: the clock (frozen while the app is paused), the key queue, gestures and the JNI entry points. A tap keeps its key down for two tics so Doom always sees it.
- `sound.c` mixes Doom's 8-bit sound effects into a mono AAudio stream.
- `MainActivity.kt` draws each 320×200 frame as a 4:3 picture whose corners touch the edge of the round screen, so nothing is cut off. It also reads the gravity sensor, the crown and the touch screen.
- `freedoom1.wad` ships in the APK and is copied to the app's storage on first launch. Saves and settings stay there too.

## Install

**Easiest:** [download WristDoom-0.1.0.apk](https://github.com/iachimciucprojects-netizen/WristDoom/releases/latest/download/WristDoom-0.1.0.apk) (30 MB, most of it is the Freedoom game data), turn on Wi-Fi debugging on the watch (Settings → Developer options) and run:

```sh
adb install -r WristDoom-0.1.0.apk
```

No computer? Install it from your phone with an app such as Wear Installer or Bugjaeger.

## Build

Needs the Android SDK with NDK 28.2 and CMake 3.22.1.

```bash
./gradlew assembleRelease
adb install -r app/build/outputs/apk/release/app-release.apk
```

The release build is signed with the local debug key, like the other apps in the family.

## Licenses

- WristDoom and the doomgeneric engine: GNU GPL v2, see [LICENSE](LICENSE).
- Freedoom game data: BSD-style license, see [licenses/FREEDOOM-COPYING.txt](licenses/FREEDOOM-COPYING.txt) and [licenses/FREEDOOM-CREDITS.txt](licenses/FREEDOOM-CREDITS.txt).

WristDoom is not affiliated with or endorsed by id Software or ZeniMax. It contains no commercial game data.
