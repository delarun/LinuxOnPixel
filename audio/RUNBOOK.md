# Звук Pixel 10a (stallion) под нашим Arch: диагноз и пошаговый план

Составлено 21.12.2026 на ПК, без телефона. Ни один шаг ниже на телефоне ещё не выполнялся. Цель: (a) музыка и системные звуки из сеанса Plasma Mobile через динамики телефона на безопасной громкости, микрофон; (b) звук звонка по коммутации каналов, сначала громкая связь.

Сокращения путей:

- `KSRC` = `build/cache/ubuntu-mobile/kernel/sources` (ядро `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89`, только чтение), `KCFG` = `build/cache/ubuntu-mobile/kernel/out-stallion/.config`;
- `PORT` = `build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a` (порт omamobile для 10a, только чтение);
- `PXL` = `upstream/pixelinux`; `OMA` = `upstream/omamobile` (свежий omamobile);
- `SIT` = `packages/modem-sit` (наш форк клиента модема);
- `STAGE` = `audio/stage` (дерево от `/`), список файлов: `audio/stage-manifest.tsv`;
- «тел.» = команда на телефоне от root (`tools/pixel-ssh`), «ПК» = команда на ПК из корня проекта.

---

## 1. Почему `snd_soc_dai_startup()` на `tasdev_codec` даёт −22

**Коротко: у обоих усилителей TAS2572 не загружен файл регистрового профиля (RCA). Ядро просит `Top-tas2572RCA1.bin` и `Bottom-tas2572RCA1.bin`, на телефоне таких файлов нет, а файлы linux-firmware в Arch сжаты zstd, которые наше ядро читать не умеет. Пока профиль не разобран, драйвер отказывает в старте DAI с −EINVAL.**

Цепочка по коду:

1. sitd ставит маршрут звонка (`TDM_0_RX Mixer EP5` = 1, `SIT/lib/voice_audio.py:60-72`) и открывает PCM 4, EP5 playback (`SIT/lib/voice_audio.py:285-291`). Открытие front end DPCM стартует подключённый back end `TDM_0_RX` (`KSRC/sound/soc/soc-pcm.c:2073-2080` → `dpcm_be_dai_startup`, `:1806`), а его кодеки по дереву устройства — два TAS2572 (`KSRC/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dts:563-574`).
2. `snd_soc_dai_startup()` (`KSRC/sound/soc/soc-dai.c:612-628`) зовёт `tasdevice_startup()` (`KSRC/sound/soc/codecs/tas2781-i2c.c:2123-2136`): 0 только при `fw_state` = `TASDEVICE_RCA_FW_OK` или `TASDEVICE_DSP_FW_ALL_OK`, иначе `-EINVAL`. Отсюда «ASoC error (-22): at snd_soc_dai_startup() on tasdev_codec» и «voice PCM open failed: -22».
3. `RCA_FW_OK` ставит только `tasdevice_fw_ready()` после успешного разбора RCA (`tas2781-i2c.c:1775-1789`; для TAS2572 DSP-прошивка не нужна, `:1790-1801`). Если файла нет, загрузчик отдаёт `fmw = NULL`, `tasdevice_rca_parser()` пишет «Failed to read %s» и ставит `TASDEVICE_DSP_FW_FAIL` (`KSRC/sound/soc/codecs/tas2781-fmwlib.c:318-323`). Повторной попытки нет.
4. Имя файла: `tascodec_init()` собирает `"%s-%sRCA%d.bin"` из префикса, имени устройства и числа устройств в узле (`KSRC/sound/soc/codecs/tas2781-comlib-i2c.c:348-354`) и зовёт `request_firmware_nowait()` (`:357-359`). Префикс — `sound-name-prefix` узла: «Top» для 0x48 и «Bottom» для 0x49 (`zumapro-stallion.dts:1092-1121`, строки 1097 и 1112), берётся в `tasdevice_codec_probe()` (`tas2781-i2c.c:2271-2272`); имя устройства — `"tas2572"` из таблицы id (`tas2781-i2c.c:112,137,2391`); в узле одно устройство → `1`. Итого **`Top-tas2572RCA1.bin`** и **`Bottom-tas2572RCA1.bin`**.
5. Когда: запрос идёт из `probe` компонента, то есть в момент, когда карта AoC собирается (после `systemctl start omamobile-stallion-aoc`, который последним грузит `snd_soc_tas2781_i2c`, `PORT/packages/omamobile-device-stallion/bin/omamobile-stallion-aoc-start:123-125`). Корень к этому времени смонтирован.
6. Где ищет: `firmware_class.path`, `/lib/firmware/updates/<release>`, `/lib/firmware/updates`, `/lib/firmware/<release>`, `/lib/firmware` (`KSRC/drivers/base/firmware_loader/main.c:472-478`). Запасного пути через sysfs нет (`KCFG:2073`, `FW_LOADER_USER_HELPER_FALLBACK` выключен). **`CONFIG_FW_LOADER_COMPRESS` выключен (`KCFG:2074`)**: файлы `.zst`/`.xz` ядро не видит.
7. Откуда должен быть файл. Не из `TAS2XXX*.bin`: это файлы HDA-варианта tas2781 для ноутбуков (имя по PCI SSID), к TAS2572 на I²C не относятся. Не из заводского образа: сток использует свой драйвер TI с `vendor/firmware/tismartpa_driver_tuning.bin` (23166 байт) и элементами `TAS25XX …` (`vendor/etc/audio/config/mixer_paths.xml:53-61`), формат другой (`PORT/tools/extract-vendor-firmware:88-90`). Нужны файлы linux-firmware `ti/audio/tas257x/tas2572-1-1amp-reg.bin` (верхний, моно левый канал) и `tas2572-2-1amp-reg.bin` (нижний, моно правый): так делает пакет порта (`PORT/packages/omamobile-device-stallion/install:25-29`, `README.md:87-95`; почему пара — `PORT/device/stallion/BRINGUP-M2.md:309`), и так же pixelinux, у которого динамики на этом телефоне играли, только не ссылками, а настоящими файлами в `/usr/lib/firmware/updates` с проверкой хэшей (`PXL/devices/stallion/audio/install-speaker:12-13`, `firmware.sha256`, `README.md:18-19`).
8. У нас: ни модемный stage, ни что-либо ещё эти имена не ставит, пакета `omamobile-device-stallion` на телефоне нет. Даже если `linux-firmware-ti` стоит, его файлы — `tas2572-*.bin.zst` (на ПК: `pacman -Qo` → `linux-firmware-ti 1:20261019-1`), а ссылки порта ведут на несжатые имена: в нашем ядре они не сработали бы.

