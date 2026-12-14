# nornWIF as a module of a nornOS application. The application's app.mk says
#
#   NORNWIF_DIR = /path/to/nornWIF
#   MODULES    += $(NORNWIF_DIR)/nornwif.mk
#
# after nornNET's fragment if the stack is used too (the nornNET device is then compiled).
# The backend follows BOARD: esp32 is Espressif's binary radio libraries on the adapter of
# nw/esp32 (the glue that is not interrupt or timing critical runs from flash, nornOS
# FLASH_OBJS; the parts Espressif marks for IRAM stay in IRAM), pico2w the vendored
# cyw43-driver (cyw43/) on the bus and OS layer of nw/cyw43. nw/*.c is common to both.
# An nw_config.h next to the application overrides the NW_CFG_* defaults.
NW_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))

ifeq ($(BOARD),esp32)
  NW_BACKEND = esp32
else ifeq ($(BOARD),pico2w)
  NW_BACKEND = cyw43
else
  $(error nornWIF runs on BOARD=esp32 and BOARD=pico2w)
endif

MOD_INC    += -I$(NW_DIR)/nw
# The `wifi` command for the nosh shell (cmd/nw_cmd_wifi.c, cmd/nw_cmd.h) is compiled
# only when nosh.mk is among the application's MODULES, and linked only when the
# application registers it: an application that hard codes its network carries none of it.
ifneq ($(filter %/nosh.mk,$(MODULES)),)
  MOD_SRC        += $(NW_DIR)/cmd/nw_cmd_wifi.c
  MOD_INC        += -I$(NW_DIR)/cmd
  MOD_FLASH_OBJS += *nw_cmd_wifi.o
endif
MOD_CFLAGS += -DNW_NORNOS
ifneq ($(wildcard $(APPDIR)/nw_config.h),)
  MOD_CFLAGS += -DNW_CONFIG_H
endif
ifdef NORNNET_DIR
  MOD_CFLAGS += -DNW_CFG_NORNNET=1
endif
# NW_SOFTAP=1: the soft AP (nw_apStart) is compiled, -DNW_CFG_SOFTAP=1. Without it
# nothing of the AP is in the image.
NW_SOFTAP   ?= 0

# ======================================================================================
ifeq ($(NW_BACKEND),esp32)

# The sources in the order the one directory once listed them (the ESP32 image stays the
# same to the byte).
MOD_SRC    += $(NW_DIR)/nw/esp32/nw_ap.c $(NW_DIR)/nw/nw_net.c $(NW_DIR)/nw/esp32/nw_netdev.c \
              $(NW_DIR)/nw/esp32/nw_osi.c $(NW_DIR)/nw/esp32/nw_phy.c $(NW_DIR)/nw/esp32/nw_phy_init_data.c \
              $(NW_DIR)/nw/nw_printf.c $(NW_DIR)/nw/esp32/nw_regulatory.c $(NW_DIR)/nw/esp32/nw_supplicant.c \
              $(NW_DIR)/nw/esp32/nw_wifi.c
MOD_INC    += -isystem $(NW_DIR)/include -isystem $(NW_DIR)/include/esp_private -isystem $(NW_DIR)/include/stubs
MOD_CFLAGS += -DNW_BACKEND_ESP32=1

# The ROM functions Espressif's binary libraries (lib/esp32/VERSION says which) use; the
# libraries themselves are linked below together with the supplicant.
MOD_LD     += $(NW_DIR)/port/esp32_rom_wifi.ld

# Placement (see nornOS esp32.ld): everything of the libraries in flash except the
# sections Espressif keeps in IRAM by default (ESP_WIFI_IRAM_OPT, RX_IRAM_OPT); the sleep
# related IRAM sections go to flash as with the default configuration. Log strings are
# constants in flash. Of our own code only the adapter stays in IRAM.
#
# Memory knobs, on the make command line or in app.mk (nornInternal/nornWIFI/plan.md has the measurements):
#   NW_IRAM_OPT=0  the library's hot paths (.wifi0iram, .wifirxiram, .wifiextrairam,
#                  about 25 KB) run from flash too, as with ESP_WIFI_IRAM_OPT=n in ESP-IDF;
#                  the cache is never disabled under nornOS so this is safe, only slower.
#   NW_SMALL=1     the small buffer profile of nw_config.h (fewer RX/TX buffers, no AMPDU).
#   NW_SOFTAP=1    the soft AP (nw/esp32/nw_ap.c, nw_apStart) is compiled, -DNW_CFG_SOFTAP=1, and
#                  with NW_SOFTAP_WPA2=1 (the default then) the supplicant's hostapd part
#                  for WPA2-PSK on the AP; NW_SOFTAP_WPA2=0 gives an image that can only
#                  open an unprotected AP. Without NW_SOFTAP nothing of the AP is compiled.
NW_IRAM_OPT ?= 1
NW_SMALL    ?= 0
NW_SOFTAP_WPA2 ?= $(NW_SOFTAP)
MOD_FLASH_OBJS += *libnet80211.a *libpp.a *libcore.a *libphy.a *librtc.a \
                  *nw_wifi.o *nw_phy.o *nw_printf.o *nw_regulatory.o *nw_phy_init_data.o
