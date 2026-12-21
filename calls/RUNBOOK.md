# Звонок на Pixel 10a: разговорный режим «у уха», громкая связь по кнопке, гашение экрана по датчику приближения

Составлено 21.12.2026 на ПК, без телефона. Ни один шаг ниже на телефоне ещё не выполнялся.

Сокращения (как в `audio/RUNBOOK.md`):

- `KSRC` = `build/cache/ubuntu-mobile/kernel/sources` (ядро телефона, только чтение);
- `PORT` = `build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a`;
- `SIT` = `packages/modem-sit` (наш форк клиента модема, версия 0.3.58);
- `STOCK` = стоковый `vendor.img` сборки CP4A.261205.008.B4 (`factory/img-dec/vendor.img`, читать через `debugfs`, см. задание);
- «тел.» = команда на телефоне от root (`tools/pixel-ssh`), «ПК» = из корня проекта;
- `U …` = команда от пользователя сеанса, определение из `audio/RUNBOOK.md:81`:
  `U() { local u; u=$(id -u alarm); runuser -u alarm -- env XDG_RUNTIME_DIR=/run/user/$u DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$u/bus WAYLAND_DISPLAY=wayland-0 "$@"; }`
  (добавлен `WAYLAND_DISPLAY` для `kscreen-doctor`; имя сокета проверить: `ls /run/user/$(id -u alarm)/wayland-*`).

---

## 1. Что сделано и на чём основано

### 1.1. Разговорный режим (форк sitd)

Файлы: `SIT/lib/voice_audio.py`, `SIT/lib/service.py`, `SIT/lib/paths.py`, `SIT/bin/omamobile-sit`, `SIT/etc/omamobile/modem-sit.conf`, тесты `SIT/test/test_voice_audio.py` (класс `StallionEarpieceTests`), `SIT/test/test_service.py` (`SpeakerRequestTests`). Тесты: 401 OK, 17 пропущено (было 387). С имитатором (`bash test/all`, SIT_SIM) падают 2 теста `test_sim.test_circuit_switched_*` («unexpected request» id 2331, 2352, 2391, 1872 — запросы 0x091b, 0x0930, 0x0957, 0x0750, которых нет в списке имитатора); те же 2 падения были до этих правок (`audio/RUNBOOK.md` §6), к звуку не относятся.

Что делает:

- На карте `google,stallion-aoc-snd-card` при `[audio] earpiece = yes` (так в конфиге телефона) звонок начинается в режиме «у уха»: верхний усилитель — аналог `Top Speaker Analog Volume` = **12**, цифра `Top Speaker Digital Volume` = **180** (−20 дБ; ключ `[audio] earpiece_gain_db`, от −40 до −20, выше нельзя), нижний — `Bottom Speaker Digital Volume` = **0** (−110 дБ). Всё ставится после старта PCM (профиль при включении усилителя сбрасывает громкость), читается обратно, и только потом снимается `Incall Sink Mute`. Несовпадение → звук отклонён, звонок идёт без звука, причина в `audio_error`.
- Громкая связь: оба цифровых 180, оба аналоговых 37 — ровно то состояние, в котором 21.12 Кирилл слышал звонок.
- Переключение во время звонка: `omamobile-sit speaker on|off` или запрос `{"action":"audio","what":"speaker","value":"on"}`. PCM голоса не трогаются: глушится приёмный тракт (`Incall Sink Mute` 1, читается обратно), ставятся и читаются уровни, тракт открывается. Сбой — тракт остаётся заглушённым (тишина, а не полупереключённые динамики), повторное переключение разрешено. При переходе к уху первой пишется пониженная аналоговая громкость верхнего.
- Перед звонком `Top/Bottom Speaker Profile Id` выставляются в 0 (если были другими) и после звонка возвращаются; аналоговые громкости тоже сохраняются и восстанавливаются. Восстановление — после закрытия PCM, как и раньше.
- 9a (tegu) и 7 Pro не изменились: у 9a по-прежнему только громкая связь (`speaker_available` = false), на 7 Pro запрос speaker по-прежнему «not configured».

Почему так, по фактам:

