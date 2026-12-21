# Задание: Wi-Fi на связи во время сна (Pixel 10a, наш Linux)

Отвечай и пиши отчёт по-русски. Работа только на этом ПК, по исходникам.

## Жёсткие запреты

- Не подключаться к телефону и не трогать его никак: никаких `adb`, `fastboot`, `ssh`, `telnet`, `scp`, `nc` на 10.72.10.x / 192.168.10.x, никаких последовательных портов (`/dev/ttyACM*`).
- Никакого `sudo`, никаких команд, спрашивающих пароль.
- Писать только в `/home/delarun/Projects/LinuxOnPixel/wifi-sleep/`. Всё остальное только читать.
- Не читать и не упоминать `/home/delarun/Projects/LinuxOnPixel/private/`.
- В сеть только на чтение открытых исходников (kernel.org, lore.kernel.org, github, android.googlesource.com). Ничего никуда не отправлять.
- Не запускать `git commit`, `git push`; рабочее дерево ядра не менять: патчи проверять через `git apply --check`, компилировать на копии, как в `deep-sleep/build.sh`.

## Цель

На нашем Linux на Google Pixel 10a (stallion, чип zumapro / Tensor G4) Wi-Fi должен оставаться подключённым к точке доступа, пока телефон спит (s2idle), и будить телефон по входящему трафику, как в Android: чип работает на своей прошивке, основной процессор спит, пробуждение идёт по отдельной линии. Иначе во сне не приходят уведомления. Слова владельца: «это надо чинить».

## Факты на сегодня

- Ядро `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89`, исходники `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources` (на основе mainline), сборка с `.config` в `…/kernel/out-stallion`. Как собирается итоговое дерево устройств: `cpuidle/build.sh`, `cpuidle/REPORT.md`. Декомпилированные стоковые деревья: `cpuidle/out/stock/stock-0.dts … stock-3.dts`.
- Чип Wi-Fi: Broadcom BCM4383 на PCIe (`wlp1s0`, PCI `0000:01:00.0`), драйвер mainline `brcmfmac` + `brcmfmac_wcc`, прошивка положена вручную в `/usr/lib/firmware/updates`. В системе NetworkManager + wpa_supplicant (iwd установлен, но не работает).
- Сон s2idle без модема работает: 10 из 10 минутных снов, пробуждение по RTC и по кнопке питания. Стоят хуки сна порта. Хук Wi-Fi сейчас **выгружает** `brcmfmac` перед каждым сном и загружает после: файл `sleep/proposed/omamobile-stallion-wifi.networkmanager`, в его шапке причина: на Pixel 9a (тот же чип) «brcmfmac sends D3, the chip loses its firmware in sleep, and on resume brcmfmac finds that and probes it again». С файлом `/etc/omamobile/wifi-keep-across-sleep` модуль остаётся загруженным, но чип всё равно теряет состояние, так что сети во сне нет в обоих случаях.
- Зонд PMU на телефоне (только чтение) показал, что разрешения пробуждения в чипе нулевые: `WAKEUP_INT_EN = 0`, `WAKEUP2_INT_EN = 0`, `EINT_WAKEUP_MASK[0..2] = 0` (отчёт `deep-sleep/phone/probe-report-20261221-default.txt`). При этом s2idle будится RTC (прерывание PMIC) и кнопкой (gpio-keys), потому что для s2idle достаточно обычного прерывания Linux с `enable_irq_wake`.
- Твои же прошлые работы: `sleep-modem/REPORT.md` (модем: та же задача с `cp2ap_wakeup`), `deep-sleep/REPORT.md` §1.3 и патч `deep-sleep/patches/0002-…` (маски EINT).
- Образцы: `upstream/omamobile/` (`device/tegu/WIFI-PLAN.md` — запуск Wi-Fi на 9a и заметки про сон; `device/tegu/SLEEP-PLAN.md`; `device/cheetah/*` — как ведёт себя BCM4389 на Pixel 7 Pro во сне: остаётся ли там Wi-Fi на связи; `AGENTS.md`) и дерево порта под 10a `build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a/` (`device/stallion/*.md`, `packages/omamobile-device-stallion`). Открытые исходники Google: `dualboot/src/google-modules-soc-gs`; недостающее скачай на чтение в `wifi-sleep/ref/` (стоковый драйвер Wi-Fi bcmdhd для этого чипа, `pcie-exynos-rc.c`, плата stallion/tegu: узел wlan с `wl_host_wake`, `wl_reg_on`, настройки PCIe).

