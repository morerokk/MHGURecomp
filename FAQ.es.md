<p align="center"><a href="FAQ.md">English</a> · <b>Español</b> · <a href="FAQ.zh-CN.md">简体中文</a> · <a href="FAQ.ko.md">한국어</a></p>

# Preguntas frecuentes

> Esta es una traducción de las [preguntas frecuentes en inglés](FAQ.md). Si no coinciden, manda la versión en inglés.

## ¿Cómo paso mis partidas guardadas desde un emulador?

Inicia MHGURecomp una vez para que se cree la carpeta de guardado. Deberías tener una carpeta de guardado en esta
ubicación:
- **Windows:** `%AppData%/MHGURecomp/save/`
- **Linux:** `~/.local/share/MHGURecomp/save/`
	- Si `$XDG_DATA_HOME` está definida, está en `$XDG_DATA_HOME/MHGURecomp/save/`

Copia los archivos `system` y `system_backup` de tu emulador a esta carpeta.

Si quieres volver a jugar en un emulador, simplemente copia estas partidas de vuelta. Las partidas guardadas son
compatibles entre MHGURecomp y los emuladores, y siempre lo serán.

## ¿Cómo me mantengo al día con las actualizaciones?

Puedes iniciar el juego con `mhgurecomp-updater.exe` en Windows (o simplemente `mhgurecomp-updater` en Linux). Si hay
una actualización disponible, el juego se actualizará; si no, se iniciará automáticamente. Puedes usarlo como acceso
directo principal para iniciar el juego, o simplemente ejecutarlo de vez en cuando.

El actualizador funciona por completo con mando, así que, por ejemplo, puedes ponerlo como forma predeterminada de
iniciar el juego en Steam Deck.

En Android, para actualizar tendrás que descargar el APK más reciente e instalarlo.

## ¿Cómo juego solo con amigos?

Pulsa F1 para abrir el menú de ajustes (o `Start`+`Select`/`+`+`-` en el mando). Ve a la pestaña `Red` y pon una
clave de emparejamiento. Asegúrate de que tú y tus amigos usáis la misma clave: funciona como una "contraseña", de modo
que solo os veréis entre vosotros.

También puedes hacer que un jugador sea el anfitrión abriendo un puerto. Mira los ajustes de Red.

## Estoy jugando la versión de Android, ¡pero no hay botones! ¿Cómo juego?

La versión de Android no tiene controles táctiles. Usa un mando, una aplicación de mando virtual superpuesto, o prueba
[gu-native](https://github.com/khorne-hub/gu-native) en su lugar.

La versión de Android está pensada para dispositivos portátiles como la AYN Thor, dispositivos Android TV como la
NVIDIA SHIELD, o teléfonos con un mando acoplado. Si tienes una portátil de doble pantalla, también puedes activar la
segunda pantalla al estilo de MHXX. No tengo el tiempo ni la energía para dar soporte a controles táctiles.

## ¿Puedo jugar con amigos que usan un emulador?

Sí. Hay [juego cruzado con emuladores](README.es.md#juego-cruzado-con-emuladores-experimental) en el menú de ajustes
F1, que incluye servidores compatibles con emuladores ya integrados.

Haz que un jugador de MHGURecomp aloje el tipo de servidor adecuado y únete a él desde el emulador. Para ello, el
anfitrión tendrá que abrir puertos (port forwarding) o usar una LAN virtual como Radmin o tailscale.

Evita jugar en servidores públicos de emuladores sin el permiso de quien aloja ese servidor.

### Cómo configurar Ryujinx para jugar con jugadores de MHGURecomp

Ryujinx y Ryubing lo han puesto irritantemente difícil: no se puede configurar un servidor LDN desde la interfaz, hay
que ponerlo en el archivo config.json.

**Lo ideal es que el jugador de MHGURecomp sea el anfitrión y siga estos pasos:**

- Averigua tu IP pública (por ejemplo, en whatismyip.com)
- Asegúrate de que el puerto predeterminado (30456) está redirigido a tu PC, tanto TCP como UDP
- Pasa esta dirección IP y el puerto a tus amigos
- Activa `RyuServe` en los ajustes de Red (menú F1)
- Crea una sala en el juego

**Los jugadores de Ryujinx tienen que seguir estos pasos:**

- Abre `%AppData%/Roaming/Ryujinx/config.json`
- Busca la entrada `"ldn_server": ""`
- Cámbiala a `"ldn_server": "xxx.xxx.xxx.xxx:30456"`
- Busca salas en el juego: deberías poder encontrar la sala del jugador de la recomp y unirte

## ¿Puedo jugar con amigos que juegan en gu-native?

Sí, con la función de [juego cruzado con emuladores](README.es.md#juego-cruzado-con-emuladores-experimental).

Haz que un jugador de MHGURecomp aloje RyuServe, y que los jugadores de gu-native se unan mediante el juego cruzado de
Ryujinx. Para ello, el anfitrión tendrá que abrir puertos (port forwarding) o usar una LAN virtual como Radmin o
tailscale.

Ahora mismo *no es posible* jugar con gu-native en el servidor LDN público predeterminado (el que no es de
emuladores): son dos proyectos distintos y la red funciona de otra manera. Por favor, no intentes poner la dirección
del servidor predeterminado de MHGURecomp en gu-native, no funcionará.

## He oído que el juego da fallos a tasas de fotogramas altas. ¿Debería limitarlo a 30 FPS?

No. La recomp ya trae arreglos integrados para estos problemas de GU. Ponlo tan alto como quieras.

En emuladores, usa el mod [High FPS Fixes](https://gamebanana.com/mods/739130), que arregla los mismos problemas.

## ¿Funciona con Monster Hunter XX? / これはMHXXでも使えますか？

[Usa la MHXX Recomp en su lugar. / 代わりにMHXXRecompを使用してください。](https://github.com/SDK1175/MHXXRecomp)

## ¡Mi juego se cierra / he encontrado un error!

[Abre un issue.](https://github.com/morerokk/MHGURecomp/issues/new/choose) Asegúrate de incluir el archivo log.txt de
la carpeta del juego.

## ¿Dónde puedo pedir nuevas funciones?

[Abre un issue.](https://github.com/morerokk/MHGURecomp/issues/new/choose)

## ¿Dónde puedo encontrar mods?

- GameBanana: https://gamebanana.com/mods/games/17088
- El repositorio MHGURecomp-mods: https://github.com/Oddity-git/MHGURecomp-mods
- Discord de MHGU Mod Community: https://discord.gg/mdNPWfKBXf
- Otras fuentes en internet

Los mods que funcionan en emuladores también funcionan en MHGURecomp. Lo mismo ocurre a la inversa: casi todos los mods
de MHGURecomp funcionan también en emuladores.
