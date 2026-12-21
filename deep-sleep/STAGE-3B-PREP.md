# Подготовка к этапу 3B (первый живой вход в SYS_SLEEP на Pixel 10a)

Дата: 21.12.2026. Источники: результаты этапов 1A/3A на железе ([TASK-2.md](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/TASK-2.md), [deep-path-20261221.log](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/deep-path-20261221.log)), исходники нашего ядра `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89` и открытое ядро Google `android-gs-tegu-6.1-android16`.

---

## 1. Разбор 6 отказов `tensor_sec_reg_write(): SMC failed: -22`

### Почему возникали ровно 6 ошибок на каждый сон

1. **Что вызывалось.** `samsung_pinctrl_suspend()` (`drivers/pinctrl/samsung/pinctrl-samsung.c:1371-1375`) вызывает `drvdata->suspend(bank)` (`gs101_pinctrl_suspend`) **по одному разу на каждый банк**, а не один раз на контроллер. На `stallion` в DTB ровно **6 банков** имеют `eint_type == EINT_TYPE_WKUP` и `interrupt-controller` (`bank->irq_chip != NULL`, `pinctrl-exynos.c:830-832`):
   - `pinctrl_alive` (`154d0000`): `gpa4`, `gpa6`, `gpa7`, `gpa8` (**4**);
   - `pinctrl_custom_alive` (`15060000`): `gpn0` (**1**);
   - `pinctrl_far_alive` (`154e0000`): `gpa5` (**1**).
2. **Какой SMC вызывался (не атомарный).** `gs101_pinctrl_set_eint_wakeup_mask()` (`pinctrl-exynos.c:622-645`) вызывает `regmap_write()`, который напрямую вызывает `tensor_sec_reg_write()` (`gs101-pmu.c:571-583`) — обычный неатомарный `SMC_CMD_PRIV_REG` (`0x82000504`, `TENSOR_PMUREG_WRITE = 1`, адрес `0x15460000 + offset`). `tensor_set_bits_atomic()` и `tensor_is_atomic()` участвуют только в `regmap_update_bits()` (`tensor_sec_update_bits`, `gs101-pmu.c:638-645`) и здесь вообще не вызывались.
3. **Сравнение со стоком Google.** Стоковый `exynos_pmu_write()` (`ref/gs/drivers/soc/google/exynos-pmu-if.c:58-61`) → `set_priv_reg()` (`exynos-pd_el3.c:40-50`) делает **точно такой же** неатомарный SMC `0x82000504` (`PRIV_REG_OPTION_WRITE = 1`), но `set_priv_reg()` **не печатает** `res.a0`, а `exynos_set_wakeupmask()` (`exynos-pm.c:156-158`) игнорирует возврат. Поэтому в Android тот же `-EINVAL` на `0x3a88` оставался невидимым.
4. **Доказательство по считанным маскам с телефона, что `0x3a80` и `0x3a84` прошли, а падает только `0x3a88`:**
   - `0x3a80` (`EINT_WAKEUP_MASK`) = `0xfffbffff` = `~BIT(18)` (`gpa4-0`, `key-power`, `eint_num=18`) — **SMC прошёл** (`0`).
   - `0x3a84` (`EINT_WAKEUP_MASK2`) = `0x02ffffdf` = `0x03ffffff & ~BIT(5) & ~BIT(24)`:
     - бит 5 (глобальный EINT `32+5=37`) = `gpa8-3` (`usb_tcpc`, `eint_num=34+3=37`);
     - бит 24 (глобальный EINT `32+24=56`) = `gpa5-6` (`bt_host_wake`, `eint_num=50+6=56`);
     - биты 26..31 (глобальные `58..63`) читаются как `0` (RAZ/WI), потому что на `zumapro` всего **58** EINT-линий (`gpa0..10` = `0..49`, `gpa5` = `50..57`) — **SMC прошёл** (`0`).
   - `0x3a88` (`EINT_WAKEUP_MASK3`) = `0x00000000`, хотя драйвер писал `eint_wake_mask_values[2] = 0xffffffff`. На `zumapro` (в отличие от `gs101`, где было 67 EINT) регистра `0x3a88` в белом списке записей EL3 нет → EL3 возвращает `-22` (`-EINVAL`).
   - **Итого:** `6 банков × 1 отказ на 0x3a88 = ровно 6 строк tensor_sec_reg_write(): SMC failed: -22`.

