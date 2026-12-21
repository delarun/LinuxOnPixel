# Сон Pixel 10a (stallion, zumapro) при работающем модеме S5400

Работа выполнена только на ПК по исходникам, без подключения к телефону, без `sudo`, без изменения рабочего дерева ядра и без чтения личных данных.
Обозначения: **[V]** — проверено непосредственно по исходникам (указаны `файл:строка`); **[I]** — вывод/предположение, требующее проверки на телефоне.
Сокращения путей:
- `K/` = `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources` (наше ядро `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89`)
- `O/` = `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/out-stallion`
- `PORT/` = `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a` (порт omamobile для stallion)
- `OM/` = `/home/delarun/Projects/LinuxOnPixel/upstream/omamobile` (проект-образец: cheetah/gs201, tegu/zumapro)
- `SIT/` = `/home/delarun/Projects/LinuxOnPixel/packages/modem-sit` (наш форк клиента SIT)
- `ST/` = `/home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts` (декомпилированный базовый DTB стока)
- `GS/` = открытые GPL-исходники Google (`android.googlesource.com`, ветка `android-gs-tegu-6.1-android16`: `kernel/google-modules/soc/gs`, `kernel/google-modules/radio/samsung/s5400`, `kernel/devices/google/zumapro`), прочитаны в scratch.

---

## Краткий итог

1. **Реально ли сделать сон с модемом и пробуждение от звонка/SMS?** Да — для `s2idle` **прямо на текущем ядре, без перепрошивки**. Всё ядерное, что позволило Pixel 7 Pro и тестовому Pixel 9a засыпать с модемом (`#232`/`#258` `sleep_guard`, `cp2ap_wakeup` с `enable_irq_wake`, `suspend_cp`/`resume_cp`), в нашем ядре уже есть [V].
2. **Реально ли получить «андроидный» расход (~10 мА)?** Только на `s2idle` — **нет**. Без глубокого сна SoC (`SYS_SLEEP`) расход в `s2idle` на `zumapro` держится около 230–300 мА (на 9a ~300 мА без кабеля); дешёвым модулем снижения MIF его можно опустить примерно на ~55–60 мА. Настоящий `SYS_SLEEP` (отключение AP SoC и MIF self-refresh) требует переноса большого стека (`exynos-pm` + `pmucal_system` + ~560 регистров сохранения CMU + аудит resume всех драйверов) — это тысячи строк кода.
3. **Сколько шагов в плане?** 6 независимых шагов (после предусловия — базового `s2idle` без модема из `sleep/REPORT.md`): (1) `s2idle` с модемом в userspace + страж звонков, (2) модуль `zumapro-mif-sleep.ko` (−57 мА на 9a), (3) патч порядка переключения `SOC 0x4000` на осциллятор перед `SOFT_PWR_RESET` в PCIe PHY/RC, (4) C2 внутри `s2idle` + маски PMU, (5) снятие `pd_ignore_unused`/`clk_ignore_unused` и power-domains, (6) `SICD`/`SYS_SLEEP` (`deep`).
4. **Что самое рискованное?** Два фактора: (а) редкое тихое зависание связки `pcie-gs201-cp` + `phy-zuma-pcie` в цикле idle link power-up/down (на 10a случалось дважды в бодрствовании — через 40 мин и 16 ч; на 10a ABL оставляет сторожевые таймеры кластеров выключенными, поэтому зависание требует удержания Power ~30 с); (б) слот B не помечен успешным, каждый принудительный сброс тратит одну из 3 попыток ABL, а на нуле ABL откатится в Android на слоте A, что изменит NV-разделы (`persist`/`efs`/`modem_userdata`).
5. **Что ещё обнаружилось важного?** На 10a блокировка сна модема захардкожена прямо в `/usr/bin/omamobile-stallion-modem-up:186-193` (в обход `omamobile-modem-sleep-policy`), а в нашем Arch + Plasma Mobile нет `omamobile-call-watch` (он из Hyprland/Omarchy) — без своего ингибитора PowerDevil может попытаться усыпить телефон прямо во время CS-звонка. Оба пробела закрыты заготовками в `sleep-modem/`.
6. **Что не удалось выяснить без телефона?** Реальный ток 10a в `s2idle` с модемом и с `zumapro-mif-sleep.ko`; частоту самопроизвольных пробуждений от МегаФона (CS/LTE) на 10a; убирает ли патч `0001` зависание на idle link cycle; точную аппаратную карту битов `EINT_WAKEUP_MASK` (`0x3a80..0x3a88`) для банков ALIVE/CUSTOM/FAR на `zumapro`; текущее значение `slot-retry-count:b` на телефоне.

---

## Часть 1. Как это устроено в стоке (Android на zumapro / S5400)

### 1.1 Засыпание Android с зарегистрированным модемом (CPIF, PCIe, пробуждение)

**Ключевой принцип стока [V]:** CPIF **не** опускает PCIe-канал внутри `suspend()`. Канал выключается заранее в рантайме (idle power-down), как только модем заканчивает обмен и отпускает `cp2ap_wakeup`. В обычном режиме ожидания Android засыпает только с уже выключенным каналом PCIe.

1. **Опускание PCIe в покое (до системного сна) [V]:**
   - Модем опускает `cp2ap_wakeup` (`gpa5-1`, банк `FAR_ALIVE`) в `0` → срабатывает `ap_wakeup_handler()` (`GS/s5400/modem_ctrl_s5100.c:387-436`), который планирует `cp2ap_suspend_work` → `s5100_poweroff_pcie()`.
   - В `s5100_poweroff_pcie()`:
     1. Ждёт 30 мс (`msleep(30)`), повторно проверяет отсутствие невычитанного TX и `cp2ap_wakeup == 0`.
     2. Отключает MSI (`set_pcie_msi_int(ld, false)`).
     3. Вызывает `s51xx_pcie_save_state()` (`GS/s5400/s51xx_pcie.c:171-208`):
        - выключает L1.2 (`s51xx_pcie_l1ss_ctrl(0, ch)`),
        - снимает bus-master (`pci_clear_master`), сохраняет config space (`pci_save_state` / `pci_store_saved_state`),
        - выключает MSI и устройство (`pci_disable_device`), запрещает PCI PME wake (`pci_wake_from_d3(pdev, false)`),
        - переводит endpoint в `PCI_D3hot` (`pci_set_power_state(pdev, PCI_D3hot)`).
     4. Опускает `ap2cp_wakeup` (`gpp16-0`) в `0` с задержкой 5 мс (`mif_gpio_set_value(..., 0, 5)`).
     5. Вызывает `exynos_pcie_rc_poweroff()` (`GS/gs/drivers/pci/controller/dwc/pcie-exynos-rc.c:3984-4119`):
        - отправляет `PME_Turn_Off` и ждёт `PME_TO_Ack` / L2 idle (`:4040`),
        - отключает SysMMU (`:4046`), опускает `PERST#` (`gph0-0`, `:4052`),
        - **переключает `SOC +0x4000` биты `[1:0]` в `0` (`osc_clk`)** — комментарий Google: `// level clk switching for stability` (`:4058-4060`),
        - **после этого** выключает LTSSM (`:4064`) и подаёт импульс `SOFT_PWR_RESET` на 20 мкс (`:4068-4073`),
        - вызывает `phy_all_pwrdn` (`:4077`) — выключает PMA, PCS и внешний PLL,
        - гасит тактирование PHY и контроллера (`:4081-4082`), снимает PM QoS INT (`:4091`), сообщает `exynos-cpupm` о простое PCIe для `SICD` (`exynos_update_ip_idle_status(..., PCIE_IS_IDLE)`, `:4100`),
        - изолирует PHY в PMU (`PMU 0x3ec4` бит 0 = 0, `:4106-4108`, если `use_phy_isol_con`), сбрасывает `pcie_is_linkup = 0`.
     6. Отпускает kernel wakelock `mc->ws` (`cpif_wake_unlock(mc->ws)`). Пока канал поднят, `mc->ws` удерживает Android `autosleep` (`/sys/power/wakeup_count`) от входа в сон.
   - **Про L1.2 (ASPM L1 Substates) [V]:** в `GS/zumapro/dts/zumapro-board-pcie.dtsi:15` задано `use-l1ss = "true"`. После `complete_normal_boot()` и каждого `s51xx_pcie_restore_state(..., boot_on=false)` (`GS/s5400/s51xx_pcie.c:261-265`) включается L1.2, позволяя каналу экономить энергию на коротких паузах без полного `poweroff`; перед `poweroff` L1.2 выключается.
   - **Про `pcieon_sleep` [V]:** хотя в `ST:14844-14845` (`exynos-pm`) указано `pcieon_suspend_available = <1>`, `pcieon_suspend_mode_idx = <0x0d>` (`SYS_SLEEP_HSI1ON`, `CPU_INFORM_SLEEP_HSI1ON = 6`), а в `zumapro-board-pcie.dtsi:17` стоит `use-pcieon-sleep = "true"`, в `GS/gs/.../pcie-exynos-rc.c:5787` регистрация `//register_pcie_is_connect(pcie_linkup_stat);` закомментирована, а в `GS/gs/drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h:1941-1986` индекс `SYS_SLEEP_HSI1ON` в `pmucal_lpm_list[]` вообще не определён. Сон с поднятым PCIe используется только в спецрежиме `CONFIG_CPIF_AP_SUSPEND_DURING_VOICE_CALL` (если он активен), а в обычном режиме ожидания Android всегда спит с опущенным каналом.