## Что выяснить (с файлами и строками; отделяй проверенное от предположений)

1. **Как это делает Android.** Какие линии питания и GPIO остаются включёнными во сне (`WL_REG_ON`, состояние канала PCIe: L1.2, L2/L3 с сохранением питания чипа?), как устроено пробуждение (`WL_HOST_WAKE` как источник пробуждения), что bcmdhd настраивает перед сном (фильтры пакетов / APF, разгрузка ARP и ND, keepalive, пропуск DTIM, режим PM, `wowl`, D3), что делает корневой порт PCIe во сне для канала Wi-Fi в отличие от канала модема.
2. **Почему чип теряет прошивку под нашим ядром.** Найди точный механизм: снимается ли `WL_REG_ON` (регулятор или GPIO в нашем дереве, pwrseq, suspend корневого порта), выключается ли корневой порт PCIe в `suspend_noirq` (`pcie-gs201*.c`, `phy-zuma-pcie` в нашем дереве: путь suspend/resume для экземпляра Wi-Fi, сравни с экземпляром модема `pcie-gs201-cp.c`), отключается ли домен питания HSI, подаётся ли PERST#, что видит `brcmfmac` (`brcmf_pcie_pm_enter_D3`, `brcmf_pcie_pm_leave_D3`, ветка «device lost its state» в `drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c`).
3. **Что умеет mainline brcmfmac.** WoWLAN (`brcmf_cfg80211_suspend`, `brcmf_configure_wowl`, нужные возможности прошивки `wowl`, `wowl_nd`, `wowl_gtk`; подключено ли это для PCIe или только для SDIO), внешняя линия пробуждения (есть ли для PCIe), `brcmfmac_wcc`, энергосбережение, разгрузка ARP/ND, фильтры пакетов. Что нужно проверить на телефоне, чтобы узнать, объявляет ли прошивка эти возможности.
4. **План по этапам** от дешёвого к сложному, каждый проверяется на телефоне отдельно и откатывается:
   - **Этап A, без изменения ядра:** что можно попробовать существующими средствами (оставить модуль загруженным, `iw phy … wowlan enable`, `802-11-wireless.wake-on-wlan` в NetworkManager, `power/wakeup` у устройства и порта PCIe, `d3cold_allowed`) и по каким строкам журнала понять, сохранил ли чип состояние.
   - **Этап B:** изменения ядра и дерева устройств, чтобы чип сохранял питание, а канал переживал сон или поднимался без сброса; патчи там, где путь ясен.
   - **Этап C:** пробуждение процессора: `WL_HOST_WAKE` как прерывание с пробуждением (у brcmfmac для PCIe такого нет: предложи наименьший патч или маленький драйвер платформы с `enable_irq_wake` и `pm_wakeup_event`, либо PCIe PME/WAKE#), и зависимость от масок EINT в чипе (нужны ли они для s2idle или только для глубокого SYS_SLEEP).
   - **Этап D:** расход и гигиена трафика: интервал DTIM, разгрузки, фильтр, чтобы широковещательный шум не будил телефон каждую секунду; как считать пробуждения.
   Для каждого этапа: готовые файлы в `wifi-sleep/` (патчи проходят `git apply --check`, затронутые `.c` компилируются, оверлеи собираются, скрипты с комментарием в шапке; сборочный скрипт `wifi-sleep/build.sh`), точные команды на телефоне, ожидаемый вывод, признаки остановки, откат.
5. **Честная оценка:** достижимо ли «на связи в s2idle с пробуждением по пакету» на этом чипе с mainline brcmfmac, сколько неизвестного без железа, и запасной вариант, если нет.

## Что сдать

- `wifi-sleep/REPORT.md`: в начале итог на 10–15 строк (механизм потери состояния, что сток делает иначе, план, какой этап можно попробовать сегодня без перепрошивки, риски, что не выяснено), дальше пункты 1–5.
- Заготовки в той же папке.
- В итоговом ответе: тот же краткий итог и список файлов с тем, что собрано и чем проверено.
