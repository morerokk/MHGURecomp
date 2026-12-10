<p align="center"><a href="FAQ.md">English</a> · <a href="FAQ.es.md">Español</a> · <b>简体中文</b> · <a href="FAQ.ko.md">한국어</a></p>

# 常见问题

> 本文是[英文常见问题](FAQ.md)的翻译。如果两者内容不一致，以英文版为准。

## 如何把模拟器上的存档转移过来？

先运行一次 MHGURecomp，让它生成存档文件夹。存档文件夹应位于以下位置：
- **Windows：** `%AppData%/MHGURecomp/save/`
- **Linux：** `~/.local/share/MHGURecomp/save/`
	- 如果设置了 `$XDG_DATA_HOME`，则位于 `$XDG_DATA_HOME/MHGURecomp/save/`

把模拟器中的 `system` 和 `system_backup` 文件复制到这个文件夹中。

如果你想回到模拟器上玩，只需把这些存档复制回去即可。存档在 MHGURecomp 和模拟器之间可以互通，并且永远都会如此。

## 如何保持最新版本？

在 Windows 上可以用 `mhgurecomp-updater.exe` 启动游戏（Linux 上为 `mhgurecomp-updater`）。如果有可用的更新，游戏会自动更新；如果没有，就会直接启动游戏。你可以把它当作默认的启动快捷方式，也可以只是偶尔运行一下。

更新器完全支持手柄操作，所以比如在 Steam Deck 上，你可以把它设为默认的游戏启动方式。

在 Android 上，你需要下载并安装最新的 APK 来更新。

## 如何只和好友一起玩？

按 F1 打开设置菜单（手柄上按 `Start`+`Select`/`+`+`-`）。进入“网络”页并设置匹配密钥。请确保你和好友设置的是同一个匹配密钥，它相当于一个“密码”，这样你们就只能看到彼此。

另外，也可以由 1 名玩家转发端口来做主机。请查看“网络”设置。

## 我在玩 Android 版，但是屏幕上没有按键！怎么玩？

Android 版没有触屏操作。请使用手柄、虚拟手柄覆盖层应用，或者改用 [gu-native](https://github.com/khorne-hub/gu-native)。

Android 版面向的是 AYN Thor 之类的掌机、NVIDIA SHIELD 之类的 Android TV 设备，或者装有手柄配件的手机。如果你的掌机有双屏，还可以开启 MHXX 风格的第二屏幕。我没有时间和精力去支持触屏操作。

## 我能和使用模拟器的好友一起玩吗？

可以。F1 设置菜单中有[与模拟器跨平台联机](README.zh-CN.md#与模拟器跨平台联机实验性)功能，并内置了与模拟器兼容的服务器。

让一名 MHGURecomp 玩家架设对应类型的服务器，然后从模拟器加入即可。这需要主机设置端口转发，或使用 Radmin、tailscale 之类的虚拟局域网。

未经服务器架设者许可，请不要在公共模拟器服务器上游玩。

### 如何设置 Ryujinx 来和 MHGURecomp 玩家一起玩

Ryujinx 和 Ryubing 把这件事弄得非常麻烦：界面里无法设置 LDN 服务器，必须在 config.json 文件中设置。

**最好由 MHGURecomp 玩家做主机，并按以下步骤操作：**

- 获取你的公网 IP（例如通过 whatismyip.com）
- 确保默认端口（30456）的 TCP 和 UDP 都已转发到你的电脑
- 把这个 IP 地址和端口告诉你的好友
- 在“网络”设置（F1 菜单）中启用 `RyuServe`
- 在游戏中建立集会所

**Ryujinx 玩家需要按以下步骤操作：**

- 打开 `%AppData%/Roaming/Ryujinx/config.json`
- 找到 `"ldn_server": ""` 这一项
- 把它改成 `"ldn_server": "xxx.xxx.xxx.xxx:30456"`
- 在游戏中搜索集会所，应该就能找到 recomp 玩家的集会所并加入

## 我能和在 gu-native 上玩的好友一起玩吗？

可以，使用[与模拟器跨平台联机](README.zh-CN.md#与模拟器跨平台联机实验性)功能即可。

让一名 MHGURecomp 玩家架设 RyuServe，gu-native 玩家则通过 Ryujinx 跨平台联机加入。这需要主机设置端口转发，或使用 Radmin、tailscale 之类的虚拟局域网。

目前*无法*在默认的公共 LDN 服务器（非模拟器服务器）上与 gu-native 一起玩：它们是两个独立的项目，网络实现也不同。请不要尝试把 MHGURecomp 的默认服务器地址填进 gu-native，那样是行不通的。

## 听说游戏在高帧率下会出 bug。我应该把帧率锁在 30 FPS 吗？

不需要。recomp 已经内置了针对 GU 中这些问题的修复。帧率想开多高就开多高。

在模拟器上请使用 [High FPS Fixes](https://gamebanana.com/mods/739130) 模组，它修复的是同样的问题。

## 这能用于怪物猎人 XX 吗？/ これはMHXXでも使えますか？

[请改用 MHXX Recomp。/ 代わりにMHXXRecompを使用してください。](https://github.com/SDK1175/MHXXRecomp)

## 我的游戏崩溃了 / 我发现了一个 bug！

[提交 issue。](https://github.com/morerokk/MHGURecomp/issues/new/choose)请务必附上游戏文件夹中的 log.txt 文件。

## 功能建议可以提在哪里？

[提交 issue。](https://github.com/morerokk/MHGURecomp/issues/new/choose)

## 在哪里可以找到模组？

- GameBanana：https://gamebanana.com/mods/games/17088
- MHGURecomp-mods 仓库：https://github.com/Oddity-git/MHGURecomp-mods
- MHGU Mod Community Discord：https://discord.gg/mdNPWfKBXf
- 网上的其他各种来源

能在模拟器上使用的模组，在 MHGURecomp 上也能用。反过来也一样，几乎所有 MHGURecomp 模组也能在模拟器上使用。
