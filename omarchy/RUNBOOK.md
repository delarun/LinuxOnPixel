# Omarchy + omamobile-shell на Pixel 10a рядом с Plasma Mobile

Подготовлено 21.12.2026 без подключения к телефону. Источники: дерево
`upstream/omamobile` (19.12), дерево PR для stallion
(`build/cache/ubuntu-mobile/sources/omamobile-c47c6621…`), живые индексы
репозиториев (скачаны 21.12, лежат в `src/db/`), сами пакеты `omarchy`,
`omarchy-settings`, `quickshell`, ключи (в `src/pkgs/`, подписи проверены).

## 0. Коротко

**Новое решение Кирилла (21.12, вечер):** жить на стеке Omamobile как на
основной системе; Plasma нужна только как путь назад на первые дни; свои
изменения держать пакетами в локальном репозитории `[linuxonpixel]` на ПК.
Ниже разделы 1–6 описывают первый этап (Omarchy рядом с Plasma), раздел 7 —
как из этого получить основную систему, два пути, репозиторий и пакеты.
Итоговая рекомендация: **путь 1** (переделать нынешнюю систему на месте,
этапами: два пользователя → убрать Plasma → наши файлы в пакеты), а не
собирать новый корень их инструментами (раздел 7.6).

**Рекомендация для первого этапа:** второй пользователь `oma` с профилем Omarchy и
omamobile-shell, своя сессия `omarchy.desktop`, переключение автовхода SDDM
скриптом `switch-shell plasma|omarchy`. Plasma и пользователь `alarm` не
трогаются. Порядок репозиториев не как у апстрима: `[omamobile]` первым,
потом Arch Linux ARM, `[omarchy]` последним. Файлы пакетов, которые действуют
на всю систему или на всех пользователей, не распаковываются (`NoExtract`), а
нужное из них кладётся только пользователю `oma` или только для Hyprland.

**Объём:** 40 пакетов в командной строке, около 200 новых пакетов с
зависимостями, около 0,7 ГиБ скачать и 1,7 ГиБ на диске (оценка по разнице с
типовым набором Plasma Mobile; точное число покажет `pacman` на шаге 6).
Из `[omamobile]` 17 пакетов, из `[omarchy]` 7, остальное из Arch Linux ARM.

**Что найдено по живым репозиториям и меняет план:**

1. `[omamobile]` держит `aquamarine 0.16.0-1`, которому нужна
   `libdisplay-info.so=3`, а в Arch Linux ARM уже 0.4.0 (`so=4`, на ней KWin).
   Без явного `extra/aquamarine` установка Hyprland не соберётся. У апстрима
   сборка образа сейчас тоже упадёт на этом.
2. `[omarchy]` stable уже 4.6.1, а `[omamobile]` держит Omarchy 4.5.0-3, к
   которому проверены их патчи. Поэтому `[omamobile]` должен стоять раньше
   `[omarchy]`.
3. Mesa из `[omamobile]` (26.2.4 с бэкпортом G715) старше нашей 26.3.2 из Arch
   Linux ARM. Ставить её не нужно и нельзя.
4. Пакет `omarchy` ставит pacman-хук, который запрещает любой `pacman -Syu`
   (кроме запуска через `omarchy update`). Мы его не распаковываем.
5. Скрипт установки `omarchy-settings` при каждой установке и обновлении
   перезаписывает `/etc/os-release` (система стала бы «Omarchy»),
   `/etc/nsswitch.conf` и `/etc/security/faillock.conf`. Это возвращает наш
   хук `zz-linuxonpixel-etc-keep.hook`.

## 1. Как собирается настоящая система Omamobile

### 1.1 Репозитории и ключи

`rootfs/pacman.conf` и `tools/build-rootfs` → `rootfs/build-inside`:

| Репозиторий | Адрес | Подпись |
| --- | --- | --- |
| `[omamobile]` | `Include = /etc/pacman.d/omamobile-mirrorlist` → `https://pkgs.omamobile.org/stable/$arch` (или `development`) | индекс и пакеты подписаны; ключи в пакете `omamobile-keyring` |
| `[omarchy]` | `https://pkgs.omarchy.org/stable/$arch` (`@OMARCHY_CHANNEL@`, по умолчанию `stable`; `edge` им не подходит) | индекс не подписан (`omarchy.db.sig` — 404), пакеты подписаны ключом Omarchy |
| `[core] [extra] [alarm] [aur]` | обычный mirrorlist Arch Linux ARM | как у нас |