1. **Сток: разговорный тракт тот же, отличается только усилитель.** `STOCK/etc/audio/config/mixer_paths.xml`: «voice-call-downlink-0 -> speaker» и «-> speaker-earpiece» оба = `TDM_0_RX Mixer EP5` 1 (строки 1318–1324); микрофоны для разговора одни и те же: «microphones (VOICE)» = список 0,1, 130 cB, Soft Gain 0 (1467–1485) — у нас в маршруте то же самое; «sidetone-for handset» оставляет `Sidetone Enable` 0 (283–318), то есть самопрослушивания нет и у стока. Разница только в «speaker-earpiece (VOICE)» (1425–1431): `TAS25XX CODEC PROFILE` = «voice», `PLAYBACK_VOLUME_LEFT` 110, `EM LEFT/RIGHT` OFF; для громкой связи «speaker (VOICE)» (1447–1451) — «music_17dB_stereo».
2. **Что такое стоковый профиль «voice».** Это профиль другого драйвера (TI tas25xx, `STOCK/firmware/tismartpa_driver_tuning.bin`, проприетарный, только прочитан). В его разделе PROFP для первого усилителя (левый = верхний) запись «voice» (смещение 0x57e) имеет флаги 0x11 и пишет `update_bits` регистр 0x07 (AMP_LEVEL), маска 0x3f, значение **0x1e**; у музыкальных профилей там 0x08. Запись «voice» второго усилителя (0x14d9) пустая: в разговоре нижний не используется. Флаги профилей: default/stereo 3, top 1, bottom 2, voice 0x11 — бит 0 верхний, бит 1 нижний.
3. **Как это выражается в нашем драйвере.** `KSRC/include/sound/tas2x20-tlv.h:18`: `TAS2X20_AMP_LEVEL` = страница 0, регистр 0x07; `KSRC/sound/soc/codecs/tas2781-i2c.c:943-951`: «Speaker Analog Volume», 0..42, invert 1; `tas2781-comlib-i2c.c:196-258`: маска (1<<fls(42))−1 = 0x3f (как у стока), значение элемента = 42 − регистр. Проверка: профиль case01-speaker пишет в 0x07 значение 0x05, а телефон в звонке показывает 37 = 42 − 5. Значит стоковый 0x1e = **12** в нашем элементе.
4. **Почему не case04-handset / case05-voice-handset.** «Speaker Profile Id» N — N-я конфигурация файла RCA в порядке файла (`fmwlib.c:302-410`, `ncfgs += 1` на каждую), так что id = номер case − 1 (case04 = 3, case05 = 4); применяется только при включении усилителя (`tas2781-i2c.c:2069-2086` → `fmwlib.c:2795-2828`), а элемент лишь запоминает число (`tas2781-i2c.c:987-1002`). Разбор наших файлов linux-firmware (`audio/stage/usr/lib/firmware/updates/*-tas2572RCA1.bin`, скрипт разбора по коду `fmwlib.c`) показал: case04-handset, case05-voice-handset, case07-mmi-receiver, case08-rcv-hp, case11-mmi-ep — по одной записи `PWR_CTL (0x02) = 0x02`, тем же значением, что пишет блок PRE_SHUTDOWN каждого профиля. Это **выключение усилителя**, а не настройка разговорного динамика (в эталонной схеме TI для трубки есть отдельный динамик). Выбрать один из них для верхнего = тишина. Для нижнего это дало бы «как у стока» (нижний выключен), но: профиль нельзя проверить чтением (элемент отдаёт сохранённое число), а вернуть нижний в работу для громкой связи можно только перезапуском PCM голоса посреди звонка (повторный `TELEPHONY_MODEM_START`, не проверялось). Поэтому оба усилителя остаются на case01-speaker (id 0), режимы различаются только громкостями, которые применяются сразу и читаются обратно.
5. **Значения без доказательств вынесены в константы** (`voice_audio.py`): `EARPIECE_ANALOG` (шаг 0,5 дБ — из TLV драйвера, на этом чипе никто не мерил; оценка «на 12,5 дБ тише громкой связи по аналогу» не проверена), `EARPIECE_GAIN_DB` (стоковая цифровая громкость в разговоре в шкале нашего драйвера неизвестна: `PLAYBACK_VOLUME_LEFT 110` — шкала другого драйвера; потолок −20 дБ взят у проверенной громкой связи), `EARPIECE_BOTTOM_GAIN`, `SPEAKER_ANALOG`.

Не перенесено со стока (нет элементов в нашем драйвере): `EM LEFT/RIGHT OFF` (шумоподавитель/энергоменеджмент стокового драйвера), настройки AoC под трубку (`STOCK/etc/audio/apmg3/uplink_handset_aec_on_config.pb` и др.: эхоподавление для трубки и для громкой разные; как HAL сообщает AoC «трубка» — не найдено среди элементов ALSA). Значит у уха работает та же обработка AoC, что и на громкой связи.

