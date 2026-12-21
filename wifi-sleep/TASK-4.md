# Продолжение 4: результаты шагов d3diag и host_cap на телефоне; подготовка Wi-Fi к глубокому сну

Запреты прежние (телефон не трогать, sudo нет, писать только в `wifi-sleep/`, дерево ядра не менять). Отвечай по-русски.

## Что получилось на телефоне с твоим модулем df855bbf… (21.12.2026, основной сеанс)

1. **`pcie_hot_resume=1 pcie_d3_diag=1`**, s2idle 30 с:
   ```
   d3 step 1/4 pre-inform: htod_mb=0x00000000 dtoh_mb=0x00000000 mbint=0x00000000 host_cap=0x00000000 clean=0 ds_mode=0
   D3 ACK by shared-memory mailbox after 7584 us
   d3 step 2/4 post-ack: via=shared-memory mailbox us=7601 raw_mb=0x00000001 htod_mb=0x00000000 dtoh_mb=0x00000000
   d3 step 3/4 +20ms: htod_mb=0x00000000 dtoh_mb=0x10000003
   d3 step 4/4 exit: returning 0
   ... resume step 2/5: dtoh_mb=0x10000003 alive=1 → hot resume → brcmf_fw_crashed
   ```
   То есть в пределах 20 мс после ACK прошивка выставляет DS_ENTER_REQ и FWHALT.
2. **`+ pcie_set_host_cap=1`** («wrote host_cap=0x00801407 (version=7 flags=0x70050107)»):
   ```
   D3 ACK by control message after 7283 us
   d3 step 2/4 post-ack: via=control message us=7301 raw_mb=0x00000001 htod_mb=0x00000000 dtoh_mb=0x00000000
   d3 step 3/4 +20ms: htod_mb=0xffffffff dtoh_mb=0xffffffff      (само чтение заняло ~580 мс)
   resume step 1/5: bar0=0x18001000 bar1=0x00800000 mbint=0x00000000 flags=0x70050107
   resume step 2/5: intmask=0x390083c0 shared_addr=0xffffffff (expect 0x008517fc) dtoh_mb=0xffffffff alive=0
   device lost its state in sleep, probing again
   brcmf_pcie_download_fw_nvram: FW failed to initialize / Dongle setup failed  (повторялось при каждой перезагрузке модуля)
   ```
   После этого чип не поднимался ни перезагрузкой `brcmfmac`, ни `rmmod pcie_gs201` + `modprobe pcie_gs201` + `modprobe brcmfmac` (снова «FW failed to initialize», затем AER: `CmpltAbrt`, `NonFatalErr`, TLP Header `0x00000001 0x0000000f 0x60400408 0x00000000`). Помогла только перезагрузка телефона. Шаг 3 (`pcie_d3_clean`) поэтому не делался.
   Вывод основного сеанса: с `host_cap` прошивка после D3 действительно уходит в свой deep sleep (TCM недоступна, чтения 0xffffffff), но выйти из него без device-wake / power cycle не может. Без `host_cap` она не уходит в deep sleep, а падает.

## Что нужно

1. Разбери по bcmdhd4383, как хост выводит чип из deep sleep после D3 при `INBAND_DS` / `NO_OOB_DW` / `HOSTRDY` (in-band device wake: `H2D_HOST_DS_ACK`, `H2D_HOST_DEVICE_WAKE`, `DS_EXIT` через mailbox/DB, `dhd_bus_set_device_wake`, `dhdpcie_bus_ds_*`, что нужно сделать ДО обращения к TCM после D3, и что делает `dhdpcie_bus_resume`). Сделай вариант, в котором `host_cap` объявлен, D3 входит чисто, а выход из сна идёт как в bcmdhd. Добавь способ восстановить чип без перезагрузки телефона, если он завис (полный сброс через `WL_REG_ON` = gph3-4 или PERST#, если наш драйвер/дерево это позволяют; что делает `pcie_gs201` при `rmmod`/`probe` с этими линиями).
2. **Глубокий сон.** Основной сеанс сейчас доводит SYS_SLEEP (`deep-sleep/`). Для Wi-Fi в этом режиме нужно: у `pcie_gs201.c` и `phy-zuma-pcie.c` в нашем дереве нет PM-операций — что делает сток (`pcie-exynos-rc.c`) с контроллером Wi-Fi при системном сне (L2/L3, PME_Turn_Off, выключение PHY, сохранение/восстановление регистров, `ep-device-type`), и что нужно добавить в наши драйверы, чтобы Wi-Fi пережил SYS_SLEEP хотя бы с перезагрузкой прошивки, а в идеале оставался на связи. Подготовь патчи (по умолчанию поведение не меняется) с `git apply --check` и компиляцией.
3. Обнови `REPORT.md` (порядок проверок на телефоне по одному параметру, признаки остановки и способ восстановления чипа), `build.sh`, собери модули.

## Что сдать

Краткий итог: как правильно выводить чип из deep sleep, что изменено, что нужно для SYS_SLEEP, порядок проверок. Файлы и сборка.