`SigLevel = Required DatabaseOptional` в `[options]`, своих `SigLevel` у
репозиториев нет. Порядок у апстрима: `[omamobile]`, `[omarchy]`, затем Arch
Linux ARM (AGENTS.md: «so our Mesa and Omarchy's builds win»).

Ключи (проверено на ПК во временном GNUPGHOME, `files/keys/FINGERPRINTS`):

- Omamobile: ключ выпусков `20567593566EEEE2DD8864608632C8075EB94673`
  (ed25519, подключ до 2028-10-26) и прежний `6C84FE3D240709E70E27CC94B301F5EA62B249FE`.
  Ими подписаны индекс `[omamobile]` (VALIDSIG 2056…), `omamobile-keyring`,
  `omarchy-4.5.0-3`, `omarchy-settings-4.5.0-3`. Файл ключей —
  `packages/omamobile-keyring/omamobile.gpg`, пакет делает
  `pacman-key --populate omamobile`.
- Omarchy: `40DFB630FF42BCFFB047046CF0134EE680CAC571` (тот же, что прописан у
  Omamobile в `tools/lib/alarm.sh`) и `0C370F6E842C95CE724A651F8421F6BC798B6132`.
  Ими подписаны `omarchy-keyring-20261203-2` и `quickshell-…r7…-15`.
- Как у них доверяют ключу: образ собирается с ключами внутри контейнера, на
  телефоне `omamobile-firstboot` делает `pacman-key --init` и `--populate`
  (ключи приходят пакетами `omamobile-keyring` и `omarchy-keyring`). Нам нужен
  первый шаг руками: `pacman-key --add` и `--lsign-key` четырёх первичных ключей,
  потом установка двух пакетов ключей (шаг 5).

Каналы `[omamobile]`: 21.12 индексы `stable` и `development` побайтно одинаковы
(53 пакета). Пользователи ходят по `stable` (RELEASES.md §10, решение 9). Канал
`[omarchy]` — только `stable`.

### 1.2 Из чего состоит образ

`rootfs/build-inside` ставит три набора:

1. `rootfs/packages.base`: `base sudo openssh networkmanager ufw iptables-nft sddm
   … archlinuxarm-keyring omarchy-keyring omarchy omarchy-settings voxtype-bin`.
2. Полный список Omarchy (`/usr/share/omarchy/install/omarchy-base.packages` +
   `omarchy-aarch64.packages`) минус `rootfs/packages.omarchy-skip`: около 190
   имён (docker, libreoffice, chromium, obsidian, cups, plymouth…). По нашей
   оценке это ещё 1,8 ГиБ скачать и 5 ГиБ на диске. Нам не нужно.
3. `rootfs/packages.omamobile`: `omamobile-keyring omamobile-firstboot
   omamobile-omarchy omamobile-shell omamobile-voice omacam omamobile-apps
   omaphone omamessages omatel-agent omamobile-mirror libfprint neard mesa
   vulkan-panfrost hyprland libcamera libcamera-ipa gst-plugin-libcamera`, плюс
   пакет устройства и пакеты платы из `device/<codename>/device.conf`.

Закреплённые версии (`rootfs/packages.pinned`): `omarchy` и `omarchy-settings`
4.5.0-3 и `aquamarine 0.16.0-1` лежат в `[omamobile]` и за счёт порядка
побеждают `[omarchy]`. Пин aquamarine теперь устарел (см. п. 0.1).

Первая загрузка (`omamobile-firstboot`): ключи pacman, имя и часовой пояс,
пользователь (wheel, audio, video, input), SSH, **системные шаги установщика
Omarchy** (`install/{config,hardware,login,post-install}`: ufw «deny
incoming», cups, avahi, docker, oomd, правка PAM и т. д.), автовход SDDM,
затем `omarchy-provision-user --force --first-install` и
`omamobile-setup-user` от имени пользователя. Мы берём только пользовательскую
часть (скрипт `oma-user-setup`).

### 1.3 Что ставит `omarchy` и пишет ли он в дом пользователя

- Пакет `omarchy` 4.5.0-3 (82 МиБ): 555 программ в `/usr/bin/omarchy-*`,
  `/usr/share/omarchy/{bin,shell,themes,migrations,install}`, отметки миграций в
  `/etc/skel/.local/state/omarchy/migrations/` и три pacman-хука (запрет
  `-Syu`, пауза и перезагрузка конфигурации Hyprland при обновлении
  `omarchy-settings`). Системных юнитов нет. В домашние каталоги при
  установке **ничего не пишет**, и никакого установщика не запускает.
- Пакет `omarchy-settings` 4.5.0-3: файлы по умолчанию
  (`/usr/share/omarchy/default`, `/usr/share/omarchy/config`), **`/etc/skel`**
  (все dotfiles Omarchy: `~/.config/hypr/*.lua`, `~/.config/omarchy/shell.json`
  и т. д.; их получает только новый пользователь, то есть `oma`), сессия
  `/usr/local/share/wayland-sessions/omarchy.desktop`
  (`uwsm start -g -1 -e -D Hyprland hyprland.desktop`), `/usr/share/uwsm/env.d/10-omarchy`
  и много общесистемных файлов (таблица 1.4). Зависит от `plymouth`.
- Пользовательскую настройку делают программы, а не пакет:
  `omarchy-provision-user` (запускается явно; пишет только в `$HOME`: тема,
  каталоги, `~/.XCompose`, ссылки навыков агентов, браузер по умолчанию) и
  `omarchy-provision-first-run` при первом входе (включает пользовательские
  юниты `bt-agent`, `omarchy-sleep-lock` и др., темы GNOME через gsettings,
  уведомления). У существующего пользователя `alarm` ничего не перезаписывается.
- `omarchy update` у них обёрнут патчем 0012 в `omamobile-update`: тот откажет
  из-за нашего порядка репозиториев. Это хорошо: миграции Omarchy (системные
  правки) на этом телефоне не запускаются. Обновляемся обычным `pacman -Syu`.

### 1.4 Что из пакетов действует на всю систему и что с этим делаем

| Файл (пакет) | Что делает | Решение |
| --- | --- | --- |
| `usr/share/libalpm/hooks/00-omarchy-update-guard.hook` (omarchy) | запрещает `pacman -Syu` | NoExtract |
| `etc/sddm.conf.d/10-theme.conf`, `10-wayland.conf` (omarchy-settings) | приветствие SDDM на Hyprland, тема omarchy; перекрыли бы наш `10-plasma-mobile.conf` | NoExtract |
| `usr/lib/environment.d/10-omarchy-fcitx.conf` (omarchy-settings) | `QT_IM_MODULE=fcitx` всем | NoExtract |
| `etc/systemd/system.conf.d/10-faster-shutdown.conf` | `DefaultTimeoutStopSec=5s` всем службам (модему тоже) | NoExtract |
| `etc/udev/rules.d/60-omarchy-io-scheduler.rules` | kyber на всех `sd*` (UFS) | NoExtract |
| `etc/sysctl.d/90-omarchy-arp.conf`, `99-omarchy-sysctl.conf`, `etc/tmpfiles.d/omarchy-zswap.conf` | swappiness 150, BBR, dirty bytes, ARP | NoExtract |
| `etc/modprobe.d/omarchy-usb-autosuspend.conf` | usbcore autosuspend=-1 | NoExtract |
| `etc/NetworkManager/conf.d/omarchy-connectivity.conf`, `omarchy-wifi-powersave.conf` | проверка связи через ping.omacom.io, Wi-Fi без энергосбережения | NoExtract |
| `etc/systemd/resolved.conf.d/20-docker-dns.conf` | лишний слушатель для Docker | NoExtract |
| `usr/lib/systemd/zram-generator.conf.d/90-omarchy.conf` (+ `91-omamobile.conf` из omamobile-omarchy) | своп на zram | NoExtract |
| `usr/share/applications/mimeapps.list` (omarchy-settings), `etc/xdg/mimeapps.list` (omamobile-apps) | приложения по умолчанию для всех столов | NoExtract; содержимое в `/etc/xdg/hyprland-mimeapps.list` (только Hyprland) |
| `etc/systemd/logind.conf.d/10-ignore-power-button.conf` | `HandlePowerKey=ignore` | **оставляем**: без него в Hyprland кнопка питания выключила бы телефон; в Plasma кнопку берёт powerdevil (проверить на шаге 11) |
| `etc/systemd/logind.conf.d/20-inhibit-delay.conf`, `system.conf.d/20-*`, `user.conf.d/*`, `oomd.conf.d`, `resolved.conf.d/10-disable-multicast.conf`, `timesyncd.conf.d`, `sudoers.d/omarchy-*`, `xkb/rules/evdev`, `fonts/conf.d/50-omarchy.conf`, `profile.d/omarchy.sh`, `mkinitcpio.conf.d/*`, `limine-*`, `docker/`, `mpv/`, `gnupg/dirmngr.conf` | мелочи без влияния на Plasma и стек модема | оставляем |
| скрипт установки omarchy-settings: `/etc/os-release`, `/etc/nsswitch.conf`, `/etc/security/faillock.conf`, `/etc/plymouth/plymouthd.conf`, `/etc/skel/.bashrc` | перезапись при каждой установке и обновлении | первые три сохраняем до установки (`etc-keep save`) и возвращаем хуком после каждой транзакции omarchy-settings; остальные два безвредны |
| `plymouth` (зависимость omarchy-settings) | юниты загрузки и выключения | маскируем все `plymouth-*` (шаг 6): загрузка остаётся прежней |
| `usr/lib/systemd/system/timers.target.wants/omamobile-modules-cleanup.timer` (omamobile-omarchy) | через 10 мин после загрузки удаляет деревья модулей ядра, кроме текущего, закреплённых и двух новейших | NoExtract (наши ядра ставим руками) |
| `…/power-profiles-daemon.service.wants/omamobile-power-profile.service`, `power-profiles-daemon.service.d/10-omamobile.conf` | фальшивый драйвер ppd и потолки частот по профилю, и в Plasma тоже | NoExtract |
| `usr/lib/tmpfiles.d/omamobile-run.conf` | `/run` 0755 | оставляем (Omarchy 4.5 этого требует, у systemd так и есть) |
| `usr/share/libalpm/hooks/95-omamobile-omarchy-patches.hook` | накладывает их патчи на файлы Omarchy после каждого обновления `omarchy` | оставляем (затрагивает только `/usr/share/omarchy`) |
| `usr/lib/environment.d/20-omamobile-osk.conf`, `30-omamobile-screenshot.conf` (omamobile-shell) | окружение для всех пользователей | NoExtract; копии в `~oma/.config/environment.d/` |
| `usr/lib/systemd/user/graphical-session*.target.wants/omamobile-{setup-user,osk-guard,sleepd,doubletap,weather}` (omamobile-shell) | запускались бы и в сессии Plasma у alarm | NoExtract; те же ссылки в `~oma/.config/systemd/user/` |
| `etc/xdg/xdg-desktop-portal/hyprland-portals.conf`, `polkit-1/rules.d/49-omamobile-admin-self.rules`, порталы, D-Bus-службы | действуют только под Hyprland или безвредны (правило polkit: член wheel вводит свой пароль) | оставляем |
| `neard` (через omamobile-apps), `geoclue` | служба NFC не включена; geoclue по D-Bus | не включаем neard (на 9a опрос NFC в s2idle перезагружал телефон) |
| `libcamera*` из `[omamobile]` (0.7.2-4.23 новее 0.7.2-4 из extra) | заменит библиотеку для всей системы, если она стоит | принимаем (их сборка для Pixel); откат возвращает сборку Arch |

Полный список NoExtract с пояснениями: `stage/etc/pacman.d/linuxonpixel-omarchy-noextract.conf`.

### 1.5 Пакеты оболочки

Обязательные (`files/packages.txt`, версии в `files/packages-verified.tsv`):

| Пакет | Откуда | Версия 21.12 | Зачем |
| --- | --- | --- | --- |
| omarchy, omarchy-settings | [omamobile] (пин) | 4.5.0-3 | сам Omarchy |
| hyprland | [omamobile] | 0.57.0-3.7 | Hyprland 0.57 с их патчами: повтор DPMS, удержание кадра при повороте, поверхность блокировки при повороте |
| aquamarine | **extra** | 0.16.0-2 | см. п. 0.1 |
| quickshell | **[omarchy]** | 0.3.2.r7.g2b4501a-15 | сборка, с которой сделана оболочка Omarchy 4.5 (обе сборки на Qt 6.12) |
| uwsm | extra | 0.27.3-1 | запуск сессии |
| omamobile-omarchy | [omamobile] | 0.1.66-1 | патчи к Omarchy (PIN-клавиатура блокировки, кнопки, касание…), `lock-pam` |
| omamobile-shell | [omamobile] | 0.2.181-1 | профиль телефона: строка состояния, быстрые настройки, панель приложений, домашние экраны, клавиатура, жесты, `phone.lua` |
| omamobile-apps | [omamobile] | 0.2.4-1 | тянет omacam, omaphone, omamessages, omatel-agent, omamobile-settings, gnome-maps, loupe, geoclue, neard, pipewire-libcamera, libcamera из [omamobile] |
| omamobile-owl-widgets | [omamobile] | 0.1.3-1 | виджеты домашнего экрана |
| squeekboard | extra | 1.43.1-6 | экранная клавиатура (раскладки с рядом Mic/Paste/Emoji ставит omamobile-shell) |
| xdg-desktop-portal-{hyprland,gtk,gnome} | extra | | порталы; gnome даёт выбор файлов под узкий экран |
| grim, slurp, wl-clipboard, brightnessctl, pamixer, playerctl, imv, nautilus, xdg-utils, xdg-user-dirs, desktop-file-utils, mise-bin ([omarchy]), libsecret, gnome-keyring, hyprpicker, hyprsunset, wtype | extra/core/[omarchy] | | то, что вызывают оболочка, меню и `omarchy-provision-user` (без `xdg-user-dirs`, `mise` и `chromium` он останавливается) |
| noto-fonts, noto-fonts-emoji, woff2-font-awesome, ttf-jetbrains-mono-nerd-basic ([omarchy]), yaru-icon-theme ([omarchy]), gnome-themes-extra | | | шрифты и значки строки состояния |
| chromium | extra | 159.0.8154.112-1 | браузер по умолчанию у Omarchy (около 130 МиБ скачать) |

Экран блокировки — сама оболочка Omarchy (Quickshell, сессионная
блокировка) с PIN-клавиатурой из патча 0003 и PAM-файлом
`/etc/pam.d/omarchy-lock-password`. Отдельного пакета нет.

Необязательно: `omamobile-voice` (модель Whisper, 130 МиБ) и `voxtype-bin`
(голосовой ввод), `files/packages-optional.txt`.

Что заменяет пакеты Arch: только семейство `libcamera` (если стоит) и, при
явном выборе, `hyprland`/`quickshell`. Mesa, vulkan-panfrost и libfprint из
`[omamobile]` старше наших, pacman их не поставит, если не попросить явно
(`files/packages-never.txt`). Пакеты KDE ничем не заменяются; конфликтов с
plasma-mobile (порталы, агент polkit, сессия по умолчанию) нет: порталы
выбираются по `XDG_CURRENT_DESKTOP`, агент polkit у каждой сессии свой, сессию
выбирает наш `90-linuxonpixel-autologin.conf`.

### 1.6 Пакет устройства stallion (только в дереве PR)

Пакеты других телефонов (`omamobile-device-cheetah` и т. д.) не ставим. Из
`packages/omamobile-device-stallion` (0.1.15) для оболочки нужно:

| Файл PR | Для чего | Что делаем |
| --- | --- | --- |
| `uwsm/env.d/omamobile-stallion-graphics` | `AQ_DRM_DEVICES` = карта gs-decon, GL на panthor | переписан как `stage/usr/share/uwsm/env.d/90-linuxonpixel-stallion`: сам находит карту gs-decon (у нас нет `/run`-меток их старта графики) |
| `vendor/omamobile/shell-env.d/40-stallion-screen.conf` | радиус углов 145 px, ширина 1080, PIN-клавиатура вокруг сканера | взят как есть в `stage/usr/lib/omamobile/shell-env.d/` |
| `vendor/systemd/sleep.conf.d/10-omamobile.conf`, `system.conf.d/10-omamobile-reboot-watchdog.conf`, `udev/rules.d/10-omamobile-storage.rules`, `omamobile-stallion-aoc.service`, модемные юниты, `device.conf` | сон только s2idle, сторож перезагрузки, защита разделов, AoC, модем | **уже лежат у нас** (modem/stage-manifest.tsv) |
| `bin/omamobile-stallion-graphics-start` + `omamobile-stallion-graphics.service` + `display-manager.service.d/10-omamobile-stallion.conf` | безопасная загрузка драйверов GPU, экрана, Wi-Fi… до SDDM | не нужно: у нас драйверы поднимаются при загрузке, Plasma работает |
| `omamobile-stallion-trusty.service`, `modprobe.d/omamobile-stallion-fingerprint.conf` | Trusty для отпечатка | Trusty **не включать** (dualboot/REPORT.md B.3 п. 3). Сам modprobe-файл (blacklist `sg`, `goodix_fp`) полезен как защита, но к оболочке не относится |
| `service.d/10-omamobile-stallion-sleep-watchdog.conf`, `system-sleep/*` | сторожа служб и хуки на время сна | для оболочки не нужны; понадобятся, когда займёмся сном |
| `udev/rules.d/70-omamobile-dma-heap.rules`, `20-omamobile-torch.rules`, `72-omamobile-feedbackd.rules`, `70-omamobile-stallion-gpu-floor.rules`, `modprobe.d/omamobile-stallion-display.conf` (`screen_off=2`) | камера через libcamera, фонарик в быстрых настройках, вибрация, нижняя частота GPU, панель реально гаснет при DPMS | по желанию позже; действуют на всю систему |
| `etc/omamobile-mirrorlist` | адрес `[omamobile]` | свой `stage/etc/pacman.d/omamobile-mirrorlist` |

Своего `hypr/device.lua` у stallion нет. Масштаб 3 (360 логических точек по
ширине) ставит `omamobile-setup-user`; PR им и пользовался. На том же экране
Pixel 9a апстрим ставит `8 / 3` (405 точек) — можно попробовать позже.

Вырез камеры: строка состояния `omamobile.bar` высотой 44 точки, середина у
неё пустая нарочно (под вырез по центру). Боковые отступы под скругления:
`bar.cutoutLeft`/`bar.cutoutRight` в `~/.config/omarchy/shell.json` или
`/usr/share/omamobile/shell/bar-cutout.json`. По замерам PR (NOTES.md,
2026-11-28) отверстие — круг r 41,5 px в (540, 86), нижний край 42,5 точки:
укладывается в 44. Радиус углов для дока и панели берётся из `shell-env.d`.

## 2. Схема: второй пользователь и переключатель

```
SDDM (приветствие на kwin_wayland из 10-plasma-mobile.conf)
 └─ /etc/sddm.conf.d/90-linuxonpixel-autologin.conf  ← switch-shell копирует сюда
       plasma.conf:  User=alarm  Session=plasma-mobile   → Plasma Mobile как сейчас
       omarchy.conf: User=oma    Session=omarchy.desktop → uwsm → Hyprland + Quickshell
```

**Изолировано (у пользователя oma):** dotfiles Omarchy и профиль телефона в
`/home/oma`, `~/.config/environment.d` (метод ввода, порталы),
пользовательские юниты omamobile, тема, PIN блокировки (пароль oma).
**Только для сессии Hyprland:** `/usr/share/uwsm/env.d/90-linuxonpixel-stallion`
(uwsm в Plasma не участвует), `/etc/xdg/hyprland-mimeapps.list`,
`hyprland-portals.conf`, `shell-env.d`.
**Общесистемное и неизолируемое:** сами пакеты (около 200, в том числе
libcamera из `[omamobile]`), порядок репозиториев и ключи pacman,
`HandlePowerKey=ignore` в logind, правило polkit «wheel вводит свой пароль»,
маскированный plymouth, хук etc-keep, `/etc/pam.d/omarchy-lock-password`,
пакетные D-Bus-службы и порталы, NoExtract-список. Связь, звук, модем,
NetworkManager, Wi-Fi — общие для обоих пользователей, как и должно быть.

**Откат** (`files/bin/rollback-omarchy`): автовход на Plasma; удалить ровно те
пакеты, которых не было в снимке `pacman -Qq` из бэкапа; вернуть сборку Arch
для пакетов, пришедших из `[omamobile]` (libcamera); вернуть три файла `/etc`;
убрать файлы stage, строки из `pacman.conf`, ключи; по желанию удалить `oma`.
Если что-то пошло совсем не так: `etc.tar.gz` и списки пакетов из бэкапа.

**Вариант «заменить Plasma целиком»** (для сравнения, не рекомендую):
апстримный порядок репозиториев, полный список Omarchy (≈1,8 ГиБ, 5 ГиБ на
диске), их системные шаги (ufw, cups, avahi, docker…), один пользователь
`alarm` с автовходом в `omarchy.desktop`, удаление plasma-mobile и KDE. Плюсы:
ровно та конфигурация, которую апстрим проверяет на 10a (PR M2.7). Минусы:
необратимо без полного бэкапа, `[omarchy]` затеняет пакеты Arch для всей
системы, ufw с «deny incoming» отрежет SSH по Wi-Fi (у них SSH только на
usb0), без запасного пути при поломке. Делать только после того, как
вариант с двумя пользователями покажет, что оболочка устраивает.

## 3. Порядок работ (основной сеанс, root по SSH)

Обозначения: `$PHONE` — адрес SSH телефона (root), `K=/root/omarchy-kit`.
Перезагрузки и всё, что меняет экран, — только после согласия Кирилла;
перед сменой сессии предупредить (экран погаснет и загорится другой
оболочкой). Шаги 1–2 только читают; первое изменение — шаг 3.

### Шаг 0. Комплект на телефон

На ПК (без `src/`, он не нужен телефону):

```sh
cd ~/Projects/LinuxOnPixel
rsync -a --exclude src/ omarchy/ $PHONE:/root/omarchy-kit/
scp modem/stage-manifest.tsv $PHONE:/root/omarchy-kit/modem-stage-manifest.tsv
scp audio/stage-manifest.tsv $PHONE:/root/omarchy-kit/audio-stage-manifest.tsv
ssh $PHONE "cd /root/omarchy-kit && sha256sum files/keys/*.gpg && chmod 755 files/bin/*"
```

Ожидается: суммы ключей как в `files/keys/FINGERPRINTS`
(`e36e8b45…` omamobile.gpg, `9f8c649e…` omarchy.gpg). Иначе стоп.

### Шаг 1. Предполётная проверка (только чтение)

```sh
ssh $PHONE "$K/files/bin/preflight" | tee omarchy-preflight-before.txt
ssh $PHONE "$K/files/bin/verify-manifests $K/modem-stage-manifest.tsv $K/audio-stage-manifest.tsv"
```

Стоп, если:
- на `/` меньше 4 ГБ;
- строка `WARN Wi-Fi … psk-flags` (пароль Wi-Fi в KWallet у alarm: у oma сети
  не будет; сначала перевести подключение на системное хранение:
  `nmcli con modify <имя> 802-11-wireless-security.psk-flags 0 802-11-wireless-security.psk <пароль>` — с Кириллом);
- `WARN … enabled` у omamobile-fp / trusty / fprintd;
- в `/etc/sddm.conf` есть свой `[Autologin]`;
- среди карт нет `driver=gs-decon` и `driver=panthor` (тогда переписать
  `90-linuxonpixel-stallion` под фактические имена);
- `verify-manifests` нашёл изменения в нашем стеке (сначала понять, откуда).

Записать в журнал: `Linger` у alarm, включённые пользовательские юниты alarm
(есть ли `omamobile-speaker-orient`), текущие логind-настройки (есть ли уже
`HandlePowerKey`), установлен ли `libcamera`.

### Шаг 2. Бэкап

```sh
ssh $PHONE "$K/files/bin/backup-before-omarchy"
```

Ожидается последняя строка — путь `/var/backups/linuxonpixel/omarchy-<время>`,
размер обычно сотни МБ (основное — `home-alarm.tar.gz`). Запомнить как `$B`.
На ПК (места мало, около 11 ГБ) копируем малое:

```sh
mkdir -p ~/Projects/LinuxOnPixel/private/omarchy-backup
ssh $PHONE "cd $B && tar -cf - pacman-*.txt pacman.conf systemd-*.txt modules-trees.txt etc.tar.gz SHA256SUMS \$(ls var-lib-sddm.tar.gz 2>/dev/null)" \
  | tar -C ~/Projects/LinuxOnPixel/private/omarchy-backup -xf -
```

`home-alarm.tar.gz` копировать на ПК, только если он меньше 1 ГБ; иначе он
остаётся на телефоне (откат с телефона, root цел).

### Шаг 3. Система до текущего состояния Arch Linux ARM

Новые пакеты собраны под сегодняшний Arch Linux ARM, поэтому сначала обычное
обновление на старом `pacman.conf` (иначе частичное обновление):

```sh
ssh $PHONE "pacman -Syu --noconfirm"
```

Если обновились KDE, Mesa, systemd или Qt — перезапустить сеанс Plasma
(`systemctl restart sddm`, предупредив Кирилла) или перезагрузить (с его
согласия) и убедиться, что Plasma жива, прежде чем идти дальше. Стоп, если
Plasma после обновления не поднялась: это не про Omarchy, разбираться отдельно.

### Шаг 4. Наши файлы и защита /etc

```sh
ssh $PHONE "$K/files/bin/install-stage $K/stage $K/files/omarchy-stage-manifest.tsv"
ssh $PHONE "/usr/local/lib/linuxonpixel/etc-keep save && /usr/local/lib/linuxonpixel/etc-keep status"
```

Ожидается 13 строк `placed …`, затем `saved /etc/os-release` и ещё два, затем
три `same:`. Стоп при `belongs to package` или `exists with other content`.

### Шаг 5. Ключи и репозитории

```sh
ssh $PHONE "cd $K/files/keys && pacman-key --add omamobile.gpg && pacman-key --add omarchy.gpg && \
  for k in 20567593566EEEE2DD8864608632C8075EB94673 6C84FE3D240709E70E27CC94B301F5EA62B249FE \
           40DFB630FF42BCFFB047046CF0134EE680CAC571 0C370F6E842C95CE724A651F8421F6BC798B6132; do \
    pacman-key --lsign-key \$k; done"
ssh $PHONE "$K/files/bin/pacman-conf-omarchy add"
```

Ожидается порядок `[options]` (с Include NoExtract), `[omamobile]`, `[core]`,
`[extra]`, `[alarm]`, `[aur]`, `[omarchy]`. Проверка:

```sh
ssh $PHONE "pacman-conf --repo-list; pacman-conf NoExtract | wc -l"     # 6 репозиториев, 27 строк
ssh $PHONE "pacman -Syu"   # ответить n на вопрос, если он будет; смотрим, ЧТО предлагает
```

Ожидается: базы `omamobile` и `omarchy` скачались без ошибок подписи; есть
предупреждения `local (…) is newer than omamobile (…)` для mesa,
vulkan-panfrost (и libfprint, если стоит) — это нормально; к обновлению
предложено только семейство `libcamera*` (если оно стоит) или «there is
nothing to do». **Стоп**, если предлагается что-то ещё из `omamobile/` или
`omarchy/`, или `signature … is unknown trust`. Если всё так, повторить с
`--noconfirm` и поставить пакеты ключей:

```sh
ssh $PHONE "pacman -Syu --noconfirm && pacman -S --needed --noconfirm omamobile/omamobile-keyring omarchy/omarchy-keyring"
```

Ожидается `==> Appending keys from omamobile.gpg…`, `…omarchy.gpg`, без ошибок.

### Шаг 6. Пакеты

Сначала сухой прогон: что и откуда поставится.

```sh
ssh $PHONE "cd $K/files && pacman -S --needed --print --print-format '%r %n %v' \
  \$(grep -v '^#' packages.txt) | sort > /root/omarchy-plan.txt; wc -l /root/omarchy-plan.txt; \
  grep -E '^(omamobile|omarchy) ' /root/omarchy-plan.txt; \
  grep -E ' (mesa|vulkan-panfrost|vulkan-mesa-implicit-layers|libfprint|linux-omamobile|omamobile-(modem|modem-sit|mmd|gnss|audio|fingerprint|device-.*|boot-update|sensors)) ' /root/omarchy-plan.txt || echo 'none of the forbidden'"
```

Ожидается около 200 строк; из `omamobile` — omarchy, omarchy-settings,
hyprland, omamobile-{keyring,omarchy,shell,apps,owl-widgets,settings},
omacam, omaphone, omamessages, omatel-agent, libcamera, libcamera-ipa, neard;
из `omarchy` — quickshell, mise-bin, ttf-jetbrains-mono-nerd-basic,
yaru-icon-theme, omarchy-speedtest, omarchy-themes-intros (148 МиБ); `aquamarine`
из `extra`; последняя строка `none of the forbidden`. **Стоп** иначе.

Установка:

```sh
ssh $PHONE "cd $K/files && pacman -S --needed --noconfirm \$(grep -v '^#' packages.txt) 2>&1 | tee /root/omarchy-install.log | tail -40"
```

Ожидается в конце: `Applying Omamobile's patches to Omarchy...` без ошибки
(в `/var/log/omamobile/omarchy-patches.log` — applied), `LinuxOnPixel:
restoring os-release, nsswitch.conf and faillock.conf…` и строки `restored …`,
сообщение `omamobile-omarchy: 'omarchy update' now runs omamobile-update…`.
**Стоп** при `exists in filesystem` (значит, пакет задевает наш стек — не
форсировать), `unable to satisfy dependency`, `patch series does not apply`.

Сразу после:

```sh
ssh $PHONE "systemctl list-unit-files 'plymouth*' --no-legend | awk '{print \$1}' | xargs -r systemctl mask"
ssh $PHONE "/usr/local/lib/linuxonpixel/etc-keep status; \
  for f in /usr/share/libalpm/hooks/00-omarchy-update-guard.hook /etc/sddm.conf.d/10-wayland.conf \
    /usr/lib/environment.d/20-omamobile-osk.conf /usr/lib/systemd/system/timers.target.wants/omamobile-modules-cleanup.timer \
    /usr/lib/systemd/user/graphical-session.target.wants/omamobile-doubletap.service; do [ -e \$f ] && echo PRESENT \$f; done; \
  cat /etc/os-release | head -2; ls /etc/sddm.conf.d/; systemctl --global list-unit-files --state=enabled --no-legend | grep -i oma"
ssh $PHONE "$K/files/bin/verify-manifests $K/modem-stage-manifest.tsv $K/audio-stage-manifest.tsv /var/lib/linuxonpixel/omarchy-stage-manifest.tsv"
ssh $PHONE "cd $K/files && pacman -Qq \$(sed -n '/^# --- not installed/,/^# --- from Arch/p' packages-never.txt | grep -v '^#') 2>/dev/null; \
  pacman -Qi mesa vulkan-panfrost aquamarine | grep -E '^(Name|Version|Packager)'"
```

Ожидается: три `same:`; ни одной строки `PRESENT`; `os-release` Arch Linux
ARM; в `sddm.conf.d` только `10-plasma-mobile.conf` (и позже наш `90-…`);
глобально включённых юнитов oma… нет; `checked N entries: all ok`; пустой
вывод по запрещённым; mesa 1:26.3.2, aquamarine 0.16.0-2, упаковщик Arch Linux
ARM. **Стоп** и разбор при любом отличии.

### Шаг 7. Пользователь oma

PIN для экрана блокировки (4–16 цифр) спросить у Кирилла, в журнал не писать.

```sh
ssh $PHONE "OMA_PIN='<PIN>' /usr/local/lib/linuxonpixel/oma-user-setup" 2>&1 | tee omarchy-oma-setup.log
```

Ожидается: `created; groups: oma wheel audio video input …`, `password set`,
вывод `omarchy-provision-user` (тема Tokyo Night, `User finalization
complete.`), вывод `omamobile-setup-user`, в конце `done: monitor scale 3,
phone rules 1, profile marker yes`. **Стоп** на `failed`: в выводе будет
шаг Omarchy, который упал (чаще всего не хватает пакета — поставить и
запустить скрипт ещё раз, он повторяемый).

Проверка:

```sh
ssh $PHONE "ls -la ~oma/.config/environment.d ~oma/.config/systemd/user/*.wants; \
  grep -n 'omarchy_monitor_scale\|omarchy_gdk_scale' ~oma/.config/hypr/monitors.lua; \
  grep -n phone.lua ~oma/.config/hypr/looknfeel.lua; ls ~oma/.config/omarchy/plugins | head; \
  ls ~oma/.local/state/omarchy/toggles; cat ~oma/.config/omamobile/credential; ls -l /etc/pam.d/omarchy-lock-password"
```

Ожидается: два файла окружения; 4 ссылки в `graphical-session.target.wants`
и одна в `graphical-session-pre.target.wants`; масштаб 3, GDK_SCALE 3;
`dofile(".../hypr/phone.lua")`; ссылки `omamobile.*` на `/usr/share/omamobile/shell/plugins`;
`lock-keypad`, `suspend-off`; `pin`; PAM-файл есть. `lock-on-start` нет
(включим на шаге 12).

### Шаг 8. Включить Omarchy

Предупредить Кирилла: экран погаснет, через 10–30 с появится другая оболочка.

```sh
ssh $PHONE "switch-shell omarchy; sleep 25; switch-shell status"
```

Ожидается: `autologin is now oma / omarchy.desktop`, в статусе сессия
пользователя `oma` типа `wayland`. **Стоп** (и сразу `switch-shell plasma`), если сессии oma
нет через минуту: смотреть `journalctl -b -u sddm --since -5min` и
`journalctl _UID=$(id -u oma) --since -5min`.

### Шаг 9. Проверки сессии

Вспомогательная строка (подставляется в начало удалённых команд; `jq` ставится
с omamobile-shell):

```sh
H='u=$(id -u oma); sig=$(ls /run/user/$u/hypr | head -1); hc(){ runuser -u oma -- env XDG_RUNTIME_DIR=/run/user/$u HYPRLAND_INSTANCE_SIGNATURE=$sig hyprctl "$@"; }; qsp=$(pgrep -u oma -x qs || pgrep -u oma -x quickshell)'
```

```sh
# 1. Hyprland на панели: DSI-1 1080x2424, scale 3, transform 0 (поворота нет)
ssh $PHONE "$H; hc -j monitors | jq '.[] | {name,width,height,refreshRate,scale,transform}'"
# 2. окружение: AQ_DRM_DEVICES = карта gs-decon (/dev/dri/card1 по шагу 1),
#    LIBGL_ALWAYS_SOFTWARE=0, QSG_RHI_BACKEND=opengl; у оболочки ещё OMAMOBILE_SCREEN_CORNER_RADIUS=145
ssh $PHONE "$H; tr '\\0' '\\n' < /proc/\$(pgrep -u oma -x Hyprland)/environ | grep -E '^(AQ_|LIBGL|GALLIUM|QSG|QT_QUICK)'; tr '\\0' '\\n' < /proc/\$qsp/environ | grep -E '^(OMAMOBILE_|QSG|QT_QUICK)'"
# 3. рисует GPU: в журнале Hyprland Mali-G715 / Panfrost, не llvmpipe;
#    renderD128 открыт у Hyprland и у оболочки (qs/quickshell)
ssh $PHONE 'grep -iE "renderer|llvmpipe|panfrost|mali|EGL" /run/user/$(id -u oma)/hypr/*/hyprland.log | head -20'
ssh $PHONE 'for p in $(pgrep -u oma); do ls -l /proc/$p/fd 2>/dev/null | grep -q renderD128 && cat /proc/$p/comm; done'
# 4. нагрузка в покое: Hyprland и оболочка единицы процентов (сотни = программная отрисовка, риск Р3)
ssh $PHONE 'top -b -n1 -u oma | head -15'
# 5. касание: сенсорный экран в списке Hyprland (FT3683U); Кирилл листает приложения
ssh $PHONE "$H; hc devices | sed -n '/Touch/,/Tablet/p'"
# 6. оболочка: процесс есть, плагины omamobile.* подключены; Кирилл видит строку
#    сверху (время, Wi-Fi, батарея; середина пустая под вырез), свайп снизу открывает приложения
ssh $PHONE "$H; ps -o pid,etime,cmd -p \$qsp; ls -l ~oma/.config/omarchy/plugins"
# 7. экранная клавиатура: squeekboard запущен, ключ включён (true); Кирилл: касание
#    поля (поиск, Chromium) показывает клавиатуру, двойное касание полоски внизу тоже
ssh $PHONE 'pgrep -u oma -a squeekboard; runuser -u oma -- env XDG_RUNTIME_DIR=/run/user/$(id -u oma) gsettings get org.gnome.desktop.a11y.applications screen-keyboard-enabled'
# 8. звук: приёмники AoC те же, что у alarm; Кирилл слышит видео или тон
ssh $PHONE 'runuser -u oma -- env XDG_RUNTIME_DIR=/run/user/$(id -u oma) wpctl status | sed -n "/Sinks/,/Sources/p"'
# 9. сеть: Wi-Fi подключён и виден в быстрых настройках
ssh $PHONE 'nmcli -t dev'
# 10. сам не уснёт: нет переключателя omamobile-sleep, sleep.target masked
ssh $PHONE 'ls ~oma/.local/state/omarchy/toggles; systemctl is-enabled sleep.target'
# 11. отпечаток не тронут: службы не активны, модулей trusty/goodix нет
ssh $PHONE 'systemctl is-active omamobile-fp fprintd 2>&1; lsmod | grep -E "^(trusty|goodix)" || echo no-trusty-modules'
```

Руками у Кирилла:
- короткое нажатие питания гасит экран и блокирует, следующее будит с
  PIN-клавиатурой; удержание открывает системное меню. **Стоп**, если
  телефон начал выключаться: `HandlePowerKey` не тот (`systemd-analyze cat-config systemd/logind.conf`);
- PIN открывает блокировку. Если нет: `switch-shell plasma`, разбирать
  `/etc/pam.d/omarchy-lock-password`;
- скругления углов и вырез: значки строки не под стеклом. Подстройка —
  `bar.cutoutLeft`/`bar.cutoutRight` (логические точки) в
  `~oma/.config/omarchy/shell.json`, затем `omarchy-restart-shell` от oma;
- уведомление Omarchy «настроить отпечаток» не принимать.

### Шаг 10. Звонки и SMS

Приложения Phone (omaphone) и Messages (omamessages) говорят с
`omatel-agent` (`org.omamobile.Phone1`, `org.omamobile.Messages1`, D-Bus
сеанса oma), а он — с **API ModemManager на системной шине**
(`org.freedesktop.ModemManager1`: `Modem.Voice` ListCalls/CreateCall/
DeleteCall/HangupAll/HoldAndAccept/HangupAndAccept, `Call` Start/Accept/
Hangup/SendDtmf, `Modem.Messaging` List/Create/Delete, `Sms.Send`, `Sim`,
`Modem3gpp`, `Modem.Signal`; сверено с исходником omatel v0.2.4 в
`src/omatel-v0.2.4/crates/omatel-mm/src/proxies.rs`). Наш форк
`omamobile-mmd` (`/usr/lib/omamobile-mmd/mm_api.py`) экспортирует все эти
интерфейсы, методы и сигналы. Значит, без изменений приложения будут
работать ровно настолько, насколько работает наш стек под plasma-dialer.
Звук разговора: omatel умеет `callaudiod` (необязательно); строка
состояния читает `/run/omamobile-sit/state.json` нашего sitd напрямую.

```sh
ssh $PHONE 'busctl --system tree org.freedesktop.ModemManager1 | head; \
  journalctl _UID=$(id -u oma) --since -10min | grep -i -E "omatel|ModemState" | tail'
```

Ожидается: объект модема виден, omatel пишет состояние модема (не
`no-modem`). Кирилл: исходящий и входящий звонок, SMS туда и обратно.
Учесть: SMS, пришедшие, пока активна сессия oma, сохранит omatel, а не
spacebar у alarm (у каждого своя база).

### Шаг 11. Обратно в Plasma (обязательно один раз сразу)

```sh
ssh $PHONE "switch-shell plasma; sleep 25; switch-shell status"
```

Ожидается сессия пользователя `alarm` типа `wayland`. Кирилл проверяет: Plasma как раньше,
кнопка питания гасит экран, клавиатура, звук, Wi-Fi. Проверить, что в
окружении Plasma нет хвостов Omarchy:

```sh
ssh $PHONE 'tr "\0" "\n" < /proc/$(pgrep -u alarm -x kwin_wayland)/environ | grep -E "QT_IM_MODULE|GTK_USE_PORTAL|OMARCHY|INPUT_METHOD"; \
  runuser -u alarm -- env XDG_RUNTIME_DIR=/run/user/$(id -u alarm) systemctl --user list-units --no-legend "omamobile*" "omarchy*"'
```

Ожидается: нет `GTK_USE_PORTAL=1`, `INPUT_METHOD=none|fcitx`,
`QT_IM_MODULE=fcitx`; единиц `omamobile*`/`omarchy*` нет. Допустим только
`OMARCHY_PATH` из `/etc/profile.d/omarchy.sh` (безвредно). **Стоп**, если Plasma не вернулась: восстановить из бэкапа
`/etc/sddm.conf.d` и запустить `rollback-omarchy` (раздел 4).

После этого выбор оболочки — `switch-shell omarchy|plasma` когда угодно.

### Шаг 12. По желанию, когда всё работает

- Блокировка после входа, как на телефоне: `touch ~oma/.local/state/omarchy/toggles/lock-on-start` (от имени oma).
- Голос: `pacman -S --needed $(grep -v '^#' files/packages-optional.txt)`.
- Масштаб 405 точек: в `~oma/.config/hypr/monitors.lua` `local omarchy_monitor_scale = 8 / 3` и `omarchy_gdk_scale = 1`, затем `hyprctl reload`.
- Панель реально гаснет при DPMS (`gs_decon screen_off=2`), фонарик, вибрация,
  камера: файлы из PR (таблица 1.6), каждый действует и на Plasma.

### Шаг 13. Обновления потом

- Обычный `pacman -Syu` (запрет Omarchy вырезан). `omarchy update` и пункт
  «Update» оболочки не использовать: откажут из-за порядка репозиториев, и
  это правильно.
- Никогда `pacman -S mesa`, `omamobile/mesa`, `--overwrite`, `-Syuu`.
- Если `-Syu` пишет `hyprland: requires libhyprgraphics.so=7` (или другой
  `libhypr*.so`/`libaquamarine.so`): Arch Linux ARM сменил версию библиотек
  раньше, чем `[omamobile]` пересобрал Hyprland. Варианты: подождать
  пересборку (`pacman -Sy; pacman -Si omamobile/hyprland`), обновить остальное
  с `--ignore <библиотека>` на день-два, или временно взять `extra/hyprland`
  (без их патчей DPMS). Plasma это не затрагивает, но блокирует общее
  обновление — помнить.
- После каждого обновления `omamobile-shell` сверить две копии окружения в
  `~oma/.config/environment.d` с `packages/omamobile-shell/environment.d/` и
  новые NoExtract-кандидаты: `pacman -Ql omamobile-shell omamobile-omarchy omarchy-settings | grep -E 'environment.d|\.wants/|/etc/'`.

## 4. Откат

```sh
ssh $PHONE "$K/files/bin/rollback-omarchy $B"            # сухой прогон: что удалится
ssh $PHONE "$K/files/bin/rollback-omarchy $B --yes"      # сам откат (oma остаётся)
ssh $PHONE "$K/files/bin/rollback-omarchy $B --yes --purge-user"   # и oma с домом
ssh $PHONE "systemctl list-unit-files 'plymouth*' --no-legend | awk '{print \$1}' | xargs -r systemctl unmask"   # если plymouth остался
```

Ожидается в конце `package set is the one from the backup`. Остатки, которые
проверить руками: `/etc/*.pacsave` (скрипт их перечислит),
`/etc/sddm.conf.d/90-linuxonpixel-autologin.conf` (после отката указывает на
Plasma, можно удалить), `/var/lib/linuxonpixel`, `/var/log/omamobile`. Крайний
случай: `tar -xpzf $B/etc.tar.gz -C /` только для отдельных файлов, не целиком.

## 5. Риски и неизвестное

| # | Риск | Насколько | Что делаем |
| --- | --- | --- | --- |
| Р1 | Hyprland из `[omamobile]` собран под конкретные `libhypr*.so`; когда Arch Linux ARM их меняет, `pacman -Syu` всей системы останавливается (у апстрима так было 26.11) | вероятно в течение недель | шаг 13; откат снимает проблему |
| Р2 | Пин `aquamarine 0.16.0-1` в `[omamobile]` устарел; наш `extra/aquamarine` дальше будет «новее», и обновления aquamarine из Arch pacman не возьмёт (первый репозиторий с этим именем — `[omamobile]`) | проверено, что сейчас так | при сообщениях про `libaquamarine.so` — `pacman -S extra/aquamarine` вручную |
| Р3 | GPU и экран раздельно. PR проверял на 10a Hyprland 0.57.2 + aquamarine 0.16 + **их Mesa 26.2.4**: отрисовка на panthor. У нас Mesa 26.3.2 из Arch (Panfrost на G715 уже работает в Plasma), их ядро и наше из одних исходников. Не проверено | средне | если `llvmpipe` или чёрный экран: 1) в `~oma/.config/uwsm/env` `export AQ_DRM_DEVICES=/dev/dri/card1:/dev/dri/card0`; 2) убрать `AQ_DRM_DEVICES` совсем; 3) `AQ_NO_MODIFIERS=1`. Каждый раз `switch-shell omarchy` |
| Р4 | В Mesa от Arch нет их патча 0002 («image BOs не приватные на panthor»): GTK 4 приложения (omacam, Loupe, Nautilus, Phone) могут падать при экспорте текстур (`drmPrimeHandleToFD() failed (err=22)`, у них падал GNOME Snapshot) | неизвестно | смотреть журнал при первом запуске; ставить их Mesa — нет (она меняет Plasma); вариант `GSK_RENDERER=cairo` для отдельных приложений |
| Р5 | Патч Hyprland на повтор DPMS писали под их ядро; у нас `gs_decon` без `screen_off=2` (кадры чёрные, панель не спит) | низко | экран гаснет — уже хорошо; полное выключение панели позже |
| Р6 | Сон: у нас `sleep.target` замаскирован; `omamobile-sleepd` ждёт переключателя (он выключен), кнопка питания только гасит и блокирует; `omarchy-sleep-lock` держит задерживающий ингибитор — безвредно | низко | «нормальный сон» — отдельная работа; хуки PR из `system-sleep/` и сторожа служб понадобятся тогда |
| Р7 | Отпечаток и Trusty: общий с Android RPMB. Ничего из omamobile-fingerprint, device-stallion, fprintd-регистрации | высоко при нарушении | `packages-never.txt`; приглашение Omarchy «настроить отпечаток» не принимать; плагин отпечатка оболочки без fprintd просто молчит |
| Р8 | Наши файлы модема и звука: пакеты оболочки их не задевают (сверено по `omamobile.files`: конфликты только у modem, modem-sit, mmd, gnss, audio и device-* — их не ставим) | проверено | `verify-manifests` после каждой транзакции |
| Р9 | `HandlePowerKey=ignore` на всю систему: в Plasma кнопку берёт powerdevil через ингибитор; если на этом телефоне Plasma полагалась на logind, кнопка в Plasma перестанет гасить экран | неизвестно | проверка на шаге 11; если сломалось — Plasma Mobile настраивается на «выключить экран» сама, иначе убрать файл и в Omarchy жить без него нельзя (телефон выключится) |
| Р10 | Пароль Wi-Fi в KWallet у alarm, `permissions=user:alarm` | неизвестно | шаг 1 |
| Р11 | Пересечение сеансов: если у alarm включён linger, его PipeWire и службы Plasma (spacebar, plasma-dialer) продолжают работать при сессии oma; SMS и звонки ловит тот агент, что активен | неизвестно | шаг 1 смотрит `Linger`; при `yes` — `loginctl disable-linger alarm` по решению Кирилла |
| Р12 | `oma` в wheel: если в sudoers `%wheel NOPASSWD`, у oma root без пароля (как у alarm) | как сейчас у alarm | решить с Кириллом |
| Р13 | Omarchy держится на 4.5.0-3, пока `[omamobile]` не переведёт пин; `[omarchy]` уже 4.6.1. Ставить 4.6 из `[omarchy]` нельзя: патчи Omamobile к нему не проверены | — | порядок репозиториев это обеспечивает |
| Р14 | Копии файлов, убранных NoExtract, устаревают при обновлениях omamobile-shell | низко | шаг 13 |
| Р15 | `plymouth` из зависимостей: замаскирован; если когда-нибудь появится в initramfs — не наш случай (initramfs свой) | низко | — |
| Р16 | Строка состояния 44 точки, нижний край отверстия камеры 42,5 точки (по оверлею Android), с запасом 1,5 точки; на глаз не проверено | низко | `bar.cutout*`, шаг 9 |