### 1.2. Датчик приближения и гашение экрана

- Датчики 10a висят на AoC (USF, `/dev/acd-com.google.usf`), IIO-устройств нет, поэтому установленный `iio-sensor-proxy` ничего не видит. Источник — `omamobile-sensors` 0.2.3 (`PORT/packages/omamobile-sensors`): демон `omamobile-sensor-proxy` отдаёт API iio-sensor-proxy (`net.hadess.SensorProxy`: `HasProximity`, `ProximityNear`, `ClaimProximity`/`ReleaseProximity`) на системной шине. Датчик работает, только пока кто-то держит claim. На 10a у авторов порта он находил пять датчиков, приближение «far» на столе (`PORT/device/stallion/BRINGUP-M2.md`, M2.10). Реестр `stallion_*.reg` на телефоне уже есть.
- В Plasma Mobile 6.8 (исходник в scratchpad, `plasma-mobile` @ 2e605544), KWin и PowerDevil нет «гасить экран у уха во время звонка»; GNOME Calls это оставляет оболочке (так делает phosh). Поэтому написан свой демон `linuxonpixel-call-screen` (пользовательская служба):
  - следит за звонками по API ModemManager (системная шина; его отдаёт omamobile-mmd): звонок в состояниях dialing, ringing-out, active, held (входящий звонящий — нет, там экран ответа);
  - только на время такого звонка берёт `ClaimProximity`, после — `ReleaseProximity`; если демон упал, прокси сам снимает claim (клиент ушёл с шины);
  - «близко» → `kscreen-doctor --dpms off`, «далеко» → `--dpms on`; срабатывает по фронту: если владелец разбудил экран кнопкой у уха, экран не гасится до следующего «далеко → близко», так что «залипший» датчик не запрёт экран звонка;
  - конец звонка, пропажа прокси или ModemManager, SIGTERM/SIGINT → экран включается; в юните ещё `ExecStopPost=-kscreen-doctor --dpms on` на случай убийства.
  Проверено на ПК на приватной шине: настоящий `sensor_proxy.py --backend test` + поддельный ModemManager: claim при начале звонка, off/on по чтениям, release после звонка (`calls/test/test_calls.py`: 13 тестов OK).
- **Касания при выключенном DPMS.** KWin (`src/dpmsinputeventfilter.cpp`, master): пока экраны выключены, фильтр поглощает touchDown/Motion/Up; будит только быстрый двойной тап (`kwinrc [Wayland] DoubleTapWakeup`, по умолчанию true), и KWin сам не даёт ему разбудить, пока его собственный claim приближения говорит «близко»; клавиши будят (кроме медиа и громкости). Значит щека у уха ничего не нажмёт. Цена: с `DoubleTapWakeup=true` KWin держит claim приближения **всё время, пока экран выключен** (`src/utils/proximitysensor.cpp`: ClaimProximity при выключенном экране) — после установки прокси датчик будет работать и вне звонков, при каждом выключенном экране. Решение за Кириллом (шаг 6.1).
- **Кнопки GNOME Calls.** GNOME Calls (в Arch зависит от `callaudiod`) переключает динамик и микрофон через callaudiod (`org.mobian_project.CallAudio`, сессия), а тот — через профили PulseAudio. Звук звонка у нас мимо PipeWire, поэтому кнопки «динамик» и «без звука» сейчас ничего не меняют. Написан мост `linuxonpixel-callaudio` с тем же именем и интерфейсом (по `callaudiod/data/org.mobian_project.CallAudio.xml` и `libcallaudio.h`): `EnableSpeaker` → `sitd audio speaker`, `MuteMic` → `sitd audio mute`, `SelectMode` только запоминается. Проверен на ПК на приватной шине с поддельным сокетом sitd через `gdbus call`. Что GNOME Calls дёргает именно эти методы — по памяти о его коде, проверить `dbus-monitor` (шаг 7.1).

### 1.3. Что ставится (`calls/stage`, список `calls/stage-manifest.tsv`, сборка `calls/build-stage`)

17 файлов, ни один не совпадает с путями `modem/stage-manifest.tsv` и `audio/stage-manifest.tsv` (проверяет `build-stage`) и с файлами пакетов Arch:

- omamobile-sensors 0.2.3 по его `./install` (как `package()`): `/usr/lib/omamobile-sensors/{sensor_proxy,usf_backend,usf,gyro}.py`, `/usr/bin/omamobile-{sensor-proxy,usf,gyro}`, `/usr/lib/systemd/system/omamobile-sensor-proxy.service` (`Requires=omamobile-aoc.service` — это ссылка на `omamobile-stallion-aoc.service` из modem/stage), лицензия. Отличия от пакета: не ставится ссылка `multi-user.target.wants` (включаем руками), выкинуты `omamobile-autorotate` с юнитом (только для Hyprland), политика D-Bus лежит как `/etc/dbus-1/system.d/net.hadess.SensorProxy-omamobile.conf`, потому что `/usr/share/dbus-1/system.d/net.hadess.SensorProxy.conf` принадлежит пакету `iio-sensor-proxy` (политики из обоих каталогов складываются).
- наши: `/usr/lib/linuxonpixel/calls/{call_screen,callaudio_bridge}.py`, `/usr/bin/linuxonpixel-{call-screen,callaudio}`, пользовательские юниты `/usr/lib/systemd/user/linuxonpixel-{call-screen,callaudio}.service`, файл активации `/usr/local/share/dbus-1/services/org.mobian_project.CallAudio.service`.
- `calls/stage-optional/panel-hz/…/omamobile-sensor-proxy.service.d/20-linuxonpixel-panel-hz.conf` (`OMAMOBILE_PANEL_HZ=drm`) — только если на 120 Гц датчик молчит (шаг 5.4).

Зависимости на телефоне: `python`, `python-gobject` (уже есть: их требует omamobile-mmd), `dbus`; `kscreen` (даёт `kscreen-doctor`; в Plasma обычно есть); `e2fsprogs` по желанию (заводская калибровка датчиков из `persist` через `debugfs`, только чтение); `monitor-sensor` есть в установленном `iio-sensor-proxy`. Ничего не включено.

Изменённые файлы форка sitd в `calls/stage` не входят: это файлы `modem/stage` (шаг 2 кладёт их руками, `modem/build-stage` при следующей пересборке возьмёт их сам).

---

## 2. Безопасность (не нарушать)

- Прикладывать к уху только после шага 3.2 на столе. Первый звонок у уха — с `earpiece_gain_db = -40`.
- `earpiece_gain_db` выше −20 код не принимает; не обходить правкой `amixer` во время звонка. Аналог верхнего в режиме у уха не поднимать выше 12.
- Переключать на громкую связь (`speaker on`) только отняв телефон от уха: громкая связь — оба усилителя на уровне 37/180.
- Правила `audio/RUNBOOK.md` в силе: не трогать регистры усилителей и регуляторы, не направлять `TDM_0_TX` в захват EP, не делать `rmmod` модулей AoC, потолок WirePlumber не поднимать.
- Не перезапускать `omamobile-modem`; `omamobile-sitd` перезапускать только без звонка.
- Перед гашением экрана предупредить Кирилла: экран будет гаснуть во время звонка.

---

## 3. Разговорный режим

### 3.0. Проверки до установки (только чтение). Риск: нет.

тел.:
```sh
systemctl is-active omamobile-stallion-aoc omamobile-sitd
N=$(awk '/stallion-aoc-snd-card/{print $1; exit}' /proc/asound/cards); echo card=$N
for c in 'Top Speaker Profile Id' 'Bottom Speaker Profile Id' 'Top Speaker Analog Volume' 'Bottom Speaker Analog Volume' 'Top Speaker Digital Volume' 'Bottom Speaker Digital Volume' 'Incall Sink Mute'; do printf '%s: ' "$c"; amixer -c $N cget name="$c" | sed -n 's/^ *: values=//p'; done
grep -nE '^\s*(card|earpiece|earpiece_gain_db)\s*=' /etc/omamobile/modem-sit.conf
omamobile-sit status --json | python3 -c 'import json,sys; print(json.load(sys.stdin).get("audio"))'
```
Ожидание: оба active; Profile Id 0 и 0; Analog 37 и 37 (если ниже — профиль ещё не включал усилитель в этой загрузке, это нормально); `card = auto`, `earpiece = yes`; audio без звонка `running: False`.
Стоп: элементов `Speaker Profile Id` нет (профили не загрузились, см. `audio/RUNBOOK.md` S3), `earpiece` не `yes` — сначала решить, нужен ли режим по умолчанию.