Ожидаемые строки в журнале ядра (проверить в S0): `tasdev-codec 6-0048: Direct firmware load for Top-tas2572RCA1.bin failed with error -2` (`firmware_loader/main.c:893-896`) и `tasdev-codec 6-0048: Failed to read Top-tas2572RCA1.bin` (`tas2781-fmwlib.c:319`), то же для `6-0049` / `Bottom`.

То же самое ломает и музыку: PipeWire открывает EP6 (PCM 5), его back end тот же `TDM_0_RX` → тот же −22. Плюс на телефоне нет профиля UCM для карты, поэтому PipeWire и не видит годного выхода.

Что у авторов порта ещё было, и что у нас уже есть в ядре: слоты обратной связи усилителей (`ti,vmon/imon/vbat-slot-no`), `ti,tx-offset = 0` и `ti,sdout-shared` (`zumapro-stallion.dts:1098-1104,1113-1119`; драйвер `tas2781-i2c.c:1899-2025`; без этого защита AoC держала динамики на 22 дБ тише, `BRINGUP-M2.md:375-376`), повторная постановка в очередь начала потока (`KSRC/drivers/soc/google/aoc/alsa/aoc_alsa_pcm.c:724-797`, по совместимой строке `aoc_alsa_card.c:2033`; без неё первый звук терялся, `BRINGUP-M2.md:307-308`). Ядро менять не нужно.

---

## 2. Что подготовлено на ПК

| Что | Где |
| --- | --- |
| Сборка stage, повторяемая | `audio/build-stage` (без root и телефона): `install` пакета omamobile-audio 0.5.21 как есть (его `package()`), звуковые строки `install` omamobile-device-stallion 0.1.15, свои файлы из `audio/files/stage`, проверка пересечений с `modem/stage-manifest.tsv` (пересечений нет), манифест |
| Профили усилителей | `STAGE/usr/lib/firmware/updates/Top-tas2572RCA1.bin` (= `tas2572-1-1amp-reg.bin`, 3844 байта, sha256 `1d05bb70…`) и `Bottom-tas2572RCA1.bin` (= `tas2572-2-1amp-reg.bin`, 3440, `b569316a…`): распакованы из `linux-firmware-ti 1:20261019-1`, хэши совпали с `PXL/devices/stallion/audio/firmware.sha256`; заголовок RCA проверен (размер, версия 0x105, ndev 1 — как требует `tas2781-fmwlib.c:328-366`). Лицензия TI TSPA, распространять можно (`STAGE/usr/share/licenses/linuxonpixel-audio/`). Исходники: `audio/files/firmware/` |
| UCM, WirePlumber | из omamobile-audio: `conf.d/aoc-snd-card/google,stallion-aoc-snd-card.conf` → глагол `Google/tegu/HiFi.conf` (TDM 0 Four/S32_LE/48k, EP6 → TDM 0, микрофоны 0 и 1, EP1), `56-omamobile-stallion-aoc.conf` (потолок −10 дБ, без mmap, периоды 960×4) |
| Настройка защиты динамиков в AoC (по желанию) | `omamobile-stallion-speaker-tuning.service` из пакета устройства, исходник `STAGE/usr/share/linuxonpixel/audio/src/stallion-speaker-tuning.c` и сборщик `STAGE/usr/lib/linuxonpixel/audio/build-speaker-tuning` (собирает на телефоне: `cc -O2 -Wall -Wextra -Werror`). На ПК исходник собран gcc x86_64 без предупреждений, `--check` на файле `ti_sp_tuning-stallion.bin` дал 2×2412 байт, ключи 18/19/20/25/17. Файл настройки `ti_sp_tuning-stallion.bin` (уже на телефоне, тот же sha256 `3ac00be5…`, совпадает с `vendor.img:/firmware/ti_sp_tuning.bin`) тоже в stage, но в git не идёт (`audio/.gitignore`) |
| Свои помощники | `STAGE/usr/lib/linuxonpixel/audio/stallion-audio-check` (проверка только на чтение: карта, оба профиля, запрещённые маршруты) и юнит `linuxonpixel-stallion-audio-check.service`; `make-test-tone` (тон WAV, отказывает выше −20 dBFS и длиннее 3 с) |
| Патч клиента модема | `audio/files/voice_audio-stallion.patch` (раздел 6), не применён |