**Проверено по живым репозиториям 21.12.2026:** наличие и версии всех 40
пакетов из `packages.txt` для aarch64 (`files/packages-verified.tsv`),
подписи индекса `[omamobile]` и пакетов `omarchy`, `omarchy-settings`,
`omamobile-keyring`, `omarchy-keyring`, `quickshell` на закреплённых ключах,
sha256 пакетов Omarchy совпадают с `rootfs/packages.pinned`, разрешимость
зависимостей (включая неразрешимый `[omamobile]` aquamarine), отсутствие
файловых конфликтов выбранных пакетов с нашими манифестами модема и звука
(по `omamobile.files`), набор API ModemManager в omatel v0.2.4 против нашего
`omamobile-mmd`, состав и скрипты пакетов `omarchy`/`omarchy-settings`,
порядок чтения `uwsm/env.d` (uwsm 0.27.3).

**Не проверено (только на телефоне):** что Aquamarine с нашим ядром и Mesa
26.3.2 рисует на panthor; что `omarchy-provision-user` проходит без полного
списка Omarchy (добавлены `xdg-user-dirs`, `mise-bin`, `chromium`, но
какой-то шаг может захотеть ещё пакет); поведение кнопки питания в Plasma
после `HandlePowerKey=ignore`; GTK 4 на Mesa без патча 0002; реальный вид
строки состояния у выреза; работа звонков через omatel на нашем стеке
(совпадение API проверено, поведение — нет); размер установки на телефоне
(оценка 0,7 / 1,7 ГиБ сделана против типового набора Plasma Mobile, а не
против `pacman -Qq` телефона).

