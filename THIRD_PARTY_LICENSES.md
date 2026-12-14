# Third-party components

Components of third parties included with nornRTOS, which are not covered by
LICENSE.md (Apache License 2.0) and are licensed under their own terms.

| component | where | licence | notes |
|---|---|---|---|
| Espressif ESP32 WiFi libraries (libnet80211, libpp, libcore, libcoexist, libespnow, libmesh, libsmartconfig, libwapi) | nornWIFI/lib/esp32, nornSDK/lib/esp32/espressif | Espressif binary licence, nornWIFI/lib/LICENSE.esp32-wifi-lib | binary only, version in nornWIFI/lib/esp32/VERSION |
| Espressif ESP32 PHY library (libphy) and RTC library (librtc) | same | nornWIFI/lib/LICENSE.esp-phy-lib | binary only |
| Espressif coexistence library | same | nornWIFI/lib/LICENSE.esp-coex-lib | binary only |
| ESP-IDF headers for the radio API (esp_wifi.h, esp_wifi_types.h, esp_err.h, the esp_private and stub headers) and the regulatory and PHY calibration tables (nw_regulatory.c, nw_phy_init_data.c) | nornWIFI/include, nornWIFI/nw, nornSDK/include/nornWIFI/esp | Apache License 2.0, Espressif Systems (Shanghai) Co. Ltd. | from ESP-IDF v5.5.x |
| wpa_supplicant, ESP-IDF's port | nornWIFI/supplicant, built into libnwsupp.a | BSD-3-Clause, Jouni Malinen and contributors; ESP-IDF additions Apache License 2.0 | WPA/WPA2 personal with PMF only |
| cyw43-driver, the CYW43xx WiFi driver | nornWIFI/cyw43/src (unchanged), built into libcyw43.a for BOARD=pico2w | MIT, George Robotics Pty Ltd (nornWIFI/cyw43/LICENSE) | tag v2.0.0; the SDIO, Bluetooth and lwIP files are carried but not built |
| CYW43439 WiFi firmware and CLM blob (w43439A0_7_95_49_00_combined.h) and NVRAM settings (wifi_nvram_43439.h) | nornWIFI/cyw43/firmware, from the cyw43-driver repository | Infineon (Cypress/Broadcom) binary, redistributed for use with the CYW43439 as the cyw43-driver and the pico-sdk do; NVRAM "Copyright Broadcom Corporation" | binary only, 224 KB in flash |
| The gSPI bus framing of nornWIFI/nw/cyw43/nw_cyw43_bus.c follows pico-sdk's cyw43_bus_pio_spi.c | nornWIFI/nw/cyw43 | BSD-3-Clause, Raspberry Pi (Trading) Ltd, for what is theirs; the file is otherwise nornWIFI's | structure and register framing, no code copied verbatim |
| newlib (libc) and libgcc of the xtensa-esp-elf toolchain | linked into ESP32 images | newlib: BSD and similar per file; libgcc: GPL-3.0 with the GCC Runtime Library Exception | toolchain runtime, not distributed as source here |
| avr-libc and libgcc of the AVR toolchain | linked into AVR images | avr-libc: BSD-3-Clause; libgcc: GPL-3.0 with the GCC Runtime Library Exception | toolchain runtime |