### Исправление

- **Патч ядра** [0005-pinctrl-samsung-zumapro-drop-EINT_WAKEUP_MASK3-and-d.patch](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/patches/0005-pinctrl-samsung-zumapro-drop-EINT_WAKEUP_MASK3-and-d.patch) (накатывается чисто поверх текущих `0001`+`0002` в `K/`, можно либо добавить как `0005`, либо влить в вашу `0004`):
  - `zumapro_wkup_irq_chip.eint_num_wakeup_reg = 2` (только `0x3a80`, `0x3a84`);
  - в `gs101_wkup_irq_set_wake()` граница проверяется по `our_chip->eint_num_wakeup_reg * 32`;
  - в `gs101_pinctrl_suspend()` запись масок `exynos_set_wakeup()` выполняется 1 раз на контроллер (на первом `EINT_TYPE_WKUP`-банке с `irq_chip`), а переключение фильтра на аналоговый по-прежнему идёт на каждом `EINT_TYPE_WKUP`-банке;
  - в `gs101-pmu.c` регистр `ZUMA_EINT_WAKEUP_MASK3` (`0x3a88`) перенесён в `zuma_pmu_ro_registers[]` (читать для диагностики можно, случайная запись отклоняется в regmap без SMC `-22`).
- **Модуль** [zumapro-sys-sleep.c](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c): убрана запись `0x3a88` в ветке `eint_mask_override`, добавлена проверка кодов возврата `regmap_write` для всех масок пробуждения и печать фактических `eint=0x.../0x...` перед входом в `SYS_SLEEP`.

---

## 2. Готовность подсистем к этапу 3B