## 6. Файлы комплекта

- `files/packages.txt`, `packages-optional.txt`, `packages-never.txt`, `packages-verified.tsv`
- `files/keys/omamobile.gpg`, `omarchy.gpg`, `FINGERPRINTS`
- `files/bin/preflight` (только чтение), `backup-before-omarchy`, `install-stage`,
  `pacman-conf-omarchy` (add/remove/show, проверен на копии стокового pacman.conf
  и через `pacman-conf`), `verify-manifests`, `rollback-omarchy` (по умолчанию сухой прогон)
- `files/omarchy-stage-manifest.tsv` — что `install-stage` кладёт, с sha256
- `stage/etc/pacman.d/omamobile-mirrorlist`, `linuxonpixel-omarchy-noextract.conf`,
  `hooks/zz-linuxonpixel-etc-keep.hook`
- `stage/etc/linuxonpixel/shells/plasma.conf`, `omarchy.conf` (автовход SDDM)
- `stage/usr/local/bin/switch-shell`
- `stage/usr/local/lib/linuxonpixel/oma-user-setup`, `etc-keep`
- `stage/usr/share/uwsm/env.d/90-linuxonpixel-stallion` (AQ_DRM_DEVICES, GL)
- `stage/usr/lib/omamobile/shell-env.d/40-stallion-screen.conf` (из PR)
- `stage/etc/xdg/hyprland-mimeapps.list`
- `stage/usr/local/share/linuxonpixel/oma-home/.config/environment.d/*` (копии из omamobile-shell)
- `pkgbuilds/linuxonpixel-{modem-sit,device-stallion,kernel-stallion}/PKGBUILD` — черновики для `[linuxonpixel]` (раздел 7.4), не собирались
- `src/` (не для телефона): индексы репозиториев, файл-список `[omamobile]`,
  проверенные пакеты `omarchy`, `omarchy-settings`, ключей, двух сборок
  quickshell, клон omatel v0.2.4