В stage также лежат файлы omamobile-audio для других телефонов (7 Pro, 9a, 6 Pro, 8 Pro): на 10a они ничего не делают, ни один юнит не включается (колонка «on stallion» в манифесте). Фильтр громкости `60-omamobile-speaker-loudness.conf` нацелен только на карту 7 Pro и без `swh-plugins` вообще не грузится (`nofail`); `swh-plugins` не ставим.

Не включено в stage: `omamobile-stallion-aoc-start`, `omamobile-stallion-aoc.service`, `omamobile-aoc.service` (ставит модемный stage), `modprobe.d/omamobile-stallion-aoc.conf` (лежит в `modem/stage-optional/aoc-blacklist`), ссылки `multi-user.target.wants` (ничего не включаем), ссылки `/usr/lib/firmware/{Top,Bottom}-tas2572RCA1.bin` порта (вместо них несжатые файлы в `updates/`, которые всё равно выигрывают по порядку поиска).

---

## 3. Правила безопасности и как они выполняются

| Правило (источник) | Как у нас |
| --- | --- |
| Громкость динамиков не выше потолка: у 10a нет проверенной защиты с собственной калибровкой телефона, поэтому выход ограничен примерно −10 дБ (`PORT/packages/omamobile-audio/wireplumber/56-omamobile-stallion-aoc.conf:27-36`; `PORT/AGENTS.md:190`; `BRINGUP-M2.md:312,356`) | `channelmix.max-volume = 0.562` в правиле WirePlumber только для этой карты; программная громкость (`api.alsa.soft-mixer = true`), аппаратные регуляторы усилителей PipeWire не трогает. **Не менять это правило, не ставить свои правила с большим значением, не крутить `… Speaker Analog/Digital Volume` руками.** `stallion-audio-check` предупреждает, если правила нет |
| Прямой ALSA (`aplay hw:`) идёт мимо PipeWire и его потолка | Только тоны из `make-test-tone` (отказывает выше −20 dBFS и длиннее 3 с, плавное начало и конец) и всегда под `timeout 10`. Произвольные файлы через `aplay hw:`/`plughw:` не играть |
| Звонок идёт мимо PipeWire; `Voice Call Rx Volume` в драйвере пустышка (`OMA/device/tegu/TELEPHONY-PLAN.md:51-55`) | Цифровая громкость обоих TAS2572 ставится −20 дБ (индекс 180) после старта PCM и читается обратно до снятия `Incall Sink Mute` (`SIT/lib/voice_audio.py:56-58,271-306`); не совпало — звук отклоняется, вызов идёт без звука. Первый звонок: телефон не у уха (верхний динамик — он же разговорный) |
| Никогда не маршрутизировать `TDM_0_TX` в захват точки входа (`EPn TX Mixer TDM_0_TX`): сторожевой таймер AoC, звук пропадает до перезагрузки (`PORT/AGENTS.md:188`) | Ни UCM, ни маршрут звонка их не трогают; `stallion-audio-check` проверяет `EP1-6/VOIP/HIFI TX Mixer TDM_0_TX` и даёт FAIL, если какой-то включён |
| Модули AoC никогда не выгружать (`rmmod`), AoC стартует один раз за загрузку и только через юнит (`PORT/AGENTS.md:179-181`) | Профили усилителей подхватываются только перезагрузкой (S3), не перепривязкой `tas2781` (она разбирает карту AoC — тот путь, на котором было oops). Старт только `systemctl start omamobile-stallion-aoc`; скрипт сам отказывается грузить прошивку второй раз (`omamobile-stallion-aoc-start:59-68`) |
| TDM 0 в формате стока (Four, S32_LE, SR_48K) до воспроизведения; маршруты DPCM до того, как PipeWire откроет PCM (`PORT/AGENTS.md:185-186`) | Делает `EnableSequence` глагола HiFi (`PORT/packages/omamobile-audio/ucm2/Google/tegu/HiFi.conf:26-45`); в S4 перед `aplay` сначала `alsaucm set _verb HiFi` и проверка элементов |
| Список микрофонов только `0,1,-1,-1`: чужой список (как у 7 Pro `0,3,2`) роняет AoC до перезагрузки (`HiFi.conf:12-15`) | UCM и маршрут звонка ставят ровно `0,1,-1,-1`; руками не менять |
| Не читать целиком `regmap`/`registers` усилителей и не писать в них по I²C во время воспроизведения (`PORT/AGENTS.md:187`, правило для CS35L41, держим и для TAS2572) | Ни один наш скрипт не читает регистры усилителя; `stallion-audio-check` смотрит только список элементов и маршруты AoC. Нужна диагностика — отдельный шаг с разрешения |
| Защита в AoC без настройки работает на умолчаниях TI (режим 0) — считать динамики незащищёнными; с `stallion-speaker-tuning` защита следит за катушками, но калибровка — стоковая по умолчанию (5,815 и 6,88 Ом), не своя телефона (`BRINGUP-M2.md:373-396`; `PORT/packages/omamobile-device-stallion/README.md:32`) | Настройка — отдельный шаг S6 (по флагу `/etc/omamobile/speaker-tuning-enable`). До неё — без долгой громкой музыки |
| Файлы Google не публиковать | `audio/.gitignore` закрывает `ti_sp_tuning-stallion.bin`; профили TAS2572 — из linux-firmware, их можно |

