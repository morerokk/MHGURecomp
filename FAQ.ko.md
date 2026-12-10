<p align="center"><a href="FAQ.md">English</a> · <a href="FAQ.es.md">Español</a> · <a href="FAQ.zh-CN.md">简体中文</a> · <b>한국어</b></p>

# 자주 묻는 질문

> 이 문서는 [영어 FAQ](FAQ.md)의 번역본입니다. 내용이 서로 다르면 영어 원문이 우선합니다.

## 에뮬레이터의 세이브 데이터는 어떻게 옮기나요?

먼저 MHGURecomp를 한 번 실행해 세이브 폴더를 만드세요. 세이브 폴더는 다음 위치에 있습니다.
- **Windows:** `%AppData%/MHGURecomp/save/`
- **Linux:** `~/.local/share/MHGURecomp/save/`
	- `$XDG_DATA_HOME`이 설정되어 있으면 `$XDG_DATA_HOME/MHGURecomp/save/`에 있습니다

에뮬레이터에서 `system`과 `system_backup` 파일을 이 폴더로 복사하세요.

다시 에뮬레이터에서 플레이하고 싶다면 이 세이브 파일을 그대로 다시 복사하면 됩니다. 세이브 데이터는 MHGURecomp와 에뮬레이터 사이에서 서로 호환되며, 앞으로도 항상 그럴 것입니다.

## 업데이트는 어떻게 받나요?

Windows에서는 `mhgurecomp-updater.exe`(Linux에서는 `mhgurecomp-updater`)로 게임을 실행하면 됩니다. 업데이트가 있으면 게임이 업데이트되고, 없으면 자동으로 게임이 시작됩니다. 이것을 기본 실행 바로 가기로 써도 되고, 가끔씩만 실행해도 됩니다.

업데이터는 컨트롤러를 완전히 지원하므로, 예를 들어 Steam Deck에서 게임을 실행하는 기본 방법으로 설정해 둘 수 있습니다.

Android에서는 최신 APK를 다운로드해 설치해야 업데이트됩니다.

## 친구끼리만 플레이하려면 어떻게 하나요?

F1을 눌러 설정 메뉴를 여세요(컨트롤러에서는 `Start`+`Select`/`+`+`-`). `네트워크` 탭으로 가서 매치메이킹 키를 설정하세요. 본인과 친구들이 같은 매치메이킹 키를 설정해야 합니다. 이 키가 일종의 "비밀번호" 역할을 해서 서로만 볼 수 있게 됩니다.

또는 한 명이 포트를 포워딩해서 호스트를 맡을 수도 있습니다. 네트워크 설정을 확인하세요.

## Android 버전을 하고 있는데 버튼이 없어요! 어떻게 플레이하나요?