### 3.1. Поставить новый sitd. Риск: низкий (без звонка ничего не меняется в звуке).

ПК (без активного звонка):
```sh
cd packages/modem-sit/test && PYTHONDONTWRITEBYTECODE=1 python3 -W ignore::ResourceWarning -m unittest discover -p 'test_*.py' 2>&1 | tail -1; cd -   # OK (skipped=17), 401 тест
tools/pixel-ssh 'set -e; d=/var/backups/linuxonpixel/sit-$(date +%Y%m%d-%H%M); mkdir -p $d; cp -a /usr/lib/omamobile-sit/{voice_audio,service,paths}.py /usr/bin/omamobile-sit $d/; echo $d'
tar -C packages/modem-sit --owner=0 --group=0 --numeric-owner -cf - lib/voice_audio.py lib/service.py lib/paths.py bin/omamobile-sit |
  tools/pixel-ssh 'set -e; t=$(mktemp -d); tar -C $t -xf -; install -m644 $t/lib/voice_audio.py $t/lib/service.py $t/lib/paths.py /usr/lib/omamobile-sit/; install -m755 $t/bin/omamobile-sit /usr/bin/omamobile-sit; rm -rf $t'
```
тел.: в `/etc/omamobile/modem-sit.conf` в `[audio]` после `earpiece = yes` добавить строку `earpiece_gain_db = -40` (первый тест — минимальная громкость), затем
```sh
omamobile-sit status >/dev/null && systemctl restart omamobile-sitd && sleep 40 && omamobile-sit status
```
(перезапуск sitd — не модема: CP остаётся ONLINE; если перезапуск sitd в этой загрузке раньше не делали и сомнения есть — вместо него перезагрузка по просьбе Кирилла).
Ожидание: sitd снова зарегистрирован (как до перезапуска, «CS voice: yes»).
Стоп: sitd не стартует (`journalctl -u omamobile-sitd -b | tail -30`) → откат.
Откат: `cp -a <каталог из вывода>/{voice_audio,service,paths}.py /usr/lib/omamobile-sit/ && cp -a <каталог>/omamobile-sit /usr/bin/ && systemctl restart omamobile-sitd`.

### 3.2. Первый звонок: телефон лежит на столе экраном вверх. Риск: низкий.

Журнал на ПК: `tools/pixel-ssh 'journalctl -fu omamobile-sitd' | tee calls/logs/sitd-$(date +%H%M).log` (каталог создать).
Позвонить с GNOME Calls на второй телефон (или автоответчик), дождаться ответа, на той стороне говорить. Пока идёт звонок, тел.:
```sh
for c in 'Top Speaker Analog Volume' 'Top Speaker Digital Volume' 'Bottom Speaker Analog Volume' 'Bottom Speaker Digital Volume' 'Incall Sink Mute' 'Top Speaker Profile Id' 'Bottom Speaker Profile Id'; do printf '%s: ' "$c"; amixer -c $N cget name="$c" | sed -n 's/^ *: values=//p'; done
omamobile-sit status --json | python3 -c 'import json,sys; print(json.load(sys.stdin)["audio"])'
```
Ожидание: в журнале «AoC earpiece prepared: top TAS2572 at analog 12, digital 140; bottom at digital 0»; значения 12 / 140 / 37 / 0 / 0 / 0 / 0; audio `speaker: False, speaker_available: True, error: ''`. На слух, наклонившись к телефону: тихий голос из верхней прорези, из нижнего динамика ничего.
Стоп (положить трубку): громко уже на столе; хрип, треск, щелчки; звук из нижнего динамика; в журнале «Call audio refused» (прислать строку); значения не совпали.
После отбоя: «AoC call routes restored»; значения как в 3.0 (Profile Id 0, Analog — как были, Digital — как были), `Incall Sink Mute` как был.

### 3.3. У уха. Риск: низкий (−40 дБ цифры).

Новый звонок, сначала держать телефон в 5–10 см от уха, потом приложить. Собеседник говорит, Кирилл тоже (проверить, что его слышно — микрофон тот же, что на громкой).
Ожидание: разборчиво, тихо. Если слишком тихо — между звонками поднять `earpiece_gain_db` до −30, перезапустить sitd (без звонка), повторить; затем −20 (потолок). Если на −20 всё ещё тихо — не поднимать, сообщить (следующий шаг — замер, а не правка константы).
Стоп: резко громко, хрип, писк обратной связи, собеседник жалуется на эхо (записать: эхоподавление у уха — открытый вопрос, см. 8).