Общие признаки «стоп» на любом шаге: `Oops`, `BUG:`, `WARNING:` в журнале ядра; строки UFS (`link startup failed|Host init failed|I/O error`); AoC offline/watchdog/crash или ответы −517; звук громче ожидаемого, хрип, треск, щелчки; нагрев корпуса у динамиков. Экстренно: `Ctrl-C` на `aplay`; `U wpctl set-mute @DEFAULT_AUDIO_SINK@ 1`; в звонке `omamobile-sit hangup` или `amixer -c $N cset name='Incall Sink Mute' 1`.

---

## 4. Порядок на телефоне

Во всех блоках «тел.» сначала:

```sh
N=$(awk '/^ *[0-9]+ \[/ && $NF == "google,stallion-aoc-snd-card" {print $1; exit}' /proc/asound/cards)
U() { local u; u=$(id -u alarm); runuser -u alarm -- env XDG_RUNTIME_DIR=/run/user/$u DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$u/bus "$@"; }
```

Журнал ядра всё время пишется на ПК (отдельный терминал):

```sh
mkdir -p audio/logs && tools/pixel-ssh 'journalctl -kf -o short-monotonic' | tee audio/logs/phone-kmsg-$(date +%Y%m%d-%H%M).log
```

### S0. Подтвердить диагноз (только чтение). Риск: нет.

Если AoC в этой загрузке ещё не стартовал: сначала `systemctl start omamobile-stallion-aoc`, потом заново `N=…` из начала раздела.

тел.:
```sh
uname -r
systemctl is-active omamobile-stallion-aoc; cat /proc/asound/cards
journalctl -k -b -o cat | grep -E 'tas2572RCA|tasdev|Direct firmware load for (Top|Bottom)'
amixer -c $N controls | grep -c 'Speaker Profile Id'
ls -l /usr/lib/firmware/updates/ /usr/lib/firmware/ti/audio/tas257x/ 2>&1 | grep -iE 'tas25|ti_sp|aoc|No such'
ls -l /usr/lib/modprobe.d/omamobile-stallion-aoc.conf
lsmod | grep -E '^(aoc_alsa_dev|snd_soc_tas2781_i2c) '
pacman -Q alsa-lib alsa-ucm-conf alsa-utils pipewire pipewire-pulse pipewire-alsa wireplumber python gcc plasma-pa 2>&1
```
Ожидание: ядро `…pocket-1d246ceddf89`; AoC `active`, карта есть; строки «Direct firmware load for Top-tas2572RCA1.bin failed with error -2» и «Failed to read Top-tas2572RCA1.bin» (и Bottom); `Speaker Profile Id` — 0; в `updates/` нет `*-tas2572RCA1.bin`.
Проходит: всё так — причина подтверждена, дальше S1.
Стоп: профили есть (`Speaker Profile Id` = 2) или строк про RCA нет, а −22 есть → причина другая, дальше не идти, прислать вывод и `journalctl -k -b | grep -iE 'tas|aoc' | tail -50`.

### S1. Пакеты. Риск: нет.

тел.: `pacman -S --needed alsa-ucm-conf alsa-utils pipewire pipewire-pulse pipewire-alsa wireplumber python gcc` (список и зачем — раздел 7). Проходит: без ошибок. Откат: не нужен.

### S2. Поставить файлы. Риск: низкий (без перезагрузки ничего не меняется в работающем звуке).