## 7. Omamobile как основная система: два пути

### 7.1 Путь 1: переделать нынешнюю систему на месте

1. Разделы 3.0–3.11 как есть: Omarchy у пользователя `oma`, Plasma у `alarm`,
   `switch-shell` для отката. Несколько дней пожить.
2. Наши файлы, сейчас положенные руками, перевести в пакеты `[linuxonpixel]`
   (7.3, 7.4). Это можно делать и до шага 3.
3. Убрать Plasma: `switch-shell omarchy`, затем
   `pacman -Rns plasma-mobile plasma-workspace kwin plasma-dialer spacebar …`
   по списку из `pacman -Qqe` бэкапа (KDE-пакеты, которых не требуют наши и
   их пакеты; сначала `pacman -Rns --print`). `rootfs/etc/environment.d/10-kwin-drm.conf`,
   `/etc/xdg/plasmamobilerc`, пресет Plasma, `10-plasma-mobile.conf` убрать
   (кроме `[General]`/`[Wayland]` с KWin для приветствия SDDM: заменить на
   Omarchy-приветствие или просто оставить автовход; приветствие телефону не
   показывается). Пользователь `alarm` остаётся для SSH; можно переименовать
   `oma` или оставить.
4. После удаления Plasma часть NoExtract можно снять (zram, sysctl Omarchy,
   mimeapps, переменные окружения в `/usr/lib/environment.d`) — каждое
   решение отдельно; оставить навсегда: запрет `-Syu` (00-omarchy-update-guard),
   SDDM-файлы Omarchy (если автовход наш), `10-faster-shutdown.conf` (модем),
   таймер чистки модулей (до пакета ядра 7.4), `power-profile` (пока не проверен
   на нашем CPU).