### 3.4. Переключение во время звонка. Риск: низкий; ОТНЯТЬ телефон от уха перед `on`.

тел. во время звонка:
```sh
omamobile-sit speaker on;  amixer -c $N cget name='Bottom Speaker Digital Volume' | tail -1
omamobile-sit speaker off; amixer -c $N cget name='Top Speaker Analog Volume' | tail -1
omamobile-sit speaker on
```
Ожидание: «AoC call audio switched to the speakerphone» / «… earpiece»; Bottom Digital 180 на громкой и 0 у уха; Top Analog 37 и 12; короткий провал звука при переключении; звонок не рвётся, PCM не перезапускаются (в журнале ядра нет новых строк про `TELEPHONY_MODEM_START`/ошибок AoC).
Стоп: ответ «speaker switch refused …» или «… call audio muted until the next switch» — повторить один раз; если снова — положить трубку, прислать журнал. Звонок разорвался при переключении — стоп, журнал ядра и sitd.
Откат всего режима: `earpiece = no` в конфиге и перезапуск sitd без звонка (звонок снова на громкой связи, как 21.12), или файлы из резервной копии 3.1.

---

## 4. Установка файлов `calls/stage`. Риск: низкий (ничего не включается).

ПК:
```sh
calls/build-stage
tar -C calls/stage --owner=0 --group=0 --numeric-owner -cf - . |
  tools/pixel-ssh 'tar -C / --no-overwrite-dir -xpf - && systemctl daemon-reload && dbus-send --system --type=method_call --dest=org.freedesktop.DBus / org.freedesktop.DBus.ReloadConfig'
```
Откат (ПК):
```sh
awk -F'\t' 'NR>1 && $1=="stage" {print $2}' calls/stage-manifest.tsv | tools/pixel-ssh 'xargs rm -f -- && systemctl daemon-reload'
```

---

## 5. Датчик приближения

### 5.1. Проверки (только чтение). Риск: нет.

тел.:
```sh
systemctl is-active iio-sensor-proxy; systemctl is-enabled iio-sensor-proxy
busctl --system status net.hadess.SensorProxy 2>&1 | head -3
ls -l /dev/acd-com.google.usf /usr/share/omamobile/sensors/registry/
ls /run/omamobile/
cat /sys/class/drm/card*-DSI-*/dpms; cat /sys/class/drm/card*-DSI-*/modes | head -3
U kscreen-doctor -o | grep -iE 'mode|dpms' | head; U kscreen-doctor --help 2>&1 | grep -i dpms
```
Ожидание: `iio-sensor-proxy` inactive (на телефоне нет IIO-датчиков, её юнит стартует только по udev); имя `net.hadess.SensorProxy` никем не занято; устройство USF и `stallion_*.reg` есть; DPMS «On»; у `kscreen-doctor` есть `--dpms`.
Стоп: `iio-sensor-proxy` active — она займёт то же имя: спросить Кирилла про `systemctl mask iio-sensor-proxy` (откат `unmask`); нет `--dpms` у `kscreen-doctor` — гашение по шагу 6 не заработает, сообщить.

### 5.2. Запустить прокси. Риск: низкий (AoC уже работает; датчики не опрашиваются без claim).

тел.:
```sh
systemctl start omamobile-sensor-proxy
sleep 3; journalctl -u omamobile-sensor-proxy -b --no-pager | tail -20
busctl --system get-property net.hadess.SensorProxy /net/hadess/SensorProxy net.hadess.SensorProxy HasProximity HasAccelerometer HasAmbientLight
```
Ожидание: в журнале строка вида «sensors: accel (handle …), light (handle …), proximity (handle …), compass (…), gyro (…)»; `b true` ×3.
Стоп: proximity нет в списке. Перезапуск прокси не поможет (AoC опрашивает датчики один раз при загрузке реестра; маркер старта у 10a называется `stallion-aoc-firmware-loaded`, а прокси ждёт `aoc-firmware-loaded`, поэтому не делает 15-секундную паузу) — оставить на следующую загрузку (шаг 5.5), прислать журнал.
Откат: `systemctl stop omamobile-sensor-proxy`.

### 5.3. Проверить показания. Риск: нет.