ПК:
```sh
audio/build-stage
tar -C audio/stage --owner=0 --group=0 --numeric-owner -cf - . |
  tools/pixel-ssh 'tar -C / --no-overwrite-dir -xpf - && systemctl daemon-reload && udevadm control --reload'
```
тел.:
```sh
sha256sum /usr/lib/firmware/updates/{Top,Bottom}-tas2572RCA1.bin
#  1d05bb70d14d62d5cf96099737ffe6421458111fa8498f19bb560db5b756aed5  …/Top-tas2572RCA1.bin
#  b569316a8f513d1274260a2736e34cc123151c436ec39b88320ae7985c239dc1  …/Bottom-tas2572RCA1.bin
/usr/lib/linuxonpixel/audio/build-speaker-tuning     # собрать утилиту настройки (только --check, в AoC ничего не шлёт)
U systemctl --user restart wireplumber               # потолок загружен до появления выхода
```
Ожидание: хэши совпали; сборщик печатает «tuning channel 0: key 18, 2412 bytes … library mode: key 17, 2» и «installed /usr/bin/stallion-speaker-tuning».
Стоп: хэш не тот, ошибки компиляции.
Откат (ПК; `ti_sp_tuning-stallion.bin` не удалять — он был на телефоне раньше):
```sh
awk -F'\t' 'NR>1 && $2=="file" && $1 !~ /ti_sp_tuning/ {print $1}' audio/stage-manifest.tsv |
  tools/pixel-ssh 'xargs rm -f -- && rm -f /usr/bin/stallion-speaker-tuning && systemctl daemon-reload'
```

### S3. Перезагрузка, старт AoC, проверка профилей. Риск: низкий.

Профиль запрашивается один раз, когда собирается карта, поэтому нужна перезагрузка (перезагружает владелец). Перепривязку `tas2781` или `rmmod` не делать (раздел 3).

тел. после загрузки:
```sh
systemctl start omamobile-stallion-aoc
N=$(awk '/^ *[0-9]+ \[/ && $NF == "google,stallion-aoc-snd-card" {print $1; exit}' /proc/asound/cards)   # карта появилась только сейчас
journalctl -b -u omamobile-stallion-aoc -o cat | tail -3
/usr/lib/linuxonpixel/audio/stallion-audio-check
journalctl -k -b -o cat | grep -E 'tas2572RCA|Direct firmware load for (Top|Bottom)|tasdev'
amixer -c $N controls | grep -E "(Top|Bottom) Speaker (Profile Id|Digital Volume|Analog Volume)"
```
Ожидание: «up: Services : 94»; проверка печатает «TAS2572 register profiles loaded», «no entry-point capture of TDM_0_TX», «ok»; строк «Direct firmware load … failed» и «Failed to read» нет; элементы `Top/Bottom Speaker Profile Id` есть.
Стоп: FAIL проверки (она пишет, какой файл и почему), метка `/var/lib/omamobile/stallion-aoc-started` осталась, oops, строка UFS.
Откат: `systemctl mask omamobile-stallion-aoc` и перезагрузка (`PORT/device/stallion/BRINGUP-M2.md:110`); снять — `systemctl unmask`.

### S4. Первый тихий тон напрямую через ALSA, без PipeWire. Риск: низкий. Владелец рядом с телефоном.

тел.:
```sh
U systemctl --user stop pipewire-pulse.socket pipewire.socket pipewire-pulse.service pipewire.service wireplumber.service
for p in /proc/[0-9]*; do ls -l $p/fd 2>/dev/null | grep -q "/dev/snd/pcmC${N}" && echo "busy: ${p#/proc/} $(cat $p/comm)"; done
grep -H '^id' /proc/asound/card$N/pcm5p/info /proc/asound/card$N/pcm8c/info   # EP6 playback, EP1 capture
alsaucm -c hw:$N list _verbs; alsaucm -c hw:$N list _devices/HiFi
alsaucm -c hw:$N set _verb HiFi
for c in 'TDM_0_RX Chan' 'TDM_0_RX Format' 'TDM_0_RX Mixer EP6' 'BUILDIN MIC ID CAPTURE LIST' 'EP1 TX Mixer INTERNAL_MIC_TX'; do
  printf '%s: ' "$c"; amixer -c $N cget "name=$c" | sed -n 's/^ *: values=//p'; done
T=/usr/lib/linuxonpixel/audio/make-test-tone
$T /tmp/t30.wav --dbfs -30; $T /tmp/t30l.wav --dbfs -30 --channel left; $T /tmp/t30r.wav --dbfs -30 --channel right
timeout 10 aplay -D plughw:$N,5 /tmp/t30.wav
```
Ожидание: занятых PCM нет; `pcm5p` = «EP6 playback», `pcm8c` = «EP1 capture»; глагол `HiFi`, устройства `Speaker`, `Mic`; элементы: `Four`, `S32_LE`, `on`, `0,1,-1,-1`, `on` (если после выхода `alsaucm` маршрут сброшен — поставить те же значения `amixer -c $N cset` по `HiFi.conf:28-44`); `aplay` выходит с кодом 0 примерно за 1,5 с, тихий тон 440 Гц из обоих динамиков.
Дальше по одному: `t30l` (только верхний), `t30r` (только нижний), затем `$T /tmp/t20.wav --dbfs -20` и он же (это максимум для прямого пути).
Микрофон:
```sh
timeout 6 arecord -D plughw:$N,8 -f S16_LE -r 48000 -c 2 -d 3 /tmp/mic.wav
python3 -I -c 'import sys,wave,struct,math; w=wave.open(sys.argv[1]); d=w.readframes(w.getnframes()); s=struct.unpack("<%dh"%(len(d)//2),d); p=max(map(abs,s)) or 1; r=math.sqrt(sum(x*x for x in s)/len(s)) or 1; print("peak %.1f dBFS, rms %.1f dBFS"%(20*math.log10(p/32768),20*math.log10(r/32768)))' /tmp/mic.wav
```
Ожидание: тишина в комнате около −60 dBFS rms (у авторов −62, `BRINGUP-M2.md:310`), голос рядом заметно громче; не все нули. Запись не проигрывать через `aplay`.
Проходит: тоны слышны, лево = верх, право = низ, без хрипа; микрофон пишет.
Стоп: ошибка `aplay` (−22 → вернуться к S3; EIO/−517 → AoC, прислать журнал), тишина, хрип, громко; любые строки AoC watchdog/offline.
Откат: `alsaucm -c hw:$N reset`; `U systemctl --user start pipewire.socket pipewire-pulse.socket wireplumber.service`.