Скачать: около 0,7 ГиБ (раздел 0) плюс наши пакеты (мегабайты). Труд: этап
1 — полдня с проверками; пакеты 7.4 — 1–2 дня; снятие Plasma — час, но
только после недели без возвратов. Плюс: ничего не теряется (прошивки
Google в `/usr/lib/firmware/updates`, извлечённый chroot модема, NV-файлы,
подключения NetworkManager, ключи SSH, настройки звука остаются на месте).
Минус: система будет «Arch с их пакетами», а не их образ; отличия
(порядок репозиториев, NoExtract) описаны здесь.

### 7.2 Путь 2: свежий корень их инструментами на наш dm-linear

Как это делается у них: `tools/build-packages --local stallion` (пакет
устройства из дерева PR, подпись локальным ключом), `tools/fetch-published`
(53 пакета `[omamobile]`), затем `DEVICE=stallion KERNEL_OUT=<наша сборка>
tools/build-rootfs --local stallion` → `omamobile-rootfs-stallion-<дата>.img.zst`
(ext4, метка `omamobile-root`, без пользователя; `firstboot.conf` даёт их
установщик). Наш `KERNEL_OUT` подходит по форме: `build/cache/ubuntu-mobile/kernel/out-stallion`
с `modules-<release>.tar.zst`; пакет stallion не несёт загрузочных файлов
(в `install` нет `OMAMOBILE_BOOT_FILES`), поэтому `linux-omamobile` и
`omamobile-boot-update` в образ не попадут — это нам и нужно.