NW_HOT_SECTIONS := .wifi0iram .wifi0iram.* .wifirxiram .wifirxiram.* .wifiextrairam .wifiextrairam.*
ifeq ($(NW_IRAM_OPT),0)
  MOD_FLASH_SECTIONS += $(NW_HOT_SECTIONS)
  MOD_CFLAGS += -DNW_CFG_IRAM_OPT=0
else
  MOD_IRAM_SECTIONS += $(NW_HOT_SECTIONS)
endif
ifeq ($(NW_SMALL),1)
  MOD_CFLAGS += -DNW_CFG_BUFFERS_SMALL=1
endif
ifeq ($(NW_SOFTAP),1)
  MOD_CFLAGS += -DNW_CFG_SOFTAP=1 -DNW_CFG_SOFTAP_WPA2=$(NW_SOFTAP_WPA2)
  MOD_FLASH_OBJS += *nw_ap.o
endif
MOD_FLASH_SECTIONS += .wifislpiram .wifislpiram.* .wifiorslpiram .wifiorslpiram.* \
                      .wifislprxiram .wifislprxiram.* .phyiram .phyiram.* .coexiram .coexiram.* \
                      .coexsleepiram .coexsleepiram.*
MOD_FLASH_RODATA_SECTIONS += .rodata_wlog_error .rodata_wlog_error.* .rodata_wlog_warning .rodata_wlog_warning.* \
                             .rodata_wlog_info .rodata_wlog_info.* .rodata_wlog_debug .rodata_wlog_debug.* \
                             .rodata_wlog_verbose .rodata_wlog_verbose.*

# The WPA supplicant for the station, ESP-IDF's port of wpa_supplicant (supplicant/,
# BSD licence), compiled here into its own library with the defines ESP-IDF uses, less
# WPS, WPA3, enterprise EAP and the soft AP: WPA and WPA2 personal with PMF. The sources
# are compiled as they are, warnings off, so they keep their own include layout.
SUPP_DIR  := $(NW_DIR)/supplicant
SUPP_SRC  := esp_supplicant/src/esp_wpa_main.c esp_supplicant/src/esp_wpas_glue.c \
             esp_supplicant/src/esp_common.c \
             port/os_xtensa.c port/eloop.c \
             src/rsn_supp/wpa.c src/rsn_supp/wpa_ie.c src/rsn_supp/pmksa_cache.c \
             src/common/wpa_common.c src/common/ieee802_11_common.c \
             src/utils/common.c src/utils/wpabuf.c src/utils/wpa_debug.c \
             src/crypto/crypto_ops.c src/crypto/crypto_internal.c \
             src/crypto/sha1.c src/crypto/sha1-internal.c src/crypto/sha1-pbkdf2.c src/crypto/sha1-prf.c \
             src/crypto/sha256.c src/crypto/sha256-internal.c src/crypto/sha256-prf.c src/crypto/sha256-kdf.c \
             src/crypto/aes-internal.c src/crypto/aes-internal-enc.c src/crypto/aes-internal-dec.c \
             src/crypto/aes-unwrap.c src/crypto/aes-wrap.c src/crypto/aes-omac1.c src/crypto/aes-ccm.c \
             src/crypto/md5.c src/crypto/md5-internal.c src/crypto/rc4.c src/crypto/aes-cbc.c src/crypto/ccmp.c
SUPP_DEFS := -DESP_PLATFORM=1 -D__ets__ -DESP_SUPPLICANT -DIEEE8021X_EAPOL -DESPRESSIF_USE -DCONFIG_IEEE80211W \
             -DCONFIG_SHA256 -DCONFIG_NO_RADIUS -DCONFIG_CRYPTO_INTERNAL
# The AP side (NW_SOFTAP_WPA2=1): the hostapd part of the same port, WPA2-PSK only (no
# SAE, no WPS registrar), built into a library of its own name so that the two variants
# never share stale objects.
SUPP_VARIANT :=
ifeq ($(NW_SOFTAP_WPA2),1)
  SUPP_SRC  += esp_supplicant/src/esp_hostap.c \
               src/ap/ap_config.c src/ap/sta_info.c src/ap/ieee802_1x.c \
               src/ap/wpa_auth.c src/ap/wpa_auth_ie.c src/ap/pmksa_cache_auth.c src/ap/ieee802_11.c
  SUPP_DEFS += -DCONFIG_ESP_WIFI_SOFTAP_SUPPORT=1
  SUPP_VARIANT := -ap