тел.: `timeout 30 monitor-sensor --proximity` (из пакета iio-sensor-proxy; если нет ключа — просто `monitor-sensor`), в это время закрыть пальцем верх экрана у камеры и убрать.
Ожидание: «Proximity value changed: 1» / «… 0» (или «near»/«far»); после выхода `monitor-sensor` claim снят.
Стоп: значение не меняется → 5.4.

### 5.4. Только если 5.3 молчит и экран на 120 Гц. Риск: низкий.

Частота: `U kscreen-doctor -o` (текущий режим помечен `*`). Если 120 Гц:
ПК: `tar -C calls/stage-optional/panel-hz --owner=0 --group=0 --numeric-owner -cf - . | tools/pixel-ssh 'tar -C / --no-overwrite-dir -xpf - && systemctl daemon-reload && systemctl restart omamobile-sensor-proxy'` (нужен смонтированный debugfs: `ls /sys/kernel/debug/dri/*/state`), затем снова 5.3.
Если на 60 Гц тоже молчит или drm не помог — стоп, это датчик/AoC, прислать `journalctl -u omamobile-sensor-proxy -b`.
Откат: `rm -r /usr/lib/systemd/system/omamobile-sensor-proxy.service.d/20-linuxonpixel-panel-hz.conf && systemctl daemon-reload && systemctl restart omamobile-sensor-proxy`.

### 5.5. Включить при загрузке. Риск: низкий; решает Кирилл.

тел.: `systemctl enable omamobile-sensor-proxy.service` (откат `disable`). После следующей загрузки повторить 5.2 (без `start`) и 5.3. Заметно: Plasma начнёт видеть акселерометр — кнопка/автоповорот экрана может заработать (Plasma берёт claim акселерометра только при включённом экране и включённом автоповороте).

---

## 6. Гашение экрана во время звонка

### 6.1. Решение про двойной тап. Риск: нет (настройка).

Вариант А (рекомендую: датчик работает только во время звонков, как просили): `U kwriteconfig6 --file kwinrc --group Wayland --key DoubleTapWakeup false && U qdbus6 org.kde.KWin /KWin reconfigure` — двойной тап больше не будит выключенный экран (будит кнопка питания), KWin не держит датчик при выключенном экране.
Вариант Б: оставить как есть — двойной тап будит, у уха KWin его сам блокирует по датчику, но датчик опрашивается всякий раз, когда экран выключен (и вне звонков; во сне — неизвестно, что AoC делает с такими событиями: проверять батарею).
Откат А: `U kwriteconfig6 --file kwinrc --group Wayland --key DoubleTapWakeup --delete` и `reconfigure`.

### 6.2. Пробный запуск без гашения. Риск: нет.

тел.: `U /usr/bin/linuxonpixel-call-screen --dry-run --verbose` в одном окне, позвонить, во время звонка закрывать датчик рукой, положить трубку, `Ctrl+C`.
Ожидание: «in call», «proximity claimed for the call», «proximity near» + «would run: kscreen-doctor --dpms off», «proximity far» + «… --dpms on», после отбоя «no call», «proximity released».
Стоп: нет «in call» при активном звонке (ModemManager не отдаёт звонок: `busctl --system call org.freedesktop.ModemManager1 /org/freedesktop/ModemManager1 org.freedesktop.DBus.ObjectManager GetManagedObjects | head`); нет чтений.

### 6.3. Включить. Риск: низкий; экран будет гаснуть — предупредить Кирилла.

тел.:
```sh
U systemctl --user daemon-reload
U systemctl --user enable --now linuxonpixel-call-screen.service
U systemctl --user status linuxonpixel-call-screen.service --no-pager | head -5
```
Тест: звонок, телефон к уху → экран гаснет; от уха → загорается; у уха касания щекой ничего не нажимают; кнопка питания у уха будит экран и он не гаснет, пока телефон не отнять и не поднести снова; после отбоя экран включён, `busctl --system get-property net.hadess.SensorProxy /net/hadess/SensorProxy net.hadess.SensorProxy ProximityNear` больше не меняется (claim снят: в журнале прокси «proximity stopped» или аналог).
Стоп: экран не включается после отбоя → нажать кнопку питания, `U kscreen-doctor --dpms on`, `U systemctl --user disable --now linuxonpixel-call-screen`, прислать `U journalctl --user -u linuxonpixel-call-screen -b`. Экран блокируется при гашении (Plasma/kscreenlocker) — сообщить, это вопрос настроек блокировки.
Откат: `U systemctl --user disable --now linuxonpixel-call-screen.service`.

---

## 7. Кнопки «Динамик» и «Без звука» в GNOME Calls