Известная особенность (не стоп): первые 1–2 с тона могут быть тише, потом скачок громкости — открытый вопрос у авторов (`BRINGUP-M2.md:486-490`).

### S5. Через PipeWire на малой громкости. Риск: низкий.

тел.:
```sh
U systemctl --user start pipewire.socket pipewire-pulse.socket pipewire.service wireplumber.service pipewire-pulse.service
sleep 3; U wpctl status | sed -n '/Audio/,/Video/p'
U wpctl inspect @DEFAULT_AUDIO_SINK@ | grep -E 'node.name|node.description|max-volume|disable-mmap|card.name'
U wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.30
U pw-play /tmp/t30.wav
```
Ожидание: в Sinks «Built-in Audio Speaker» (по умолчанию; если нет — `U wpctl set-default <id>`), в Sources «Built-in Audio Microphone»; у выхода `node.name = alsa_output.platform-sound-aoc.HiFi__Speaker__sink`, `channelmix.max-volume = "0.562"`, `api.alsa.disable-mmap = "true"`; тон тише, чем в S4.
Дальше: громкость 0.5 тем же тоном; запись `timeout 5 pw-record --target @DEFAULT_AUDIO_SOURCE@ /tmp/pwmic.wav` (через `U`) и та же строка python; в Plasma: «Настройки → Звук» показывает встроенный динамик; короткий отрывок музыки на 30–50 %.
Проходит: выход и вход есть, громкость меняется ползунком, `max-volume` на месте.
Стоп: нет `max-volume` в свойствах (правило не загрузилось) → не поднимать громкость, `U systemctl --user restart wireplumber` и проверить файл; профиль «Off»/«Pro Audio» вместо HiFi → `alsaucm` из S4 и журнал `U journalctl --user -u wireplumber -b`.
Откат: громкость 0.3 или выкл. звук; совсем — убрать `/usr/share/alsa/ucm2/conf.d/aoc-snd-card/google,stallion-aoc-snd-card.conf` и перезапустить wireplumber (вернётся «нет выхода», как сейчас).

### S6. Настройка защиты динамиков в AoC (рекомендуется до громкой музыки). Риск: низкий-средний.

Шлёт в AoC стоковую настройку защиты TI, калибровку по умолчанию, режим динамика и включает защиту (режим 2). Отменить можно только перезагрузкой.

тел.:
```sh
mkdir -p /etc/omamobile && touch /etc/omamobile/speaker-tuning-enable
systemctl start omamobile-stallion-speaker-tuning
journalctl -b -u omamobile-stallion-speaker-tuning -o cat
```
Ожидание: пять строк «…: taken» (tuning channel 0 и 1, calibration, driver op mode, library mode), юнит `active (exited)`.
Стоп: «no answer from the AoC», «the AoC answered … reply -1» → удалить флаг, перезагрузка, прислать журнал (`/dev/acd-logging` у авторов — источник причин, `PORT/AGENTS.md:182`).
Откат: `rm /etc/omamobile/speaker-tuning-enable`, перезагрузка.

### S7. Полный диапазон громкости. Риск: средний. Владелец.

Музыка через PipeWire, ползунок от низа до 100 % ступенями, 30–60 с на ступень, не дольше нескольких минут на 100 %. У авторов с настройкой: «громко, но не слишком, без клиппинга на 100 %» (`BRINGUP-M2.md:396`).
Стоп: хрип, клиппинг, щелчки, заметный нагрев низа корпуса.
Проходит: громкость плавно растёт до 100 %, без искажений. После этого звук для медиа готов.