| Пункт | Нужно для 1-го входа 3B? | Статус и детали |
|---|---|---|
| **Патч 0005** (убрать `0x3a88`) | **Да (желательно до 3B, либо убедиться что `0x3a80/0x3a84` уже пишутся)** | Готов, проверен `git apply --check` и компиляцией (`W=1` 0 предупреждений). Даже без 0005 `0x3a80`/`0x3a84` реально записывались, но 0005 убирает 6 SMC-ошибок и лишние записи. |
| **Патч 0004 (`ufs-exynos` IOCC + ACG на resume)** | **Да — обязательно для 3B** | Готов, проверен. В `SYS_SLEEP` домен `HSI2` обесточивается, и при выходе `sysreg_ufs + 0x710` (IOCC shareability) и `HCI_IOP_ACG_DISABLE` сбрасываются; в текущем `K/drivers/ufs/host/ufs-exynos.c:1898-1919` их восстановления ещё нет. `spm_lvl=5` уже по умолчанию в `zuma_ufs_drv_init()` (`ufs-exynos.c:270`). |
| **Патч 0003 (`CPU_INFORM` cpuhp/cpuidle)** | **Нет (не обязателен для 3B)** | Готов, но на 3A ядра 1–7 уже чисто выключались/включались через PSCI без него (`CPU_INFORM0=0`), а `zumapro-sys-sleep.ko` сам пишет `CPU_INFORM(0)=4` перед входом в `SYS_SLEEP` и `0` при выходе. Оставить выключенным (`zuma_cpu_hint=0`) до отдельного этапа. |
| **Оверлей этапа 2 (`zumapro-sys-sleep-pdn.dtbo`)** | **Нет (не обязателен для 3B без модема)** | Готов (`out/zumapro-sys-sleep-pdn.dtbo`). `zumapro-sys-sleep.ko` мапит `0x15470000` напрямую через `ioremap`, а `pin-con-pdn = PREV` в оверлее нужен для 8 линий модема S5400 и `ble-dbo` (в 3B модем не запускается). |
| **Маски `WAKEUP_INT_EN` (`0x3944`) и `WAKEUP2_INT_EN` (`0x3964`)** | **Да — КРИТИЧНО (найдена ловушка RTC!)** | В стоке `0x3944 = 0x0001d0bf`, `0x3964 = 0x000001f0` (полярность `1 = разрешено`, подтверждено SICD `0x0ff00000`/`0x0`). **ВАЖНО:** `/dev/rtc0` на Pixel 10a — это **внешний PMIC `s2mpg14-rtc`** (`sec-acpm.c` / `rtc-s5m.c`, GIC SPI 74 через `VGPIO2AP` `0x15090000`), а **НЕ** внутренний SoC RTC (бит 0 `RTC_ALARM` в `0x3944`)! Будильник `s2mpg14-rtc` будит AP через **`VGPIO2PMU_EINT` (бит 18 `0x00040000` в `0x3964`)** и/или **`MAILBOX_APM2AP` (бит 4 `0x00000010` в `0x3964`)** (подтверждено `exynos-pm.c:52-55` и опытом на `cheetah/SUSPEND-PLAN.md:2058`). Поэтому узкая маска с одним битом `0x1` в `0x3944` **не разбудила бы телефон по RTC**! Для 3B в профиле `--wake narrow` задано: `0x3944 = 0x00000011` (`RTC_ALARM` + `EINT` для кнопки Power `gpa4-0`), `0x3964 = 0x00040010` (`MAILBOX_APM2AP` + `VGPIO2PMU_EINT`), `eint_mask0 = 0xfffbffff` (только `gpa4-0`), `eint_mask1 = 0xffffffff`. |
| **Экран (`gs-decon` + `panel-google-tg4c`)** | **Высокий риск — погасить перед 3B!** | У `gs-decon` и `panel-google-tg4c` **нет системных PM-ops** (поэтому экран не гас на 3A). Если оставить скан-аут активным, DMA `DPP0` из DRAM может заблокировать `MIF`/`SYS_SLEEP` или повесить шину при снятии питания `DPU`/`TOP`. Перед 3B перевести экран в DPMS off при `gs_decon.screen_off=2` (останавливает фреймы и усыпляет панель). После реального `SYS_SLEEP` регистры `DECON0`/`DSIM0` обнулятся и экран останется **чёрным** (это ожидаемо до этапа 4) — судить о выходе нужно по USB/SSH, логу на UFS или `pstore`. |
| **AoC (`aoc_core`)** | **Оставить загруженным (не делать `rmmod`)** | AoC — отдельный always-on домен, работает во время сна (`aoc_core_suspend/resume` только считают слоты). В профиле `--wake narrow` биты `MAILBOX_AOCA322AP/AOCF12AP/AOCP62AP` (5..7 в `0x3964`) выключены, чтобы сенсоры AoC не вызывали ранних пробуждений на первом тесте. |
| **Wi-Fi и Модем** | **Выгружены / не запускались** | Модем в 3B не запускать с момента загрузки (`cpif` отклоняет сон с `-EBUSY`, если CP хоть раз стартовал и был остановлен). Wi-Fi выгрузить: `modprobe -r brcmfmac_wcc brcmfmac pcie_gs201`. |
| **Trusty (`trusty_core`, `trusty_irq`)** | **Готов (уже проверено на 3A)** | При системном сне (`cpuhp_tasks_frozen=true`) `trusty_cpu_down()` паркует `nop_thread` и пропускает отключение CPU 1–7; `trusty_irq_cpu_down/up()` отключают/включают per-CPU IRQ. На CPU0 при `PSCI SYSTEM_SUSPEND` за сохранение/восстановление Secure World отвечает TF-A. |
| **GICv3 / S2MPU (`CTRL0`)** | **Неизвестно без железа** | `irq-gic-v3.c` восстанавливает только GICR/ICC через `cpu_pm`, но не GICD (Distributor). В Android GICD и S2MPU обычно восстанавливает TF-A на выходе из `SYSTEM_SUSPEND`. Если TF-A этого не делает — проявится на 3B (подвисание после `SYS_SLEEP wake!` или отсутствие IRQ после возврата). |