Android 버전에는 터치스크린 조작이 없습니다. 컨트롤러나 가상 컨트롤러 오버레이 앱을 사용하거나, 대신 [gu-native](https://github.com/khorne-hub/gu-native)를 사용해 보세요.

Android 버전은 AYN Thor 같은 휴대용 기기, NVIDIA SHIELD 같은 Android TV 기기, 또는 컨트롤러를 장착한 휴대폰을 대상으로 합니다. 듀얼 스크린 휴대용 기기라면 MHXX 스타일의 두 번째 화면도 켤 수 있습니다. 터치 조작까지 지원할 시간과 여력은 없습니다.

## 에뮬레이터로 플레이하는 친구와 같이 할 수 있나요?

네. F1 설정 메뉴에 [에뮬레이터 크로스플레이](README.ko.md#에뮬레이터와-크로스플레이-실험적) 기능이 있으며, 에뮬레이터와 호환되는 서버 호스팅이 내장되어 있습니다.

MHGURecomp 플레이어가 알맞은 종류의 서버를 호스팅하고, 에뮬레이터에서 그 서버에 접속하면 됩니다. 이를 위해 호스트는 포트 포워딩을 설정하거나 Radmin, tailscale 같은 가상 LAN을 사용해야 합니다.

서버를 호스팅하는 사람의 허락 없이 공개 에뮬레이터 서버에서 플레이하는 것은 피해 주세요.

### MHGURecomp 플레이어와 플레이하도록 Ryujinx 설정하기

Ryujinx와 Ryubing은 이걸 짜증 날 만큼 어렵게 만들어 놨습니다. UI에서 LDN 서버를 설정할 수 없어서 config.json 파일에서 직접 설정해야 합니다.

**가능하면 MHGURecomp 플레이어가 호스트를 맡고, 다음 단계를 따르세요.**

- 공인 IP를 확인하세요(예: whatismyip.com)
- 기본 포트(30456)가 TCP와 UDP 모두 내 PC로 포워딩되어 있는지 확인하세요
- 이 IP 주소와 포트를 친구들에게 알려 주세요
- 네트워크 설정(F1 메뉴)에서 `RyuServe`를 켜세요
- 게임 안에서 집회소를 만드세요

**Ryujinx 플레이어는 다음 단계를 따라야 합니다.**

- `%AppData%/Roaming/Ryujinx/config.json`을 여세요
- `"ldn_server": ""` 항목을 찾으세요
- 이를 `"ldn_server": "xxx.xxx.xxx.xxx:30456"`으로 바꾸세요
- 게임 안에서 집회소를 검색하면 리컴프 플레이어의 집회소를 찾아 들어갈 수 있습니다

## gu-native로 플레이하는 친구와 같이 할 수 있나요?

네, [에뮬레이터 크로스플레이](README.ko.md#에뮬레이터와-크로스플레이-실험적) 기능으로 가능합니다.

MHGURecomp 플레이어가 RyuServe를 호스팅하고, gu-native 플레이어는 Ryujinx 크로스플레이로 접속하면 됩니다. 이를 위해 호스트는 포트 포워딩을 설정하거나 Radmin, tailscale 같은 가상 LAN을 사용해야 합니다.

에뮬레이터용이 아닌 기본 공개 LDN 서버에서 gu-native와 함께 플레이하는 것은 현재 *불가능*합니다. 둘은 별개의 프로젝트이고 네트워크 방식도 다릅니다. MHGURecomp의 기본 서버 주소를 gu-native에 넣어 보려고 하지 마세요. 작동하지 않습니다.

## 프레임레이트가 높으면 게임에 버그가 생긴다고 들었어요. 30 FPS로 고정해야 하나요?

아니요. 리컴프에는 GU의 이런 문제에 대한 수정이 내장되어 있습니다. 원하는 만큼 높게 설정하세요.

에뮬레이터에서는 [High FPS Fixes](https://gamebanana.com/mods/739130) 모드를 사용하세요. 같은 문제를 수정해 줍니다.

## 몬스터 헌터 더블 크로스(MHXX)에서도 작동하나요? / これはMHXXでも使えますか？

[대신 MHXX Recomp를 사용하세요. / 代わりにMHXXRecompを使用してください。](https://github.com/SDK1175/MHXXRecomp)

## 게임이 튕겨요 / 버그를 발견했어요!

[이슈를 등록하세요.](https://github.com/morerokk/MHGURecomp/issues/new/choose) 게임 폴더에 있는 log.txt 파일을 꼭 첨부해 주세요.

## 기능 요청은 어디에 하나요?

[이슈를 등록하세요.](https://github.com/morerokk/MHGURecomp/issues/new/choose)

## 모드는 어디서 찾을 수 있나요?

- GameBanana: https://gamebanana.com/mods/games/17088
- MHGURecomp-mods 저장소: https://github.com/Oddity-git/MHGURecomp-mods
- MHGU Mod Community Discord: https://discord.gg/mdNPWfKBXf
- 그 밖의 여러 온라인 출처

에뮬레이터에서 작동하는 모드는 MHGURecomp에서도 작동합니다. 그 반대도 마찬가지로, 거의 모든 MHGURecomp 모드는 에뮬레이터에서도 작동합니다.