2. **Последовательность в `suspend` / `resume` [V]:**
   - `PM_SUSPEND_PREPARE` → `s5100_pm_notifier()` выставляет `mc->pcie_pm_suspended = true`. Если во время заморозки приходит `cp2ap_wakeup`, `ap_wakeup_handler()` не запускает workqueue сразу, а захватывает `mc->ws` и ставит флаг `mc->pcie_pm_resume_wait = true`.
   - `suspend_noirq` CPIF (`modem_suspend()` → `suspend_cp()`, `GS/s5400/modem_ctrl_s5100.c:2643-2673`):
     - если `cp2ap_wakeup == 1` (и не активен `pcie_voice_call_on`) → возвращает `-EBUSY` (`abort suspend`);
     - если `phone_state != STATE_ONLINE` (после включения CP) → возвращает `-EBUSY`;
     - пишет текущее время ядра в общую память (`ap2cp_kerneltime`);
     - **опускает `ap2cp_pda_active` (`gpp16-2`) в `0`** (сообщает модему, что AP спит; при `CONFIG_CP_LCD_NOTIFIER` это делалось по `LCD_OFF`).
   - `suspend_noirq` PCIe RC (`GS/gs/.../pcie-exynos-rc.c:5823-5834`): при `STATE_LINK_DOWN` подтверждает изоляцию PHY в PMU.
   - `resume_noirq` CPIF → `resume_cp()`: восстанавливает affinity IRQ и S2MPU, обновляет `ap2cp_kerneltime`, **поднимает `ap2cp_pda_active` в `1`**.
   - `PM_POST_SUSPEND` → `s5100_pm_notifier()`: снимает `pcie_pm_suspended = false`; если за время сна сработал `cp2ap_wakeup` (`pcie_pm_resume_wait == true`), переключает триггер IRQ, заново включает прерывание и ставит `wakeup_work` на `mc->wakeup_wq` → `s5100_poweron_pcie()` поднимает PCIe Gen3 x2, после чего модем передаёт событие звонка/SMS.

3. **Какой GPIO/IRQ будит процессор и как объявлен источником пробуждения [V]:**
   - Линия пробуждения: **`cp2ap_wakeup` = `gpa5-1`** (`GS/zumapro/dts/zumapro-board-cp-s5400-sit.dtsi:85, 139-143`), контроллер `pinctrl_far_alive @ 0x154e0000`, EINT банка `gpa5` пин 1 → **GIC SPI 61** (`0x3d`, в нашем DT `K/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dts:1013`).
   - Объявление в драйвере: `register_cp2ap_wakeup_interrupt()` (`GS/s5400/modem_ctrl_s5100.c:601-627`) регистрирует прерывание уровня через `mif_request_irq()`, который вызывает `request_irq()` + **`enable_irq_wake(irq->num)`** (`GS/s5400/modem_utils.c` / наш `K/drivers/soc/google/cpif/modem_utils.c:520-536`). При смене уровня `ap_wakeup_handler()` переключает полярность (`IRQF_TRIGGER_LOW` ↔ `IRQF_TRIGGER_HIGH`) через `irq_set_type()`, а `mif_disable_irq()`/`mif_enable_irq()` снимают и возвращают `enable_irq_wake()` (так как `not_alive == false` для `gpa5`). В простое (`cp2ap_wakeup == 0`) прерывание ждёт `IRQF_TRIGGER_HIGH` и вооружено на пробуждение.
   - Маски PMU в стоке (`ST:14838-14860`, `GS/gs/drivers/soc/google/exynos-pm.c:150-166`):
     - `enable_irq_wake()` в pinctrl сбрасывает бит нужного EINT в глобальном массиве `exynos_eint_wake_mask_array[0..2]` (`0` = разрешено, `1` = замаскировано).
     - В `exynos_pm_syscore_suspend()` `exynos_set_wakeupmask()` записывает `exynos_eint_wake_mask_array[0..2]` в регистры PMU **`0x3a80`, `0x3a84`, `0x3a88`** (`eint_wakeup_mask_offset`), обнуляет `wakeup_stat` (`0x3950`, `0x3970`) и пишет `wakeup_int_en` = `<0x1d0bf 0x1f0>` в **`0x3944`** и **`0x3964`**:
       - `0x3944` (`0x1d0bf`): бит 0 `RTC_ALARM`, бит 4 `EINT` (ALIVE), **бит 5 `EINT_FAR`** (FAR_ALIVE — именно через него будит `gpa5-1`!), `USB_REWA` (16), `EXT_PCIE_*` и др.
       - `0x3964` (`0x1f0`): биты 4..8 — `MAILBOX_APM2AP`, `MAILBOX_AOCA322AP`, `MAILBOX_AOCF12AP`, `MAILBOX_AOCP62AP`, `MAILBOX_DBGCORE2AP`.
   - Удержание уровней в глубоком сне: в `GS/zumapro/dts/zumapro-board-cp-s5400-sit.dtsi:165-218` все 8 выходных линий `ap2cp` (`gpp8-3`, `gpp12-2/3`, `gpp16-0..3`, `gpp21-6`) настроены с `samsung,pin-con-pdn = <EXYNOS_PIN_PDN_PREV>` (`3`) и `pin-pud-pdn = <EXYNOS_PIN_PULL_NONE>`, чтобы снятие питания с PERIC0/PERIC1 в `SYS_SLEEP` не сбрасывало модем.

