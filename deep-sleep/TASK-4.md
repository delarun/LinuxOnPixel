# Продолжение 4: проба 3B-1 — PSCI SYSTEM_SUSPEND не вернулся, сработал WDT

Запреты прежние. Отвечай по-русски.

## Что было (21.12.2026, 22:19)

- Ядро с патчами 0003–0008 (0007/0008 — AOD панели и self refresh `gs-decon`, к сну не относятся; `self_refresh=N`, `aod_mode=0` во время пробы). Загрузка без модема (cpif не загружен), `brcmfmac`/`pcie_gs201` выгружены, `gs_decon.screen_off=2`, DPMS off.
- Модуль f6f06652…: при загрузке «last progress: none … magic=0x00000000» (это первая загрузка после перепрошивки, нормально), «lpm_init=0 wdt=READY trace=READY».
- `sys-sleep-check.sh --stage 3-psci-probe --sec 15 --wdt 45`. Последние строки ядра (сохранились в `console-ramoops-0`, файл `deep-sleep/phone/3b1/console-ramoops-0`):
  `PM: suspend entry (deep)` → `Disabling non-boot CPUs …` → CPU7..1 killed → `zumapro-sys-sleep: entering SYS_SLEEP on cpu0: seq=1 saved=0 inform=0 skip_enter=1 wdt=45s wake_en=0x00000000/0x00000000 eint=0xfffbffff/0x02ffffdf pre apdn=0 mifdn=0`. Дальше ничего.
- Через ~45 с тёплый сброс: `RST_STAT: 0x1 - CLUSTER0_NONCPU_WDTRESET`, `Reboot reason: 0xcbea - APC Watchdog Early`. Журнал ядра в ramoops сохранился (WDT работает как задумано).
- Загрузчик напечатал `[DSS] PSCI Breadcrumbs(v2.0): Core0: 00004a0f / 00000000`, `Core1..7: 0000460f / 00000000`, `[LNXDBG] WDT FIQ info … N/A`, `[BL31] Invalid bl31 log reserved region: bypass`.
- После загрузки модуль: «last progress: none (… magic=0x00000000 head0=0x00000000)», `prev_trace: none` — буфер `debug-tail@fd7ff000+0x800` не пережил тёплый сброс (затёрт загрузчиком или не та область), хотя ramoops пережил.
- Сброс WDT тоже тратит попытку загрузки слота B («AB Decision: decrement active slot boot retry»).

## Важное замечание

В пробе `skip_enter=1`, поэтому `WAKEUP_INT_EN` не записан: `wake_en=0x00000000/0x00000000`. Если прошивка всё же увела SoC в сон по `SYSTEM_SUSPEND` (независимо от `CPU_INFORM=0`), разбудить его было нечем — и это не отличить от зависания. Проверь по открытым источникам TF-A / Google (`exynos-pm`, `psci` breadcrumbs, `pmucal`), что означает breadcrumb `0x4a0f` у ядра 0 против `0x460f` у остальных (вероятно, коды состояния PSCI: CPU_OFF против SYSTEM_SUSPEND), и действительно ли BL31 zumapro на `SYSTEM_SUSPEND` без `CPU_INFORM=SLEEP` отказывает/возвращает или всё равно уходит в сон.

## Что нужно

1. Расшифровать breadcrumbs и сказать, где был BL31.
2. Исправить диагностику прогресса так, чтобы она переживала тёплый сброс WDT (раз ramoops переживает — писать метки в ramoops: например, в pmsg-область ramoops или через `pstore` API, или в другую `no-map` область, которую загрузчик не трогает; проверь по `console-ramoops-0`, что делает ABL с `debug-tail`).
3. Пересмотреть пробу 3B-1: с какими масками пробуждения её делать, чтобы «не вернулся» однозначно значил зависание, а не отсутствие источника пробуждения (например, оставить `WAKEUP_INT_EN` как в стоке + RTC).
4. Учитывая, что в первой попытке 3B (с узкой маской, `wake_en=0x11/0x40010`) не будила ни RTC, ни кнопка, а здесь WDT показал, что хотя бы домен CL0/MISC был под питанием через 45 с (сработал WDT), — что это говорит о состоянии SoC в обоих случаях?
5. Предложи следующий шаг с оценкой риска. Каждая попытка с WDT стоит одну загрузку слота B (их 3, после — откат в Android).

## Что сдать

Краткий итог: расшифровка, вывод о состоянии SoC, исправленная диагностика, следующий шаг. Файлы и сборка.