### S8. Звук звонка, громкая связь. Риск: средний. Владелец.

Нужно: S3 прошёл (профили загружены; без них маршрут звонка снова даст −22), модем и регистрация по `modem/RUNBOOK.md` (B/C), в `/etc/omamobile/modem-sit.conf` `[audio] card = auto` (уже так в модемном stage). Медиа на паузе. Телефон не у уха.

Патч из раздела 6 для звука не обязателен: он даёт понятный отказ вместо −22, если профилей нет. Если ставить: применить в `SIT` (`patch -p1`), прогнать `SIT/test/all`, пересобрать `modem/build-stage` и переложить `/usr/lib/omamobile-sit/voice_audio.py`; sitd читает его при старте, а второй старт sitd на том же CP не поддерживается — значит, вместе с перезагрузкой.

тел.:
```sh
/usr/lib/linuxonpixel/audio/stallion-audio-check
omamobile-sit watch &
omamobile-sit dial 8XXXXXXXXXX           # второй телефон владельца, как modem/RUNBOOK.md C4
journalctl -b -u omamobile-sitd -o cat -f | grep -E 'AoC|audio|Audio'
```
Ожидание: проверка «ok»; в журнале sitd «AoC tegu speakerphone prepared at conservative TAS gain» (название «tegu» — так в коде, маршрут общий для 9a и 10a); в журнале ядра нет «ASoC error (-22)»; после ответа голос из обоих динамиков на −20 дБ цифровой громкости и вас слышно (микрофоны 0 и 1). Во время вызова: `amixer -c $N cget name='Top Speaker Digital Volume'` → `values=180` (одно чтение элемента, не регистров). `omamobile-sit hangup` → «AoC call routes restored».
Проходит: звук в обе стороны, отбой, маршруты восстановлены, после звонка S5 (тон через PipeWire) снова играет.
Стоп: «Call audio refused…» → записать причину (с патчем — какой профиль не загружен); тишина при «prepared» → отбой, журнал ядра и sitd; AoC watchdog/offline → без звука до перезагрузки; слишком громко → `amixer -c $N cset name='Incall Sink Mute' 1`, отбой.
Откат: `[audio] card = none` в `/etc/omamobile/modem-sit.conf` (вступает со следующим стартом sitd, то есть после перезагрузки): звонки без звука, как сейчас.

---

## 5. Что запускать при каждой загрузке и в каком порядке

```
local-fs.target
 └─ omamobile-stallion-trusty.service (если стоит отпечаток)
     └─ omamobile-stallion-aoc.service      oneshot: Trusty, GSA, модули AoC, aoc-stallion.bin, 94 службы,
         │                                   затем snd_soc_tas2781_i2c → карта собирается → ядро читает
         │                                   /usr/lib/firmware/updates/{Top,Bottom}-tas2572RCA1.bin
         ├─ omamobile-stallion-speaker-tuning.service   по флагу /etc/omamobile/speaker-tuning-enable (After+Requires AoC)
         ├─ linuxonpixel-stallion-audio-check.service    проверка (After AoC и tuning, Requisite AoC, WantedBy AoC)
         └─ omamobile-sitd.service                       After AoC (drop-in модемного stage), звук звонка по запросу
пользовательский сеанс alarm: pipewire.socket, pipewire-pulse.socket, wireplumber.service
  (порядок относительно AoC не важен: WirePlumber подхватывает карту по udev, правило потолка
   читается при его старте из /usr/share/wireplumber/wireplumber.conf.d)
```

Почему так: профили усилителей читаются в момент сборки карты, то есть внутри старта AoC — корень уже смонтирован (`After=local-fs.target` в юните AoC). Настройку защиты можно слать только в работающий AoC. Маршруты DPCM ставит UCM при открытии PipeWire, отдельный юнит для них не нужен.

Включение (не выполнено, решает владелец; юниты в stage не включены):

```sh
systemctl enable omamobile-stallion-aoc.service                 # AoC при каждой загрузке (сейчас руками)
systemctl enable linuxonpixel-stallion-audio-check.service      # проверка после каждого старта AoC
touch /etc/omamobile/speaker-tuning-enable
systemctl enable omamobile-stallion-speaker-tuning.service      # после S6; Requires= тянет за собой и AoC
U systemctl --user enable pipewire.socket pipewire-pulse.socket wireplumber.service   # обычно уже включены пресетом Arch
```

Внимание: `enable` настройки защиты запустит AoC при загрузке даже без `enable` самого AoC (через `Requires=`).

---

## 6. Изменения в `SIT/lib/voice_audio.py` (предложение, не применено)