### Расшифровка стоковых битов `WAKEUP_INT_EN` (`0x3944` = `0x0001d0bf`) и `WAKEUP2_INT_EN` (`0x3964` = `0x000001f0`)

- **`0x3944` (`0x0001d0bf`):** биты `0` (`RTC_ALARM`), `1` (`RTC_TICK`), `2` (`TRTC_ALARM`), `3` (`TRTC_TICK`), `4` (`EINT`), `5` (`EINT_FAR`), `7` (`RESERVED`, наследие `MAILBOX_AOC2AP`), `12` (`EXT_PCIE_GEN3_2L`), `14` (`EXT_PCIE_GEN3_1L1`), `15` (`RESERVED`), `16` (`USB_REWA`).
- **`0x3964` (`0x000001f0`):** биты `4` (`MAILBOX_APM2AP`), `5` (`MAILBOX_AOCA322AP`), `6` (`MAILBOX_AOCF12AP`), `7` (`MAILBOX_AOCP62AP`), `8` (`MAILBOX_DBGCORE2AP`). Бит `18` (`VGPIO2PMU_EINT` = `0x00040000`) в стоке `0`, но для 3B его **стоит включить**, чтобы `s2mpg14-rtc` разбудил чип по любому из двух путей (`VGPIO2PMU_EINT` или `MAILBOX_APM2AP`).

---

## 3. Точный порядок первого входа 3B и чтение pstore / FLEXPMU_DBG

1. **Прошить ядро** с патчами `0001` + `0002` + `0004` (UFS IOCC/ACG) + `0005` (убрать `0x3a88`) в `boot_b`. Скопировать на телефон обновлённые [zumapro-sys-sleep.ko](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/out/zumapro-sys-sleep.ko) и [sys-sleep-check.sh](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/tools/sys-sleep-check.sh).
2. **Чистая загрузка без модема.** Убедиться, что модем не стартовал (`lsmod | grep cpif` пусто), и выгрузить Wi-Fi:
   ```bash
   modprobe -r brcmfmac_wcc brcmfmac pcie_gs201
   ```
3. **Проверка 1B (без риска):** `bash sys-sleep-check.sh --stage 1 --sec 20` — убедиться, что `SMC write errors delta: 0`.
4. **Загрузка модуля и 3A dry-run:**
   ```bash
   insmod /run/zumapro-sys-sleep.ko
   bash sys-sleep-check.sh --stage 3-dryrun
   ```
5. **Погасить экран** (убедиться что `gs_decon.screen_off=2` и выполнить DPMS off, чтобы остановить DMA DECON).
6. **Первый живой вход 3B (отвязанно, с узкой маской RTC + кнопка Power, 30 с):**
   ```bash
   systemd-run --unit=sys-sleep-3b \
     /bin/bash /usr/local/lib/linuxonpixel/sys-sleep-check.sh \
     --stage 3-live --sec 30 --wake narrow
   ```
   - USB/SSH отвалится на 30 с. Ждать 40–45 с.
   - Если не проснулся сам по RTC через 45 с — коротко нажать кнопку **Power** (размаскирована `gpa4-0` в `eint_mask0=0xfffbffff`, `WAKEUP_INT_EN` бит 4).
   - Помнить: после реального `SYS_SLEEP` экран останется чёрным — проверять подъём USB-интерфейса и SSH!
   - Если через 60 с после нажатия Power нет USB/SSH — удерживать Power ~10–15 с (аппаратный сброс; **тратит 1 из 3 попыток слота B**, после сброса `ramoops@fd3ff000` сохранит `console-ramoops-0`!).
