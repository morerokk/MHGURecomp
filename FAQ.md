<p align="center"><b>English</b> · <a href="FAQ.es.md">Español</a> · <a href="FAQ.zh-CN.md">简体中文</a> · <a href="FAQ.ko.md">한국어</a></p>

# Frequently Asked Questions

## How do I transfer my savegames from an emulator?

Run MHGURecomp once to generate the save folder. You should have a save folder in the following location:
- **Windows:** `%AppData%/MHGURecomp/save/`
- **Linux:** `~/.local/share/MHGURecomp/save/`
	- If `$XDG_DATA_HOME` is set, they are in `$XDG_DATA_HOME/MHGURecomp/save/` instead

Copy the `system` and `system_backup` files from your emulator setup into this folder.

If you want to go back to playing on an emulator, simply copy these savegames back. Savegames are cross-compatible between MHGURecomp and emulators, and they always will be.

## How do I keep up with updates?

You can launch the game with `mhgurecomp-updater.exe` on Windows (or just `mhgurecomp-updater` on Linux). The game will update if one is available, if not, it will automatically start. You can use this as the default launch shortcut, or just run it occasionally.

The updater is fully controller-enabled, so you can set it as default way to launch the game on Steam Deck for example.

On Android, you will have to download the latest APK and install it to update.

## How do I play only with friends?

Press F1 to open the settings menu (or `Start`+`Select`/`+`+`-` on controller). Go to the `Network` tab and set a Matchmaking Key. Make sure you set the same matchmaking key between yourself and your friends, this will act as a "password" so you can only see each other.

Alternatively, you can have 1 player host by forwarding a port. Check the Network settings.

## I'm playing the Android version, but there are no buttons! How do I play the game?

There are no touchscreen controls for the Android version. Use a controller, a virtual controller overlay app, or try [gu-native](https://github.com/khorne-hub/gu-native) instead.

The Android version is aimed at handheld devices like the AYN Thor, Android TV devices like the NVIDIA SHIELD, or phones with controller attachments. If you have a dual-screen handheld, you can enable the MHXX-style second screen, too. I do not have the time or energy to support touch controls.

## Can I play with friends who are on an emulator?

Yes. There is [emulator crossplay](https://github.com/morerokk/MHGURecomp#crossplay-with-emulators-experimental) in the F1 settings menu, which comes with emulator-compatible server hosting built in.

Have an MHGURecomp player host the right kind of server, and join it from the emulator. This will require the host to setup port-forwarding, or use a Virtual LAN like Radmin or tailscale.

You should avoid playing on public emulator servers without permission from the person hosting said server.

### How to setup Ryujinx to play with MHGURecomp players

Ryujinx and Ryubing have made this irritatingly difficult, since you cannot configure an LDN server in the UI, you have to set it in the config.json file.

**The MHGURecomp player should ideally host, and follow these steps:**

- Obtain your public IP (such as from whatismyip.com)
- Make sure the default port (30456) is forwarded to your PC, both TCP and UDP
- Give this IP address and port to your friends
- Enable `RyuServe` in the Network settings (F1 menu)
- Host a hub ingame

**The Ryujinx players have to follow these steps:**

- Open `%AppData%/Roaming/Ryujinx/config.json`
- Find the `"ldn_server": ""` entry
- Change it to `"ldn_server": "xxx.xxx.xxx.xxx:30456"`
- Search Hubs ingame, you should be able to find the recomp player's hub and join it

## Can I play with friends who are playing on gu-native?

Yes, with the [emulator crossplay](https://github.com/morerokk/MHGURecomp#crossplay-with-emulators-experimental) feature.

Have an MHGURecomp player host RyuServe, and have the gu-native players join it via Ryujinx crossplay. This will require the host to setup port-forwarding, or use a Virtual LAN like Radmin or tailscale.

Playing on the non-emulator public default LDN server with gu-native is currently *not possible,* they are two separate projects and the networking is different. Please don't try to put MHGURecomp's default server address into gu-native, it won't work.

## I heard the game gets buggy at higher framerates. Should I lock my framerate to 30 FPS?

No. The recomp comes with fixes built-in for these issues in GU. Set it as high as you want.

Use the [High FPS Fixes](https://gamebanana.com/mods/739130) mod on emulators, it fixes the same issues.

## Does this work with Monster Hunter XX? / これはMHXXでも使えますか？

[Use the MHXX Recomp instead. / 代わりにMHXXRecompを使用してください。](https://github.com/SDK1175/MHXXRecomp)

## My game is crashing/I found a bug!

[Open an issue.](https://github.com/morerokk/MHGURecomp/issues/new/choose) Make sure to include a log.txt file from your game folder.

## Where can I put feature requests?

[Open an issue.](https://github.com/morerokk/MHGURecomp/issues/new/choose)

## Where can I find mods?

- GameBanana: https://gamebanana.com/mods/games/17088
- The MHGURecomp-mods repo: https://github.com/Oddity-git/MHGURecomp-mods
- MHGU Mod Community Discord: https://discord.gg/mdNPWfKBXf
- Various other sources online

Mods that work on emulators work on MHGURecomp, too. The same is also true the other way around, almost all MHGURecomp mods also work on emulators.