Что мешает здесь, на ПК (проверено только чтением):
- в `/proc/sys/fs/binfmt_misc/` нет обработчика `qemu-aarch64` (только
  `DOSWin`); их `tools/lib/alarm.sh` без него останавливается
  (`alarm_require_binfmt`). Зарегистрировать его — действие от root на ПК
  (`qemu-user-static-binfmt` или `docker run --privileged … binfmt`), решает
  Кирилл. Docker 29.9 есть и работает без sudo;
- место: тарбол Arch Linux ARM (около 0,7 ГиБ), кэш пакетов полного набора
  Omarchy (около 2,2 ГиБ по нашей оценке), сырой образ и его копия в томе
  Docker (по 4–6 ГиБ). На ПК свободно около 11 ГиБ — впритык, без запаса;
- время: pacstrap под qemu-user (у них 22 мин на быстром ноутбуке; у нас,
  вероятно, около часа), Hyprland/Mesa не пересобираем (берём готовые).

Что из НАШЕГО надо перенести и как оно встанет рядом с их пакетами:

| Наше | Где сейчас | Как в пути 2 |
| --- | --- | --- |
| initramfs с корнем на DSU через dm-linear и защитой UFS (`usbroot/init`, `usbroot/dsu/dsu.{table,sha256,uuid}`, `kbuild/build-usbroot`) | `vendor_kernel_boot_b` | **остаётся нашим**, их initramfs не берём: их сторож хранилища открывает запись в `userdata` целиком и растягивает корень `resize2fs` до всего `userdata` — для нас это f2fs Android, порча всех данных. Наш init проверяет метку `pixel-data` и UUID ext4: образ не «прошивать», а распаковать файлами в нашу ФС (или mkfs с той же меткой и UUID) |
| udev `10-linuxonpixel-ufs-ro.rules` (+ `linuxonpixel-ufs-guard`) | руками, modem/stage | в `linuxonpixel-device-stallion` (7.4); их `10-omamobile-storage.rules` из пакета stallion остаётся рядом (разные имена файлов) |
| ядро (те же исходники pixelinux/linux-omamobile, выпуск `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89`) | модули руками в `/usr/lib/modules` | `KERNEL_OUT` для build-rootfs кладёт тот же архив модулей; дальше — пакет `linuxonpixel-kernel-stallion` (7.4). Их пакет ядра называется `linux-omamobile` с выпуском `…-omamobile-g<sha>`: не ставить |
| форк `omamobile-modem-sit` (CS-звонки `lib/cs.py`, `radio_power = sit`, разрешённые типы сети, `follow_screen` по DRM DPMS) | руками, 34 файла | пакет `linuxonpixel-modem-sit` с `provides/conflicts/replaces` (7.4) вместо их `omamobile-modem-sit`; build-rootfs его не знает — ставим после или кладём в `out/stallion/repo` (`--import`) и добавляем имя в `ROOTFS_PACKAGES` |
| `omamobile-modem` 0.1.29, `omamobile-mmd` 0.1.5, `omamobile-gnss` 0.2.12 из дерева c47c6621 (без наших правок, кроме двух помеченных «changed» в манифесте) | руками | их пакеты из `[omamobile]` (0.1.29, 0.1.5, 0.2.13) — после сверки, что наши файлы совпадают с пакетными (`verify-manifests` против распакованных пакетов) |
| звук: 34 файла `omamobile-audio` из c47c6621 + наши `linuxonpixel/audio/*`, сервис проверки, TI-профили из linux-firmware-ti | руками | их `omamobile-audio` (0.5.22) после сверки + маленький `linuxonpixel-audio-stallion` с нашими скриптами; `ti_sp_tuning-stallion.bin` из образа Google — **не в пакет**, только извлечение на телефоне |
| порог частоты GPU `/etc/tmpfiles.d/pixel-gpu-min-freq.conf` (467 МГц) | руками | в `linuxonpixel-device-stallion` как `/usr/lib/tmpfiles.d/…`; их udev-правило на 419 МГц оттуда убрано |
| `allow_tx=1` (`/etc/modprobe.d/pixel-display.conf`) | руками | там же |
| сон выключен (сейчас маски `sleep.target` и др.) | руками | там же, `sleep.conf.d/20-linuxonpixel-nosleep.conf` (`AllowSuspend=no`) вместо масок |
| прошивки Google (`/usr/lib/firmware/updates`: Wi-Fi, AoC, сенсоры), chroot модема (`/usr/lib/omamobile-vendor/*`), NV-резервы | руками / `tools/extract-vendor-*` | не пакеты; их `tools/phone-provision` знает только cheetah и raven — переносить нашими скриптами |

Что должно оставаться выключенным, пока Android делит телефон (касается обоих
путей; проверено по пакетам и коду):
- `omamobile-fingerprint`, `omamobile-stallion-trusty.service`,
  `omamobile-fp`/storageproxyd: запись суперблока Trusty в RPMB ломает
  отпечатки и Gatekeeper Android (dualboot/REPORT.md B.3 п. 3);
- `linux-omamobile` + `omamobile-boot-update`: хук пишет `boot_b`,
  `init_boot_b`, `vendor_boot_b`, `vendor_kernel_boot_b`, `dtbo_b` при
  `AUTO_WRITE=yes` в `/etc/omamobile/boot-update.conf` (файла нет → не пишет,
  но и пакеты не нужны); `vendor_kernel_boot_b` — наш init, он затёрся бы;
- их `tools/install-phone`, установщик в браузере, `install-link`: пишут
  `userdata` и загрузочные разделы, ставят активный слот — никогда;
