# nw06: the soft AP. Starts the AP (nornSpot, WPA2-PSK nornSpot; NW_SOFTAP_WPA2=0 on the
# make line gives an open AP instead) with the static address 192.168.4.1/24 on nornNET,
# logs stations joining and leaving, counts their frames, answers ARP and ping, and shows
# the DHCP discovers they send (there is no server yet, portal plan step 3). PASS when the
# AP came up and stayed up; whether a station joined is in the log, that needs a phone or
# a computer next to the board. Board only.
BOARD       ?= esp32
ONLY_BOARDS  = esp32 pico2w
NW_BOARD_ONLY = 1
NW_MON_SECS  = 90
NW_SOFTAP    = 1
NORNNET_DIR  = $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../../nornNET)
MODULES     += $(NORNNET_DIR)/nornnet.mk
NORNWIF_DIR  = $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../..)
MODULES     += $(NORNWIF_DIR)/nornwif.mk
FLASH_OBJS  += *nn_*.o *libgcc.a *libc.a