### 1.2 Глубокие режимы питания чипа в стоке (C2, CPD, SICD, SYS_SLEEP, MIF, ACPM, PSCI)

Все данные подтверждены по `ST:3114-3237, 13129, 14247-14275, 14838-14860` и `GS/gs/drivers/soc/google/{exynos-pm.c,exynos-cpupm.c,cal-if/pmucal_system.c,cal-if/pmucal_powermode.c,cal-if/zuma/flexpmu_cal_system_zuma.h,cal-if/zuma/flexpmu_cal_cpu_zuma.h,cal-if/zuma/flexpmu_cal_define_zuma.h}` **[V]**:

| Уровень | Что выключается | Драйвер в стоке | Подсказка в PMU (`CPU_INFORM`, `0x15460860 + 4*cpu`, SMC `0x82000504`) | Вызов прошивки (PSCI / ACPM) |
|---|---|---|---|---|
| **C2** | Отдельное ядро CPU | `cpuidle-psci` + `exynos-cpupm` | `CPU_INFORM_C2 = 1` (и `PMU_INFORM0 0x0800 = 1` при probe) | `PSCI CPU_SUSPEND(0x10000)` (`ST:3114-3152`) |
| **CPD** | Кластер 1 или 2 (кластер 0 без `entry-allowed`) | `exynos-cpupm` (`ST:3169-3195`) | `CPU_INFORM_CPD = 2` | `PSCI CPU_SUSPEND(0x10000)` |
| **SICD** | Системный простой при бодрствовании (все 8 ядер idle ≥ 10 мс, idle-IP свободны) | `exynos-cpupm` (`enter_power_mode()`, `:864-878`) + `pmucal_system` | `CPU_INFORM_SICD = 3`, `WAKEUP_INT_EN` (`0x3944 = 0xff00000`, `0x3964 = 0`), `EINT_WAKEUP_MASK` (`0x3a80..3a88`) | Проверка `is_acpm_ipc_flushed()`, `exynos_sicd_notify()`, затем `PSCI CPU_SUSPEND` |
| **SYS_SLEEP** (`mem`/`deep`) | Весь AP SoC, MIF выключен, DRAM в self-refresh; активны только ALIVE/FAR_ALIVE, PMU, APM, AoC, модем | `exynos-pm` (`syscore_ops`, `exynos-pm.c:191-278`) + `pmucal_system` | `CPU_INFORM_SLEEP = 4`; `WAKEUP_INT_EN` (`0x3944 = 0x1d0bf`, `0x3964 = 0x1f0`), `EINT_WAKEUP_MASK` (`0x3a80..3a88`); `enter_sleep[]` (`0x15470200`, `0x1547010c`, `0x15461044`) + **сохранение ~560 регистров CMU/DIV/SHORTSTOP/DRCG** (`save_sleep[]`, `flexpmu_cal_system_zuma.h:134-694`) | Опционально ACPM DVFS TCXO = 0 (`pmucal_system.c:36`), затем стандартный **`PSCI SYSTEM_SUSPEND`** (`PSCI_FN_NATIVE(1_0, SYSTEM_SUSPEND)` = `0xC400000E`, `pa(cpu_resume)`, `0`, `K/drivers/firmware/psci/psci.c:530-538`). TF-A передаёт управление секвенсорам APM/FlexPMU (`soc_sequencer_sleep_down`, `mif_sequencer_sleep_down`, `slc_sequencer_sleep_down`, `flexpmu_cal_system_zuma.h:1999-2075`). При пробуждении `exynos_pm_syscore_resume()` сверяет счётчики `acpm_get_apsocdn_count()`/`acpm_get_mifdn_count()`, восстанавливает ~560 регистров (`exit_sleep`/`save_sleep`) и печатает `WAKEUP_STAT` (`0x3950`/`0x3970`). |
| **MIF DVFS** | Снижение частоты шины памяти до 421 МГц (`0x66c88` кГц) | `exynos-devfreq` (`devfreq_mif@17000010`, `ST:14247-14275`) | — | ACPM DVFS IPC (`ZUMAPRO_CLK_ACPM_DVFS_MIF = 0`) |

---

## Часть 2. Что есть в нашем ядре и стеке, чего нет и в чём отличия от Pixel 7 Pro

### 2.1 Аудит нашего ядра (`K/`): CPIF и `pcie-gs201-cp`