- их initramfs (`omamobile-device-*` с boot files): `resize2fs` на `userdata`;
- `omamobile-firstboot`: разделы не трогает (пользователь, SSH, ufw с
  «deny incoming» и SSH только на `usb0` — у нас SSH и по Wi-Fi, поправить
  правило; системные шаги Omarchy), можно, но с нашим `firstboot.conf`;
- модем: их NV-оверлей отказывает, если разделы NV не `ro`, и пишет только в
  `/var` — совместим с нашим стражем; `mark-slot-b`/`devinfo` не используем.

Скачать в пути 2: около 3 ГиБ на ПК (тарбол, кэш, сборочный образ) и около
2,2 ГиБ в образ; труд: 2–4 дня (binfmt, местный ключ, пакет stallion,
сборка, перенос прошивок и chroot, первая загрузка через запасной сетевой
корень `usbroot.nbd`, распаковка образа в `/dev/mapper/linuxroot`, наши
пакеты сверху). Вариант без qemu на ПК: выполнить их `rootfs/build-inside`
(pacstrap по тем же спискам) прямо на телефоне в каталог, затем подменить
корень из сетевой загрузки — меньше места на ПК, но это уже почти путь 1.

### 7.3 Репозиторий `[linuxonpixel]`

- **Место в `pacman.conf`:** сразу после `[omamobile]`:
  `[omamobile] → [linuxonpixel] → core/extra/alarm/aur → [omarchy]`.
  Наши пакеты носят свои имена (`linuxonpixel-*`) с `provides/conflicts/replaces`,
  поэтому им не нужно стоять первыми: замена их пакета на наш делается через
  `replaces`, а не через порядок. `omamobile-update` (то, что делает
  `omarchy update`) требует `[omamobile]` первым и `[omarchy]` раньше Arch
  Linux ARM (`repository_order()` в `omamobile-omarchy/bin/omamobile-update`):
  с `[linuxonpixel]` вторым первое условие сохраняется; второе мы нарушаем
  сознательно (раздел 1.4), поэтому `omarchy update` откажет — обновляемся
  `pacman -Syu`.
- **Как доставлять:** не HTTP с ПК, а копия на телефоне:
  `Server = file:///var/lib/linuxonpixel/repo/$arch`, заливка с ПК
  `rsync -a --delete out/linuxonpixel/ $PHONE:/var/lib/linuxonpixel/repo/`
  (как их «local»-канал и `tools/repo-push`). Почему: `pacman -Syu`
  прерывается целиком («failed to synchronize all databases»), если хоть одна
  база недоступна; `python3 -m http.server` на 10.72.10.1 означал бы, что
  телефон без ПК не обновляется. Если всё же HTTP: два `Server` (USB
  10.72.10.1 и адрес ПК в Wi-Fi), служба пользователя systemd на ПК, порт
  только в локальную сеть.
- **Подпись:** свой ключ (их аналог `tools/local-key-init`), без пароля, в
  `private/linuxonpixel-gnupg/` (в git не входит), `makepkg --sign`,
  `repo-add -s -k <ключ>`; на телефоне `pacman-key --add` + `--lsign-key`,
  `SigLevel` по умолчанию (`Required DatabaseOptional`). `SigLevel = Optional
  TrustAll` проще, но тогда пакет от root ставит всё, что окажется в
  каталоге или придёт по сети на этот адрес; с `file://` риск ниже (писать
  туда может только root), но ключ стоит пять минут — подписываем.
- **Сборка без sudo на ПК:** их `tools/build-packages` (Docker + qemu-user в
  контейнере Arch Linux ARM) здесь сейчас не запустится — нет binfmt (7.2).
  Без эмуляции: всё, где нет компилятора, собирается на ПК обычным
  `makepkg` под fakeroot с `CARCH=aarch64 makepkg --nodeps` — форк
  modem-sit (Python и shell), пакет устройства без C-утилит, пакет модулей
  ядра (готовый архив), наш звук; `repo-add` есть на ПК (CachyOS). Что с
  компилятором (C-утилиты stallion: `reboot-to`, `stallion-tcpc-switch`,
  `stallion-speaker-tuning`) — `makepkg` на самом телефоне (нужен
  `base-devel`) или после регистрации binfmt их инструментом как есть.

### 7.4 Первые пакеты

Черновики (не собирались) — `omarchy/pkgbuilds/`:

| Пакет | Отношение к их пакету | Что будет при `pacman -Syu` / `omarchy update` |
| --- | --- | --- |
| `linuxonpixel-modem-sit` (`pkgbuilds/linuxonpixel-modem-sit/PKGBUILD`) | `provides=omamobile-modem-sit=<ver>`, `conflicts`, `replaces` | рекомендую. `-Syu` один раз предложит заменить их пакет нашим и больше не вернёт его, при любом порядке репозиториев; `omamobile-mmd` и пакет устройства довольны `provides`. `omarchy update` откажет из-за порядка (не из-за пакета) |
| (вариант) то же имя `omamobile-modem-sit`, свой `pkgrel` (`0.3.58-1.1`) | замещает по имени | pacman берёт пакет из **первого** репозитория, где есть имя, версии между репозиториями не сравнивает: работает, только пока `[linuxonpixel]` стоит раньше `[omamobile]` — а это ломает требование `omamobile-update` и при пропаже нашего репозитория молча вернёт их версию без CS-звонков. Не рекомендую |
| `linuxonpixel-device-stallion` (`pkgbuilds/linuxonpixel-device-stallion/PKGBUILD`) | собирается из каталога пакета PR (их `install`), минус Trusty, guards/graphics-start, порог 419 МГц, mirrorlist, setup-system и C-утилиты; плюс страж UFS, `ufs-guard`, `linuxonpixel-modem.conf`, порог 467 МГц, `allow_tx`, запрет сна, наш env для uwsm. `provides=(omamobile-device omamobile-modem-policy omamobile-sitd-policy omamobile-device-stallion)`, `conflicts=(omamobile-device omamobile-device-stallion …)` | их пакета stallion в `[omamobile]` нет; когда появится, наш его не пустит (`conflicts`). PR в апстрим потом — как изменения к их `omamobile-device-stallion` (опция «телефон с Android рядом») |
| `linuxonpixel-kernel-stallion` (`pkgbuilds/linuxonpixel-kernel-stallion/PKGBUILD`) | модули нашего ядра, `conflicts=(linux-omamobile omamobile-boot-update)`; загрузочные образы не несёт | деревья модулей получают владельца — их таймер чистки и Arch-хук их не тронут; прошивка `vendor_kernel_boot`/`boot`/`dtbo` остаётся ручной |
| `linuxonpixel-audio-stallion` (не начат) | наши скрипты и сервис проверки рядом с их `omamobile-audio` | после сверки наших 34 файлов с их пакетом |
| исправление переключателя задач plasma-mobile | только если Plasma остаётся | при решении «жить на Omamobile» не делаем |

Переход с ручных файлов на пакеты — по одному пакету: снять файлы,
перечисленные в манифесте (`modem/stage-manifest.tsv`, `audio/…`) для этого
пакета, и в той же сессии `pacman -U`/`-S` пакет (никогда `--overwrite '*'`);
`verify-manifests` после — строки «OWNED by linuxonpixel-…» теперь норма для
этих путей. Модем перед этим остановить так, как требует AGENTS.md
(перезагрузка вместо `restart`).

### 7.5 niri потом

Оболочка Omarchy 4.5 привязана к Hyprland: 13 из её QML-файлов импортируют
`Quickshell.Hyprland`, вызовы `hyprctl` для рабочих столов, клавиатуры,
DPMS. omamobile-shell тоже: 18 файлов (`omamobile-launch` — «одно приложение
на экран» через exec-правила Hyprland и рабочие столы, жест «назад»,
`omamobile-keys` и кнопки в `hypr/phone.lua`, конфигурация на Lua Hyprland,
DPMS через `hyprctl dispatch`). Сам Quickshell переносим (слои wlr-layer-shell,
сессионная блокировка ext-session-lock и т. п. есть в niri), а вот модуля
IPC niri в Quickshell 0.3 из коробки нет. Значит: запустить niri второй
сессией (как сейчас `oma`) для проб приложений — час; перенести на niri
оболочку Omamobile — это порт слоя Hyprland (окна, рабочие столы, кнопки,
DPMS) на IPC niri и его KDL-конфигурацию, недели, а не день. Omarchy
официально только на Hyprland.

### 7.6 Что выбрать

Путь 1. Он даёт тот же набор пакетов, что их образ (их образ — это pacstrap
тех же пакетов), сохраняет всё, что мы вытащили из Android и настроили для
модема и звука, не требует binfmt и 6–8 ГиБ на ПК, и в каждый момент
откатывается. Путь 2 чище по происхождению, но на нашем телефоне всё равно
придётся заменить их initramfs, их способ установки и первой загрузки, их
защиту хранилища — то есть всё, что отличает их образ от «Arch + их пакеты».
К пути 2 есть смысл вернуться, если апстрим примет поддержку «телефона с
Android рядом» (DSU-корень) — тогда наши пакеты станут их пакетами.

Нельзя узнать без телефона: точный `pacman -Qq` и что из KDE снимется без
хвостов; совпадают ли наши ручные файлы модема и звука с пакетами
`[omamobile]` байт в байт (нужна распаковка их пакетов и сверка на ПК — можно
сделать и без телефона по манифестам, следующий шаг); работает ли наш init с
корнем, где стоят их пакеты (должен — ему важны только метка и UUID ФС);
размеры прошивок и chroot модема для переноса в пути 2.