7. **Разбор после сброса или после возврата:**
   - После сброса: `bash sys-sleep-check.sh --stage pstore` (читает `/sys/fs/pstore/console-ramoops-0` и сохраняет копию в `/var/log/linuxonpixel/`).
   - **Как отличить реальный `SYS_SLEEP` от простого возврата из PSCI (по `FLEXPMU_DBG` и `pstore`):**
     - `apdn_delta > 0` и `mifdn_delta > 0` (в логе `SYS_SLEEP wake! apdn=X(+1) mifdn=Y(+1)`) → **чип реально вошёл в `SYS_SLEEP`, обесточил AP и перевёл MIF/DRAM в self-refresh**.
     - `apdn_delta > 0` и `mifdn_delta == 0` → AP выключился, но MIF удержал какой-то мастер (`mif_req != 0x00` — обычно `DPU`/AoC/USB).
     - `apdn_delta == 0` (в логе `SYS_SLEEP early wakeup! ... early=A->B`) → **AP не выключался**, ранний возврат из PSCI/ACPM; смотреть `wakeup_stat`/`wakeup2_stat` и `mif_req`.
     - В `console-ramoops-0` последняя строка `entering SYS_SLEEP on cpu0: ...` без `wake!`/`early wakeup!` → завис внутри PSCI/APM (или не дошёл сигнал пробуждения).

---

## 4. Оценка вероятности «не проснулся» на первом входе 3B

- **С текущим набором (0001 + 0002 + 0004 + 0005 + выгружены Wi-Fi/модем + погашен экран + `--wake narrow`):**
  - Вероятность **раннего возврата (`early wakeup`, `apdn_delta=0`)** — **высокая (~40–50%)**, и это **безопасный исход**: скорее всего какой-то неусыплённый блок (`DPU`/`G3D`/`USB`/AoC при `pd_ignore_unused`) удержит `mif_req` или прерывание в GIC вернёт управление сразу из PSCI.
  - Вероятность **«не проснулся / повис на выходе» (нужен хард-ресет)** — **умеренно-высокая (~35–45%)**. Главные три причины, которые нельзя исключить без железа:
    1. **Стартовая конфигурация `DPU`/`DISP` при `pd_ignore_unused`** (на `cheetah` в смежных тестах активный домен дисплея мешал выходу при снятии `PWREN`-шин).
    2. **GICv3 Distributor / S2MPU `CTRL0` на выходе из `SYS_SLEEP`**: если TF-A на `zumapro` ожидает, что часть регистров GICD или S2MPU восстановит ядро, система повиснет сразу после `SYS_SLEEP wake!` (это сразу будет видно в `console-ramoops-0`).
    3. **Потеря будильника `s2mpg14-rtc` при первом тесте**, если APM не маршрутизирует IBI в `VGPIO2PMU_EINT` без дополнительного хендшейка — именно поэтому в `--wake narrow` **оставлена кнопка Power (`gpa4-0`, `EINT`)** как аппаратная страховка пробуждения.
  - **Что минимально снижает риск прямо сейчас (уже вшито в `--wake narrow` и порядок выше):**
    1. Поставить Патч `0004` (UFS IOCC/ACG) и Патч `0005` (убрать SMC `-22` на `0x3a88`).
    2. Перед 3B обязательно погасить экран (`gs_decon.screen_off=2` + DPMS off).
    3. Использовать `--wake narrow` (`s2mpg14-rtc` по обоим путям `VGPIO2PMU_EINT` + `MAILBOX_APM2AP`, плюс кнопка Power `gpa4-0` как ручной выход, с замаскированными USB/BT/AoC/PCIe).
    4. Запускать отвязанно с `console_suspend=N` и `kernel.panic=10`, чтобы в случае зависания `ramoops` дал точную точку отказа с первой же попытки.