### 7.1. Посмотреть, что шлёт GNOME Calls (только чтение). Риск: нет.

тел.: `pacman -Q callaudiod gnome-calls; pgrep -a callaudiod; U busctl --user status org.mobian_project.CallAudio 2>&1 | head -3`
Во время звонка: `U timeout 60 dbus-monitor --session "interface='org.mobian_project.CallAudio'"` и нажать в GNOME Calls «Динамик» и «Без звука».
Ожидание: вызовы `SelectMode(1)` в начале звонка, `EnableSpeaker(true/false)`, `MuteMic(true/false)`.
Стоп: вызовов нет — GNOME Calls управляет звуком иначе, мост не поможет (кнопками остаётся `omamobile-sit speaker on|off` / `mute on|off`).

### 7.2. Включить мост. Риск: низкий.

Пользователь должен быть в группе управления sitd (`[control] group`, по умолчанию wheel): `id alarm`.
тел.:
```sh
pkill -x callaudiod
U systemctl --user daemon-reload
U systemctl --user enable --now linuxonpixel-callaudio.service
U busctl --user status org.mobian_project.CallAudio | grep -E '^(PID|Comm|CommandLine)='
```
Ожидание: владелец имени — `python3 …/callaudio_bridge.py`, не `callaudiod`. После перезапуска сеанса проверить снова: если имя снова у `callaudiod` (активация из `/usr/share/dbus-1/services` выиграла у `/usr/local/share`), положить копию файла в домашний каталог: `U install -Dm644 /usr/local/share/dbus-1/services/org.mobian_project.CallAudio.service ~alarm/.local/share/dbus-1/services/org.mobian_project.CallAudio.service`.
Тест в звонке (телефон НЕ у уха): кнопка «Динамик» → громкая связь (журнал sitd «switched to the speakerphone»), ещё раз → у уха; «Без звука» → собеседник не слышит.
Откат: `U systemctl --user disable --now linuxonpixel-callaudio.service`, удалить `/usr/local/share/dbus-1/services/org.mobian_project.CallAudio.service` (и копию в `~/.local/share`), callaudiod поднимется по активации.

---

## 8. Что неизвестно (проверит только телефон)

- Громкость у уха: шаг аналоговой громкости 0,5 дБ взят из TLV драйвера; соответствует ли стоковому «voice» по факту — только на слух/замером. Цифровой уровень стока в разговоре в шкале нашего драйвера неизвестен.
- Эхо и шумоподавление у уха: AoC получает те же настройки, что на громкой; как сток сообщает AoC «трубка» — не найдено. Возможны эхо у собеседника или «качающийся» звук.
- Энергоменеджмент/шумовой порог усилителя (`EM … OFF` у стока) не повторён: возможен тихий шум/щелчки в паузах у уха.
- Переключение `Incall Sink Mute` во время звонка на 10a не проверялось (на 9a и 10a его снимали только в начале звонка).
- Нижний усилитель у уха включён на −110 дБ, а не выключен, как у стока: лишний ток в несколько мА и, возможно, слышимый фон у нижнего динамика (вряд ли у уха).
- Если усилители уже включены в момент звонка (играла музыка через тот же TDM 0), смена Profile Id не применится до их выключения — у нас id и так 0, поэтому влияет только при ручных экспериментах.
- Датчик: работает ли приближение у 10a при выключенном экране (прокси сообщает AoC «дисплей выключен, 0 Гц»; на 8 Pro при неверной частоте датчик молчал). Если «далеко» после гашения не приходит — экран включается кнопкой, а демон по фронту не будет мешать; тогда решать отдельно.
- Частота панели (60 или 120 Гц) и нужен ли `OMAMOBILE_PANEL_HZ=drm`.
- Первое чтение после claim может быть старым значением прокси (он помнит последнее); при «близко» экран погаснет в начале звонка до первого реального чтения.
- Что Plasma/kscreenlocker делает при внешнем DPMS off во время звонка (блокирует или нет); что делает кнопка питания у Plasma Mobile во время звонка.
- Как ведут себя события датчика во сне (s2idle), если выбран вариант Б в 6.1.
- Точный набор вызовов callaudiod из GNOME Calls (7.1) и кто выигрывает активацию имени на сессионной шине (dbus-broker и `/usr/local/share`).
- Входящий звонок с ответом в этом режиме не проверялся вообще (маршрут тот же, ответ — в 21.12 не проверялся).