Маршрут 10a менять не нужно: сток 10a ставит для громкой связи те же элементы (`vendor/etc/audio/config/mixer_paths.xml:1318-1320` «voice-call-downlink-0 -> speaker» = `TDM_0_RX Mixer EP5`; `:1374-1376` «microphones -> voice-call-uplink-0» = `EP4 TX Mixer INTERNAL_MIC_TX`; формат TDM 0 `:37-42`), что и маршрут 9a в форке (`SIT/lib/voice_audio.py:60-72`). Причина −22 была не в коде, а в отсутствии профилей.

Патч `audio/files/voice_audio-stallion.patch`:

- `lib/voice_audio.py`: новая константа `TAS2572_PROFILES = ('Top Speaker Profile Id', 'Bottom Speaker Profile Id')` и метод `VoiceAudio.check_tas_profiles()`; его первым зовёт `VoiceAudio.tegu_enter()` (ветка для `google,tegu-aoc-snd-card` и `google,stallion-aoc-snd-card`). Метод читает два элемента `amixer cget` (драйвер отдаёт сохранённый индекс профиля, регистров не читает) и, если элемента нет, бросает `AudioRefused` с именем файла (`Top-tas2572RCA1.bin …`) до любой записи в микшер и открытия PCM. Зачем: сейчас при отсутствии профилей sitd выставляет весь маршрут, открывает захват и только на воспроизведении получает −22; с патчем — понятная причина в журнале и статусе (`audio_error`) и ничего не тронуто. Плюс уточнён докстринг (ссылка на стоковый маршрут 10a).
- `test/test_voice_audio.py`: фикстура знает эти элементы и ведёт себя как `amixer` на отсутствующий элемент; новый тест: при отсутствии любого из профилей — `AudioRefused`, ни одного `cset`, ни одного открытого PCM.
- Проверено на копии в рабочей папке: `test_voice_audio` — 34 теста OK; полный набор `SIT/test/all` — 388 тестов, 2 падения `test_sim.SimulatorTests.test_circuit_switched_*` («unexpected request» id 2331, 2352, 2391, 1872) — те же 2 падения есть и без патча (387 тестов), к звуку не относятся.

---

## 7. Пакеты Arch для телефона

Нужны: `alsa-lib` (тянет `alsa-ucm-conf`), `alsa-ucm-conf`, `alsa-utils` (`amixer`, `alsaucm`, `aplay`, `arecord`), `pipewire`, `wireplumber`, `pipewire-pulse`, `python` (`make-test-tone`, sitd).
Желательно: `pipewire-alsa` (ALSA-приложения через PipeWire, а не напрямую в `hw:`), `plasma-pa` (регулятор громкости Plasma; скорее всего уже есть), `rtkit` (реальное время для PipeWire), `gcc` (только чтобы собрать `stallion-speaker-tuning`; после сборки можно удалить).
Не ставить: `swh-plugins` (иначе загрузится фильтр 7 Pro из omamobile-audio; на 10a он не нужен). `linux-firmware-ti` не обязателен: наши несжатые копии в `updates/` всё равно выигрывают.

---

## 8. Что неизвестно

- Журнал телефона с ошибкой не читался: диагноз — из кода и сообщения о −22; S0 подтверждает его строками «Direct firmware load…/Failed to read…».
- Есть ли на телефоне `linux-firmware-ti` и сжатые ли там файлы; стоит ли `modprobe.d/omamobile-stallion-aoc.conf` (S0 покажет; на звук не влияет).
- Звук звонка на 10a никто ещё не слышал: pixelinux звонки не делал, у авторов порта «call audio» в «Not covered» (`BRINGUP-M2.md:312`). Маршрут проверен только на 9a (`OMA/device/tegu/TELEPHONY-PLAN.md:4-10`). Нужен ли 10a общий с модемом участок SRAM AoC — на 9a не понадобился (`OMA/device/tegu/CALL-AUDIO-WINDOW.md`), на 10a не проверено. Уровень речи от модема и −20 дБ на динамиках — на слух.
- Прошивка AoC у нас декабрьская (`aoc-stallion.bin`, sha256 `99783b43…`, сборка CP4A.261205.008.B4); у авторов звук проверялся на октябрьских/ноябрьских (16047897, 16099865-polygon). Совместимость с нашим драйвером на звуке не проверена (AoC стартует, 94 службы).
- Скачок громкости через 1–2 с после начала звука — открыт у авторов (`BRINGUP-M2.md:486-490`).
- Своя калибровка динамиков телефона (лежит в `persist`, Linux её не читает) не используется; защита с ней не проверена ни у кого.
- Разговорного динамика (режим «earpiece») нет: сток включает на верхнем TAS2572 отдельный профиль «voice» (`mixer_paths.xml:1420-1440`), в linux-firmware такого нет. Только громкая связь.
- Показывает ли `wpctl get-volume` значение после ограничения `channelmix.max-volume` — проверяется на слух (S5, S7).
- Сохраняются ли маршруты после выхода `alsaucm set _verb` (в S4 есть запасной путь через `amixer`).
- Не охвачено: Bluetooth, USB-гарнитура, звук через DisplayPort, сон с открытым звуком.