endif
SUPP_OBJ  := $(patsubst %.c,$(BUILD)/mod/nwsupp$(SUPP_VARIANT)/%.o,$(SUPP_SRC))
SUPP_LIB  := $(BUILD)/mod/libnwsupp$(SUPP_VARIANT).a
SUPP_INC  := -isystem $(NW_DIR)/include/stubs -I$(SUPP_DIR)/port/include -I$(SUPP_DIR)/include \
             -I$(SUPP_DIR)/esp_supplicant/include -I$(SUPP_DIR)/esp_supplicant/src \
             -I$(SUPP_DIR)/src -I$(SUPP_DIR)/src/utils -I$(SUPP_DIR)/src/crypto
SUPP_CFLAGS = -std=gnu99 -Os -g -mlongcalls -ffunction-sections -fdata-sections -fno-common -w \
              -DF_CPU=$(F_CPU) -DHAL_APB_HZ=$(APB_HZ) $(SUPP_DEFS) $(SUPP_INC) $(INC) -MMD -MP

$(BUILD)/mod/nwsupp$(SUPP_VARIANT)/%.o: $(SUPP_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SUPP_CFLAGS) -c -o $@ $<

$(SUPP_LIB): $(SUPP_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

-include $(SUPP_OBJ:.o=.d)

MOD_LIBS   += $(SUPP_LIB)
# NW_LIBS: directory of Espressif's binary libraries (default lib/esp32; another version
# can be tried from the command line).
NW_LIBS ?= $(NW_DIR)/lib/esp32
MOD_LDLIBS += -Wl,--start-group $(SUPP_LIB) -L$(NW_LIBS) -lnet80211 -lpp -lcore -lphy -lrtc -Wl,--end-group
MOD_FLASH_OBJS += *libnwsupp.a *libnwsupp-ap.a

# ======================================================================================
else  # cyw43

# Our code: the OS layer (tasks, lock, interrupt, timers, events), the nornNET devices,
# the station and the AP on top of the driver's API. The bus is in the driver's library
# below, since it includes the driver's internal header.
MOD_SRC    += $(NW_DIR)/nw/nw_net.c $(NW_DIR)/nw/nw_printf.c \
              $(NW_DIR)/nw/cyw43/nw_cyw43_os.c $(NW_DIR)/nw/cyw43/nw_cyw43_netdev.c \
              $(NW_DIR)/nw/cyw43/nw_cyw43_sta.c $(NW_DIR)/nw/cyw43/nw_cyw43_ap.c
MOD_INC    += -I$(NW_DIR)/nw/cyw43 -isystem $(NW_DIR)/cyw43/src -isystem $(NW_DIR)/cyw43
MOD_CFLAGS += -DNW_BACKEND_CYW43=1
ifeq ($(NW_SOFTAP),1)
  MOD_CFLAGS += -DNW_CFG_SOFTAP=1 -DNW_CFG_SOFTAP_WPA2=1    # WPA2 is in the chip's firmware
endif

# The vendored driver (cyw43/src, MIT, unchanged) and our gSPI bus underneath it, compiled
# as they are (C11, warnings off) into a library of their own; the firmware blob is a
# constant in the library's object (CYW43_RESOURCE_ATTRIBUTE), read from flash in place.
CYW43_SRC := cyw43/src/cyw43_ll.c cyw43/src/cyw43_ctrl.c cyw43/src/cyw43_stats.c nw/cyw43/nw_cyw43_bus.c
CYW43_OBJ := $(patsubst %.c,$(BUILD)/mod/cyw43/%.o,$(CYW43_SRC))
CYW43_LIB := $(BUILD)/mod/libcyw43.a
CYW43_CFLAGS = -std=gnu11 -Os -g $(CORE) -ffunction-sections -fdata-sections -fno-common -w \
               -DF_CPU=$(F_CPU) $(SOC_CFLAGS) -DNW_NORNOS -DNW_BACKEND_CYW43=1 $(if $(filter 1,$(NW_SOFTAP)),-DNW_CFG_SOFTAP=1) \
               $(if $(wildcard $(APPDIR)/nw_config.h),-DNW_CONFIG_H) $(if $(NORNNET_DIR),-DNW_CFG_NORNNET=1) \
               $(INC) $(MOD_INC) -MMD -MP

# The driver's event handler gets another name so that nw_cyw43_os.c can stand in front
# of it (the ICV error, see there); the file itself is not touched.
$(BUILD)/mod/cyw43/cyw43/src/cyw43_ctrl.o: CYW43_CFLAGS += -Dcyw43_cb_process_async_event=nwc_driverAsyncEvent

$(BUILD)/mod/cyw43/%.o: $(NW_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CYW43_CFLAGS) -c -o $@ $<

$(CYW43_OBJ): $(NW_DIR)/nornwif.mk $(NW_DIR)/nw/cyw43/cyw43_configport.h

$(CYW43_LIB): $(CYW43_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

-include $(CYW43_OBJ:.o=.d)

MOD_LIBS   += $(CYW43_LIB)
MOD_LDLIBS += $(CYW43_LIB)

endif