| Элемент стока | Статус в нашем ядре | Файл и строки **[V]** |
|---|---|---|
| `cpif` noirq `suspend`/`resume` | **Есть** | `K/drivers/soc/google/cpif/modem_main.c:942-971` (`SET_NOIRQ_SYSTEM_SLEEP_PM_OPS`) |
| Отказ сна при `cp2ap_wakeup == 1` или CP не `ONLINE` (S5400) | **Есть** | `K/drivers/soc/google/cpif/modem_ctrl_s5100.c:2266-2291` (`suspend_cp`) |
| `ap2cp_kerneltime` + `ap2cp_pda_active` = 0 на suspend / 1 на resume | **Есть** | `K/drivers/soc/google/cpif/modem_ctrl_s5100.c:2295-2298, 2326-2329` (`CONFIG_CP_LCD_NOTIFIER` не задан) |
| `s5100_pm_notifier` (`PM_SUSPEND_PREPARE`/`POST_SUSPEND`, отложенный `cp2ap_wakeup`) | **Есть** | `K/drivers/soc/google/cpif/modem_ctrl_s5100.c:328-344, 2335-2377, 2726-2731` |
| `cp2ap_wakeup` (`gpa5-1`, GIC SPI 61) объявлен источником пробуждения | **Есть** | `K/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dts:1009-1020, 1491`; `K/drivers/soc/google/cpif/modem_ctrl_s5100.c:509-528, 1771-1774`; `K/drivers/soc/google/cpif/modem_utils.c:520-536, 568` (`enable_irq_wake`); `K/drivers/pinctrl/samsung/pinctrl-exynos.c:667-680` (`zumapro_wkup_irq_chip`, цепочка GIC SPI 61 остаётся незамаскированной в `s2idle`) |
| Ранний отказ сна при поднятом PCIe (`PM_SUSPEND_PREPARE`) + `suspend_noirq` (#232, #258) | **Есть, включён для `zumapro`** | `K/drivers/pci/controller/dwc/pcie-gs201-cp.c:2250-2269` (`gs201_pcie_cp_pm_notify`), `:2456-2488` (`gs201_pcie_cp_suspend_noirq`), `:2520-2526` (`zumapro_pcie_cp_data.sleep_guard = true`) |
| Защита root port и EP от PCI core D3cold/disconnect (#232 K1b/K1c) | **Есть** | `K/drivers/pci/controller/dwc/pcie-gs201-cp.c:783-788, 886-894` (`PCI_DEV_FLAGS_NO_D3`, `d3cold_delay = 0`, `dev_pm_syscore_device(..., true)`) |
| Kernel wakeup_source `mc->ws` на время поднятого линка | **Есть** (но systemd не пишет `/sys/power/wakeup_count`, поэтому нужен `pm_notify` выше) | `K/drivers/soc/google/cpif/modem_utils.h:560-619`, `modem_ctrl_s5100.c:2072, 2142, 2661` |
| `CONFIG_CPIF_AP_SUSPEND_DURING_VOICE_CALL` | В `.config` `=y`, но `CONFIG_GOOGLE_MODEMCTL` не задан → `pcie_voice_call_on` всегда `false` (безопасно!) | `O/.config`, `K/drivers/soc/google/aoc/alsa/aoc_alsa_hw.c:3840-3842` |
| L1.2 (ASPM L1SS) | **Нет (заглушка)** — не мешает `s2idle`, но не экономит энергию при активном линке | `K/drivers/pci/controller/dwc/pcie-gs201-cp.c:1844-1855` (`gs201_pcie_cp_l1ss`) |
| Изоляция PHY модема (`PMU 0x3ec4`) при `link_down` | **Нет на `zumapro`** (`phy_bypass_once = true`: PHY выключается, но остаётся вне изоляции) | `K/drivers/pci/controller/dwc/pcie-gs201-cp.c:1119-1131, 2522` |
| Порядок выключения `SOC 0x4000` vs `SOFT_PWR_RESET` | **Расходится со стоком:** у нас `SOFT_PWR_RESET` делается ДО переключения `SOC 0x4000` на осциллятор | `K/drivers/pci/controller/dwc/pcie-gs201-cp.c:1098-1114` и `K/drivers/phy/samsung/phy-zuma-pcie.c:709-719` vs `GS/gs/.../pcie-exynos-rc.c:4052-4075` |
| `pin-con-pdn = <3>` для 8 выходов `ap2cp` | **Нет** (для `s2idle` не требуется, т.к. PERIC0/1 не обесточиваются; нужен для `SYS_SLEEP`) | `K/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dts:1481-1488` |
| Запись `EINT_WAKEUP_MASK` в PMU (`0x3a80..0x3a88`) | **Нет** (и есть ловушка с `eint_num`, см. 2.4) | `K/drivers/pinctrl/samsung/pinctrl-exynos.c:661-680, 820-853`; `pinctrl-exynos-arm64.c:2565-2580` |

**Что произойдёт с каналом PCIe при входе в `s2idle` на нашем ядре [V]:**
1. В бодрствовании после каждого обмена канал опускается сам через ~0,1 с (`cp2ap_wakeup` → 0 → `s5100_poweroff_pcie()` → `cp_zuma_link_down()`, строка журнала `gs201-pcie-cp … link down, PHY powered down`).
2. При входе в `s2idle` через `systemctl suspend`:
   - Хук `omamobile-modem-sit` (`modem/stage/usr/lib/systemd/system-sleep/omamobile-modem-sit:33`) шлёт `sitd` команду `screen-state off (hold=15)` → модем перестаёт слать `IND_SIGNAL_STRENGTH` (на 7 Pro без этого было ~47 пробуждений/мин, с этим — 0, `OM/device/cheetah/MODEM-PLAN.md:3566`).
   - `omamobile-sit-data` (`SIT/lib/data_network.py:340-390`, `SleepHold`) по сигналу logind `PrepareForSleep` временно снимает default route через `rmnet0`, чтобы при выключении Wi-Fi фоновый трафик не поднял модемный канал и не сорвал сон.
   - `gs201_pcie_cp_pm_notify()` проверяет `cp->link_up || cp->dbi_ok`: если канал поднят — сон безопасно отменяется с `-EBUSY` до заморозки задач; если опущен (`link down, PHY powered down`, `dbi_ok == false`) — пропускает сон дальше.
   - `suspend_cp()` на `noirq` перепроверяет `cp2ap_wakeup == 0` и `STATE_ONLINE`, пишет `ap2cp_kerneltime` и опускает `ap2cp_pda_active = 0`. Root port и EP помечены `syscore` и не трогаются PCI core.
   - При входящем звонке или SMS модем поднимает `gpa5-1` (`cp2ap_wakeup`) → GIC SPI 61 выводит процессор из `s2idle` → `resume_cp()` поднимает `ap2cp_pda_active = 1` → `PM_POST_SUSPEND` ставит `wakeup_work` → `s5100_poweron_pcie()` поднимает Gen3 x2 → `sitd` принимает звонок/SMS через 0,06–0,8 с (по замерам 9a на том же SoC, `OM/device/tegu/MODEM-PLAN.md:1879-1884`).

### 2.2 Решение на Pixel 7 Pro (M6) и что не переносится напрямую на `zumapro` / Pixel 10a

На Pixel 7 Pro (`gs201`, `OM/device/cheetah/MODEM-PLAN.md:3518-3876`) M6 состоит из:
- **K1/K1b/K1c (`#232`)** в `pcie-gs201-cp.c` — **перенесено полностью** и уже включено для `zumapro` (`#258`, `.sleep_guard = true`).
- **U2 (`omamobile-modem-sit` + `follow_screen = yes`)** и **`SleepHold` в `omamobile-sit-data`** — **перенесено полностью** в наш форк `SIT/`.
- **U1 (`omamobile-modem-sleep-policy` + `suspend-verified`)** — **НЕ работает на 10a напрямую**, потому что `omamobile-stallion-modem-up` не использует `omamobile-modem.service` / `omamobile-modem-inhibit.service` и ставит свой безусловный `omamobile-stallion-modem-nosleep`.
- **Удержание сна во время звонка (`omamobile-call-watch`)** — **НЕ переносится**, т.к. это часть `omamobile-shell` (Hyprland + `omatel-agent`). На нашем Arch + Plasma Mobile нужен отдельный страж звонков, слушающий сокет `omamobile-sitd` (`sleep-modem/stage/usr/lib/linuxonpixel/call-inhibit.py`).

**Чип- и модем-специфичные отличия `gs201` vs `zumapro` (10a), которые не переносятся 1-в-1 [V]:**
1. **PCIe PHY и редкие зависания на idle link cycle:** на `gs201` PHY изолируется при каждом `link_down` (`phy_bypass_once = false`), используется `phy-gs201-pcie.c`. На `zumapro` используется `phy-zuma-pcie.c` (2-lane x2, внешний PLL, `SOC 0x4000`, `phy_bypass_once = true`), и именно на этом пути зафиксированы зависания в бодрствовании (2 на 10a через 40 мин и 16 ч, `PORT/device/stallion/MODEM-PLAN.md:222-246`; 2 на 9a, `OM/device/tegu/MODEM-PLAN.md:1849, 1966`).
2. **C2 внутри `s2idle`:** на `gs201` есть `pmu_cpuhp = true`, `pmu-intr-gen` и `gs101_pinctrl_suspend` (запись `EINT_WAKEUP_MASK`), поэтому C2 работает внутри `s2idle`. На `zumapro` C2 внутри `s2idle` даёт тихое непробуждение и обязан выключаться хуком `omamobile-stallion-cpuidle` (из `sleep/stage/`).
3. **Нет аппаратного watchdog на 10a:** ABL на 7 Pro и 9a оставляет сторожевые таймеры кластеров включёнными, на 10a — выключенными (`PORT/device/stallion/NOTES.md:73`). Зависание на 10a не перезагружается само.
4. **Слот B не помечен успешным на 10a:** 3 попытки ABL, затем откат в Android (слот A) с изменением NV.
5. **Модем S5400 (вместо S5300):** двухстадийная загрузка, `gpp21-6` partial reset, проверка `phone_state != STATE_ONLINE` в `suspend_cp`, `pci_db_addr = 0` (BAR0 без фолдинга).

### 2.3 Где ставится блокировка сна на 10a и что авторы считали непроверенным

1. **Реальная активная блокировка на 10a [V]:** `/usr/bin/omamobile-stallion-modem-up:186-193` (в `modem/stage/usr/bin/omamobile-stallion-modem-up`, копия из `omamobile-device-stallion` 0.1.15):
   ```bash
   systemctl is-active -q omamobile-stallion-modem-nosleep ||
     systemd-run -q --unit=omamobile-stallion-modem-nosleep \
       systemd-inhibit --what=sleep --who=omamobile-stallion-modem \
       --why="suspend with the modem up isn't qualified on the Pixel 10a" --mode=block sleep infinity
   ```
   Этот транзиентный юнит создаётся до загрузки модулей модема и держится до перезагрузки; `omamobile-modem-sleep-policy` им вообще не вызывается.
2. **Общая политика пакета `omamobile-modem` [V]:** `/usr/lib/omamobile-vendor/omamobile-modem-sleep-policy:94-108` и `omamobile-modem-inhibit.service` (установлены в `modem/stage/`, но на 10a не запускаются, т.к. модем стартует через `omamobile-stallion-modem-up`). Сама проверка ядра в `early_refusal()` (`:70-81`, поиск `gs201_pcie_cp_pm_notify` в `pcie_gs201_cp.ko`) на нашем ядре **проходит**, не хватает только файла декларации (`/usr/lib/omamobile-modem/suspend-verified` или пары `suspend-runbook` + `/etc/omamobile/modem-suspend-enable`).
3. **Что авторы порта считали непроверенным [V]:**
   - На 10a сон с поднятым модемом **не запускался ни разу** (`PORT/device/stallion/MODEM-PLAN.md:129`: *«Sleep with the modem up is not part of this plan»*).
   - Не решены зависания в бодрствовании на idle link power cycle на `zumapro` (2 на 10a, 2 на 9a; `OM/device/tegu/MODEM-PLAN.md:2005-2009`, `PORT/device/stallion/NOTES.md:45`).
   - У авторов на 10a была data-only eSIM без номера, поэтому входящие звонки и SMS во сне на 10a не проверялись (`PORT/device/stallion/MODEM-PLAN.md:4`).
   - На 9a не была завершена полная квалификация (проверка мобильных данных после каждого пробуждения без Wi-Fi в длинных снах до RTC-будильника + ответ на разбудивший звонок, `OM/device/tegu/MODEM-PLAN.md:1900, 2144`).
4. **Дополнительно в нашем конфиге [V]:** в `modem/stage/etc/omamobile/modem-sit.conf:162` строка `#follow_screen = no` закомментирована, а в `50-stallion.conf` ключа `follow_screen` нет (если владелец включал его руками на телефоне — хорошо; drop-in `60-linuxonpixel-sleep.conf` закрепляет `follow_screen = yes` системно).

### 2.4 Глубокие режимы питания в нашем ядре: что есть и честная оценка объёма работ

**Что уже есть в `K/` и `O/.config` [V]:**
- `CONFIG_SUSPEND=y`, `CONFIG_PM_SLEEP=y`, `CONFIG_ARM_PSCI_FW=y`, `CONFIG_ARM_PSCI_CPUIDLE=y`, `CONFIG_EXYNOS_PMU=y`, `CONFIG_EXYNOS_ACPM_PROTOCOL=y`, `CONFIG_EXYNOS_ACPM_CLK=m`.
- `PMU_INFORM0 = 1` (`K/drivers/soc/samsung/gs101-pmu.c:390-405`).
- `clk-acpm` для `zumapro` уже экспортирует **17 доменов DVFS**, включая **`ZUMAPRO_CLK_ACPM_DVFS_MIF = 0`** и `INT = 1` (`K/drivers/clk/samsung/clk-acpm.c:203-220`, `K/include/dt-bindings/clock/google,zumapro-acpm.h:12`). Узел `acpm_ipc` включён в `zumapro-stallion.dts:752`.
- `CONFIG_EXYNOS_PM_DOMAINS=y`, но в `zumapro.dtsi` нет ни одного узла `power-domain`, а в `vendor_boot` прописаны `clk_ignore_unused pd_ignore_unused`.

**Честная оценка объёма для каждого уровня снижения тока:**

| Направление | Объём кода | Ожидаемый выигрыш | Главная сложность / риск |
|---|---|---|---|
| **1. Снижение MIF на время `s2idle` (`zumapro-mif-sleep.ko`)** | **~150 строк** (готовый out-of-tree модуль в `sleep-modem/mif-sleep/`) | **~55–60 мА во сне** (на 9a: 371 → 314 мА на кабеле, `OM/device/tegu/SLEEP-PLAN.md:346-352`) | На 9a `tegu-mif-sleep` подозревался в 1 из 8 непробуждений до фиксов `#247` и C2-хука; требует отдельного теста. |
| **2. C2 внутри `s2idle` + EINT/PMU wakeup masks** | **~250–350 строк** (открытие регистров в `gs101-pmu.c` — патч `0002`, добавление `CPU_INFORM` cpuhp для zuma в `exynos-pmu.c`, исправление `eint_num` и запись `0x3a80..0x3a88` в `pinctrl-exynos.c`) | Небольшой по току (~20–40 мА [I]), но **останавливает `CLOCK_MONOTONIC` в `s2idle`** (можно вернуть service watchdogs) | **Ловушка в `K/drivers/pinctrl/samsung/pinctrl-exynos.c:820-853` [V]:** `zumapro_wkup_irq_chip` пропускает банки без `interrupt-controller` через `continue` ДО `eint_num += bank->nr_pins`, что сдвигает все индексы битов для `0x3a80..0x3a88`! Нужна проверка точной аппаратной карты битов `0x3a80..0x3a88` (чтением из Android или по `pinctrl-gs.c`) и десятки циклов тестов без модема (риск тихого непробуждения). |
| **3. Power-domains + снятие `pd_ignore_unused` / `clk_ignore_unused` + отключение `always-on` регуляторов (GNSS/FP)** | **Сотни строк DT + правки драйверов + пересборка `vendor_boot`** | Оценочно десятки–100+ мА [I] (и в покое, и во сне) | Высокий риск зависания на шине при обращении к выключенному домену (как уже было с `zumapro_gpio_peric0` `#172` и `HSI0 USI` `#247`). |
| **4. `SICD` и настоящий глубокий сон `SYS_SLEEP` (`deep` / `PSCI SYSTEM_SUSPEND`)** | **Тысячи строк кода** (большой перенос: `exynos-pm` ~600 строк, `pmucal_system` + `pmucal_rae` ~700 строк, таблица `flexpmu_cal_system_zuma.h` с **~560 регистрами** `save_sleep[]`, `exynos-cpupm` / `idle-ip`, `pin-con-pdn` на всех банках, GICv3 save/restore, плюс аудит `resume` каждого драйвера: DECON/панель STAEA, UFS, USB, PCIe, AoC, Trusty) | **«Андроидный» ток во сне (~5–20 мА [I])** — единственный способ действительно выключить AP SoC и перевести DRAM в self-refresh | Очень высокий риск зависаний до консоли и потери контекста периферии после пробуждения; без помеченного слота B (`slot-successful`) практически нереалистично отлаживать. |

---

## Часть 3. Пошаговый план, заготовки и порядок первой проверки

### 3.1 План из независимых шагов (от самого дешёвого к дорогому)

**Предусловие (Шаг 0 — из `sleep/REPORT.md`):** базовый `s2idle` **без модема** должен быть установлен (`sleep/stage/` с хуками `omamobile-stallion-cpuidle`, `sleep-watchdog`, `wifi`, `nfc`, `linuxonpixel-nbd-nosleep`) и проверен (минимум шаги T0–T3: сон по RTC и пробуждение кнопкой Power). Корень системы должен быть на `/dev/mapper/linuxroot` (не на NBD).

| Шаг | Что меняется | Ожидаемый эффект | Как проверить | Признак остановки (Stop) | Чем грозит ошибка |
|---|---|---|---|---|---|
| **1A. Ручной `s2idle` с модемом (userspace, 0 правок ядра)** | Поставить `sleep-modem/stage/` (`call-inhibit.py` + юнит, `60-linuxonpixel-sleep.conf`). На одну загрузку остановить `omamobile-stallion-modem-nosleep` вручную и прогнать `modem-sleep-test.sh` (RTC + входящий звонок + SMS). | Телефон спит в `s2idle` с зарегистрированным модемом; входящий звонок и SMS будят по `cp2ap_wakeup` (SPI 61); во время разговора сон блокируется `linuxonpixel-call`. Ток почти прежний (~230–300 мА). | Раздел 3.3 ниже (M0 → M4). | Любая строка `ufs`/`ext4`/`oops`/`Unable to change power state`/`Link Active not set`/`Can't set D0`; CP != ONLINE; не проснулся за 2 мин; пропущен звонок. | Зависание → удержание Power ~30 с → трата 1 попытки слота B. Если потерялась связь с модемом (`Can't set D0`) — обычная `systemctl reboot` (модем нельзя перезапускать в той же загрузке). |
| **1B. Постоянный opt-in сон с модемом** | Применить `proposed/omamobile-stallion-modem-up.patch`, положить `proposed/suspend-runbook` в `/usr/lib/omamobile-modem/`, создать `/etc/omamobile/modem-suspend-enable`. | Модем при старте не вешает `nosleep`; автосон Plasma работает штатно; откат в 1 команду (`touch /etc/omamobile/modem-suspend-disable`). | Перезагрузка, `omamobile-modem-sleep-policy check`, вечер обычного использования с 2–3 звонками и SMS. | Зависание в простое, пропуск звонка/SMS, отказ автосна при тёмном экране. | То же, что в 1A. Защёлка `omamobile-stallion-modem-up` остановит повторный автостарт после двух нечистых завершений подряд. |
| **2. Снижение MIF во сне (`zumapro-mif-sleep.ko`)** | Загрузить собранный модуль `out/zumapro-mif-sleep.ko`: сначала с `dry_run=1` (только чтение частоты MIF), затем `dry_run=0` (421 МГц во сне). Без перепрошивки ядра. | Ток в `s2idle` падает ориентировочно на **~55–60 мА** (по аналогии с 9a). | `insmod` с `dry_run=1` → 1 сон; затем `echo 0 > /sys/module/zumapro_mif_sleep/parameters/dry_run` → 10 снов без модема → 10 снов с модемом → замер `current_now` на батарее (без кабеля, 15–30 мин). | Ошибка `clk_set_rate`, зависание или непробуждение, ошибки UFS/ACPM. | Тихое непробуждение → сброс кнопками (попытка слота B). Откат без перепрошивки: `rmmod zumapro_mif_sleep` или перезагрузка. |
| **3. Патч `0001` (порядок `SOC 0x4000` до `SOFT_PWR_RESET`)** | Применить `patches/0001-*.patch` к `phy-zuma-pcie.c` и `pcie-gs201-cp.c`, пересобрать модули (`phy-zuma-pcie.ko`, `pcie-gs201-cp.ko`). | Устраняет расхождение со стоковым `exynos_pcie_rc_poweroff`; кандидат на устранение редких зависаний PCIe на idle link cycle [I]. | Загрузка с новыми модулями → модем ONLINE → 20+ снов → суточный прогон с модемом и `follow_screen = yes`. | `no L0`, ошибки PHY lock, зависание при `link_down`/`link_up`. | Откат заменой 2 модулей `.ko` на прежние; при зависании — сброс кнопками (попытка слота B). |
| **4. C2 внутри `s2idle` + PMU wakeup masks** | Патч `0002` (открыть регистры `CPU_INFORM` и `WAKEUP_*` в `gs101-pmu.c`) + (следующая итерация после проверки битовой карты `0x3a80..0x3a88`) `pmu_cpuhp` для zuma и `set_eint_wakeup_mask` в `pinctrl-exynos.c`, затем тест без C2-хука. | Ядра выключаются в C2 внутри `s2idle` (~20–40 мА [I]), останавливается `CLOCK_MONOTONIC` (можно вернуть service watchdogs). | Сначала 300 снов **без модема** с выключенным C2-хуком, потом с модемом. | Любое тихое непробуждение (как на 9a на циклах 6–135). | Высокий риск тихого непробуждения до pstore → кнопки → попытка слота B. |
| **5. Power-domains и снятие `clk_ignore_unused` / `pd_ignore_unused`** | Добавить `power-domains` в `zumapro.dtsi`, проверить регуляторы GNSS/FP, убрать флаги из `VENDOR_CMDLINE` (`vendor_boot_b`). | Существенное падение базового тока (десятки–100+ мА [I]). | По одному домену/флагу на загрузку с 3-минутным тестом аптайма + сон. | Вис на шине / SError при загрузке до USB. | Перепрошивка `vendor_boot_b` / `vendor_kernel_boot_b` через fastboot; попытка слота B. |
| **6. `SICD` и глубокий сон `SYS_SLEEP` (`deep`)** | Большой перенос `exynos-pm` + `pmucal_system` + `flexpmu_cal_system_zuma.h` + `overlays/modem-pdn-pins.dtso` (для удержания `ap2cp` линий) + аудит resume всех драйверов. | Настоящий «андроидный» расход во сне (~5–20 мА [I]). | Сначала `slot-successful:b`, затем отладка `SYS_SLEEP` без модема, потом с модемом. | Непробуждение (требуется `early_wakeup`/pstore/raw ramoops), мёртвые UFS/дисплей/модем после resume. | Очень высокий риск зависаний на этапе `PSCI SYSTEM_SUSPEND`; откат прошивкой `boot_b` + `vendor_kernel_boot_b`. |

---

### 3.2 Подготовленные заготовки в `sleep-modem/` и проверка сборки

Все файлы проверены скриптом [`sleep-modem/build.sh`](file:///home/delarun/Projects/LinuxOnPixel/sleep-modem/build.sh) (запуск прошёл с кодом `0`; рабочее дерево ядра `K/` не изменялось). Компиляция выполнена тулчейном `clang-r596125` (`LLVM=1 W=1`) напрямую против `O/` (сокет Docker внутри песочницы недоступен, но бинарники `clang-r596125` и `out-stallion` с тем же `vermagic` собрали всё без предупреждений).

| Файл | Назначение (шаг) | Проверка |
|---|---|---|
| `stage/usr/lib/linuxonpixel/call-inhibit.py` | Демон-страж звонков для Plasma Mobile: подписывается на `/run/omamobile-sit/socket`, держит `systemd-inhibit --what=sleep --mode=block` во время звонка (`ringing-in`/`dialing`/`active`), будит экран через `kscreen-doctor --dpms on` при входящем звонке. Номера не логирует (Шаг 1A). | `py_compile` OK; unit-проверка `live_calls()` OK |
| `stage/usr/lib/systemd/system/linuxonpixel-call-inhibit.service` | Systemd-юнит для `call-inhibit.py` (`PartOf=omamobile-sitd.service`, `WantedBy=omamobile-sitd.service`) (Шаг 1A). | Проверены пути, нет пересечений с `sleep/stage` и `modem/stage` |
| `stage/usr/lib/omamobile/modem-sit.conf.d/60-linuxonpixel-sleep.conf` | Drop-in `modem-sit`: `[control] follow_screen = yes` (читается `SIT/lib/paths.py:55-70` после `50-stallion.conf` и до `/etc/omamobile/modem-sit.conf`) (Шаг 1A). | Проверено по `SIT/lib/paths.py:67-68` |
| `tools/modem-sleep-test.sh` | Скрипт серии тестов сна с поднятым модемом под Pixel 10a + Plasma Mobile + CS-звонки (RTC-циклы и режим `WAIT_CALL=1`). Проверяет NBD, зарядку, `spm_lvl=5`, C2-хук, CP ONLINE, `cp2ap_wakeup` wake-enabled, UFS/ext4/oops/PCIe ошибки (Шаг 1A). | `bash -n` OK |
| `proposed/omamobile-stallion-modem-up.patch` | Патч для `/usr/bin/omamobile-stallion-modem-up`: опрашивает `omamobile-modem-sleep-policy check` вместо безусловной блокировки (Шаг 1B). | `patch --dry-run --fuzz=0` + `bash -n` на копии из `modem/stage` OK |
| `proposed/suspend-runbook` | Декларация `/usr/lib/omamobile-modem/suspend-runbook` для opt-in тестирования вместе с `/etc/omamobile/modem-suspend-enable` (Шаг 1B). | Проверено по `omamobile-modem-sleep-policy:96-97` |
| `mif-sleep/zumapro-mif-sleep.c`, `Kbuild` → `out/zumapro-mif-sleep.ko` | Out-of-tree модуль снижения частоты MIF в `s2idle` через `clk-acpm` (`ZUMAPRO_CLK_ACPM_DVFS_MIF = 0`), `dry_run=1` по умолчанию, пол 421 МГц (Шаг 2). | Собран `LLVM=1 W=1` без предупреждений; `vermagic: 7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89 SMP preempt mod_unload aarch64`; sha256 `0245c66e…c9f6` |
| `patches/0001-phy-pcie-zumapro-switch-PHY-clock-to-oscillator-befo.patch` | `git format-patch`-совместимый патч: переключает `SOC 0x4000` на осциллятор ДО `LTSSM_EN=0` и `SOFT_PWR_RESET` в `cp_zuma_phy_off()`, как в стоке (Шаг 3). | `git apply --check` на `K/` OK; оба пропатченных `.c` скомпилированы clang с флагами `.o.cmd` без предупреждений |
| `patches/0002-soc-samsung-gs101-pmu-expose-zuma-CPU_INFORM-and-wak.patch` | `git format-patch`-совместимый патч: открывает проверенные регистры `CPU_INFORM` (`0x0860..0x0880`), `WAKEUP_INT_EN`/`STAT` (`0x3944..0x3970`) и `EINT_WAKEUP_MASK` (`0x3a80..0x3a88`) в `zuma_pmu_registers[]` (Шаг 4). | `git apply --check` на `K/` OK; `gs101-pmu.c` скомпилирован clang с флагами `.o.cmd` без предупреждений |
| `overlays/modem-pdn-pins.dtso` → `out/modem-pdn-pins.dtbo` | DT-оверлей `pin-con-pdn = PREV` для 8 выходных линий `ap2cp` (заготовка для Шага 6 / `SYS_SLEEP`). | `cpp` + `dtc -@` + `fdtoverlay` на копию `stallion-overlaid.dtb` OK; sha256 `c3a5caaf…fc70` |

---

### 3.3 Порядок первой проверки сна с модемом (Шаг 1A, владелец рядом с телефоном)

#### Обязательные предусловия перед началом
1. **Базовый сон без модема уже работает:** выполнены шаги установки и T1–T3 из `sleep/REPORT.md` (`sleep.target` размаскирован, стоят хуки `omamobile-stallion-cpuidle`, `10-omamobile-stallion-sleep-watchdog.conf`, `omamobile-stallion-wifi`, `omamobile-stallion-nfc`, `linuxonpixel-nbd-nosleep.service`).
2. **Слот B имеет ≥ 2 попыток (лучше 3):** перед началом проверить в fastboot `fastboot getvar slot-retry-count:b`; если < 2 — сделать `fastboot --set-active=b`.
3. **Телефон на кабеле** (зарядка + USB SSH), корень на `/dev/mapper/linuxroot` (не NBD), **второй телефон владельца** под рукой для звонка и SMS.
4. **Поток журнала ядра пишется на ПК** в отдельном терминале:
   ```sh
   ssh phone 'journalctl -kf -o short-monotonic' | tee sleep-modem-kmsg-$(date +%Y%m%d-%H%M).log
   ```
5. **Усиление на случай паники (до перезагрузки):** `sysctl -w kernel.sysrq=1 kernel.panic=10`.

#### Этап M0 — проверки только на чтение (модем уже ONLINE и зарегистрирован)

```sh
# 1. Ядро, корень, UFS, C2-хук, сон, watchdogs
uname -r                                            # 7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89
findmnt -n -o SOURCE /                              # /dev/mapper/linuxroot (НЕ /dev/nbd*)
cat /sys/power/mem_sleep                            # [s2idle] deep
cat /sys/devices/platform/soc*/13200000.ufs/spm_lvl # 5
ls -l /usr/lib/systemd/system-sleep/                # должны быть omamobile-stallion-cpuidle и omamobile-modem-sit
systemctl show -p WatchdogUSec systemd-logind systemd-journald   # 0

# 2. Модем ONLINE, NV совпадают, UFS чистый
/usr/lib/omamobile-vendor/omamobile-modem-cp state  # ONLINE
/usr/lib/linuxonpixel/nv-check                      # 6 SAME
dmesg | grep -c ufshcd_err_handler                  # записать число
omamobile-sit status                                # registered (CS home/roaming)

# 3. Проверка cp2ap_wakeup как источника пробуждения и раннего отказа #232
irq=$(awk '/cp2ap_wakeup/ {sub(/:$/,"",$1); print $1; exit}' /proc/interrupts)
echo "cp2ap_wakeup irq=$irq wakeup=$(cat /sys/kernel/irq/$irq/wakeup)"   # ожидается: enabled
/usr/lib/omamobile-vendor/omamobile-modem-sleep-policy check || true
# Ожидается: "suspend with the modem up isn't verified..." (НЕ "lacks the modem link's early sleep refusal"!)

# 4. Проверка, что screen-state off успокаивает линк
# (при погашенном экране за 30 с не должно быть серии link up каждую секунду)
journalctl -b -u omamobile-sitd | grep -i 'Screen' | tail -5
systemd-inhibit --list                              # виден omamobile-stallion-modem
```

**Стоп на M0:** любой NV ≠ `SAME`; `spm_lvl != 5`; нет хука `omamobile-stallion-cpuidle` при наличии `cpuidle/state1`; `cp2ap_wakeup` `wakeup != enabled`; корень на NBD; `policy check` жалуется на отсутствие `#232`.

#### Установка стража звонков и конфига `follow_screen` (без перезагрузки)

```sh
# С ПК:
tar -C sleep-modem/stage --owner=0 --group=0 --numeric-owner -cf - . |
  ssh phone 'tar -C / --no-overwrite-dir -xpf -'
scp sleep-modem/tools/modem-sleep-test.sh phone:/run/modem-sleep-test.sh

# На телефоне:
systemctl daemon-reload
systemctl enable --now linuxonpixel-call-inhibit.service
systemctl status --no-pager linuxonpixel-call-inhibit.service
```

*(Если в `/etc/omamobile/modem-sit.conf` явно написано `follow_screen = no`, заменить на `yes`; drop-in `60-linuxonpixel-sleep.conf` работает, если ключ в `/etc/omamobile/modem-sit.conf` закомментирован. Если пришлось править `modem-sit.conf`, `sitd` подхватит его только после перезагрузки — не перезапускать `sitd` на том же CP!)*

#### Этап M1 — снятие блокировки на эту загрузку и 2 коротких сна по RTC

```sh
# На телефоне: снять блокировку сна ТОЛЬКО на эту загрузку (модем остаётся ONLINE!)
systemctl stop omamobile-stallion-modem-nosleep
systemd-inhibit --list                              # omamobile-stallion-modem исчез

# Отвязанный запуск (SSH рвётся во сне!): 2 цикла по 45 с
systemd-run --unit=modem-sleep-test -E N=2 -E S=45 bash /run/modem-sleep-test.sh
```

Через ~2,5 минуты проверить:
```sh
cat "$(ls -t /var/log/linuxonpixel/modem-sleep-*.log | head -1)"
```

- **Прошло (Pass M1):** оба цикла `ENTERED` (по ~45 с на PMIC IRQ или ранний выход по `cp2ap_wakeup`), `ufs=0 oops=0 ext4=0 pci_bad=0`, `cp=ONLINE`, `omamobile-sit status` отвечает без ошибок. В `dmesg` видны `Suspend prepare`, `Resume done`, `AP2CP_AP_ACTIVE` 0→1 и нет `Unable to change power state` / `Link Active not set` / `Can't set D0`.
- **Допустимо:** один из циклов получил `REFUSED` (`sleep refused before the freeze: link up`) — это штатная работа стража `#232`, главное, что после отказа `pci_bad=0` и `sitd` отвечает.
- **Стоп (Stop M1):** нет пробуждения 2 мин → см. «Восстановление»; любой `ufs`/`ext4`/`oops`/`pci_bad > 0`; `cp != ONLINE` или `sitd` перестал отвечать.

#### Этап M2 — пробуждение входящим SMS и входящим звонком (владелец с вторым телефоном)

1. **SMS во сне:**
   ```sh
   systemd-run --unit=modem-sleep-test -E N=1 -E S=180 -E WAIT_CALL=1 bash /run/modem-sleep-test.sh
   ```
   Подождать 20–30 с (экран погас, телефон уснул) и отправить SMS со второго телефона.
   - **Pass:** телефон просыпается раньше 180 с, в логе `wake irq <N> (cp2ap_wakeup)`, SMS принята в `sitd` / Plasma, `ufs=0 pci_bad=0 cp=ONLINE`.
2. **Входящий звонок во сне:**
   Запустить снова `N=1 S=180 WAIT_CALL=1`, через 30 с позвонить со второго телефона.
   - **Pass:** телефон просыпается по `cp2ap_wakeup`, `call-inhibit.py` захватывает блокировку сна (`linuxonpixel-call`) и зажигает экран, звонок принимается, голос идёт в обе стороны, после отбоя блокировка `linuxonpixel-call` снимается (`systemd-inhibit --list`), `cp=ONLINE`, `ufs=0`.
   - **Стоп:** звонок не разбудил телефон за 30 с (проверить `cp2ap_wakeup` счётчик в `/proc/interrupts` после пробуждения по RTC/кнопке); телефон уснул во время разговора; звук/модем сломались.

#### Этап M3 — серия 10 циклов по 60 с (на кабеле, владелец рядом)

```sh
systemd-run --unit=modem-sleep-test -E N=10 -E S=60 bash /run/modem-sleep-test.sh
```
Если на телефоне используется мобильный интернет (`omamobile-sit-data`), добавить `-E CHECK_DATA=1` (и проверить после каждого пробуждения, что `rmnet0` отвечает на ping).

#### Этап M4 — завершение и чистая перезагрузка

```sh
# Вернуть блокировку до следующей загрузки (если дальше не тестируем)
# и корректно завершить загрузку (НИКОГДА не reboot-to!):
systemctl reboot
```
После перезагрузки сразу проверить: `/usr/lib/linuxonpixel/nv-check` (6 `SAME`) и `journalctl -b -1 -u omamobile-stallion-modem | grep 'modem stopped'`.

#### Способ восстановления при отказе

1. **SSH отвечает, экран тёмный, модем отвалился (`Can't set D0` / `sitd` timeout), но хранилище живо:**
   - Не перезапускать модем в этой загрузке! Сохранить `dmesg > /var/log/linuxonpixel/modem-sleep-fail.log` и сделать `systemctl reboot`.
2. **SSH отвечает, но в `dmesg` есть `link startup failed` / `I/O error` / `emergency_ro` (мёртвое хранилище):**
   - Немедленно `echo b > /proc/sysrq-trigger` (нужен `kernel.sysrq=1`), на следующей загрузке проверить восстановление ext4 и `nv-check`.
3. **Телефон полностью молчит (SSH не отвечает, USB пропал, короткое нажатие Power не будит):**
   - **Не паниковать:** сначала сделать одно короткое нажатие Power и подождать 10 с.
   - Если тишина: принудительный сброс — держать **Power** ~30–40 с (если не сработало — **Power + Volume Up** ~20–30 с).
   - **Сразу зайти в fastboot** (удерживать **Volume Down** при запуске) и выполнить `fastboot getvar slot-retry-count:b`; если < 3, восстановить попытки `fastboot --set-active=b`, затем `fastboot reboot`.
   - На первой загрузке после зависания **до любых других перезагрузок** сохранить `cat /sys/fs/pstore/console-ramoops-0` и `/var/lib/systemd/pstore/*`, затем проверить `/usr/lib/linuxonpixel/nv-check` (если телефон успел откатиться в Android на слоте A, `nv-check` выдаст `DIFFERENT` — модем не запускать до нового бэкапа NV!).
4. **Мгновенный откат на любом этапе:**
   - В Шаге 1A ничего постоянного не включалось: просто перезагрузить телефон (при старте модема `omamobile-stallion-modem-nosleep` снова встанет сам).
   - В Шаге 1B: `touch /etc/omamobile/modem-suspend-disable` (или `rm /etc/omamobile/modem-suspend-enable`) и `systemctl reboot`.
   - Полный запрет любого сна системы: `systemctl mask sleep.target suspend.target`.
