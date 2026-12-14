#ifndef CYW43_CONFIGPORT_INCLUDED
#define CYW43_CONFIGPORT_INCLUDED
/**
 * @file cyw43_configport.h
 * What the vendored cyw43-driver (../../cyw43/src, included by its cyw43_config.h) asks
 * of the system it runs on, answered with nornOS and the RP2350 of the Pico 2 W: the
 * pins of the CYW43439, the bus (gSPI, nw_cyw43_bus.c), time, delays, the one lock
 * around the driver, the poll scheduling and the log (nw_cyw43_os.c). No lwIP: the
 * frames go to nornNET through nw_cyw43_netdev.c.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>              /* static_assert for cyw43_internal.h */
#include "nw_cyw43_port.h"

/* ---- what the driver is built with ---------------------------------------------------- */

#define CYW43_USE_SPI               1       /* the gSPI bus of the Pico W boards */
#define CYW43_LWIP                  0       /* nornNET instead (nw_cyw43_netdev.c) */
#define CYW43_NETUTILS              0
#define CYW43_GPIO                  1       /* the chip's GPIO 0 is the board's LED */
#define CYW43_WL_GPIO_COUNT         3
#define CYW43_NUM_GPIOS             CYW43_WL_GPIO_COUNT
#define CYW43_USE_OTP_MAC           1       /* the MAC from the chip's OTP */
#define CYW43_HAL_MAC_WLAN0         0
#define CYW43_IOCTL_TIMEOUT_US      1000000
#define CYW43_ENABLE_BLUETOOTH      0
#define CYW43_USE_STATS             0
#define CYW43_RESOURCE_ATTRIBUTE    __attribute__((aligned(4)))   /* the firmware: a constant in flash, read in place */
#define CYW43_CHIPSET_FIRMWARE_INCLUDE_FILE "firmware/w43439A0_7_95_49_00_combined.h"
#define CYW43_WIFI_NVRAM_INCLUDE_FILE       "firmware/wifi_nvram_43439.h"
#define STATIC static
#define CYW43_ARRAY_SIZE(a)         (sizeof(a) / sizeof((a)[0]))
#ifndef MIN
# define MIN(a, b)                  ((a) < (b) ? (a) : (b))     /* cyw43.h uses pico-sdk's */
#endif
#ifndef MAX
# define MAX(a, b)                  ((a) > (b) ? (a) : (b))
#endif

/* Errors the driver returns, negated. */
#define CYW43_EPERM                 1
#define CYW43_EIO                   5
#define CYW43_EINVAL                22
#define CYW43_ETIMEDOUT             110

/* ---- pins (hal/arm/board.h of nornCore names the same) ------------------------------- */

typedef uint32_t cyw43_hal_pin_obj_t;
#define CYW43_PIN_WL_REG_ON         NWC_PIN_REG_ON
#define CYW43_PIN_WL_HOST_WAKE      NWC_PIN_DATA        /* the data line doubles as the IRQ */
#define CYW43_PIN_WL_DATA_OUT       NWC_PIN_DATA
#define CYW43_PIN_WL_DATA_IN        NWC_PIN_DATA
#define CYW43_PIN_WL_CLOCK          NWC_PIN_CLK
#define CYW43_PIN_WL_CS             NWC_PIN_CS

#define CYW43_HAL_PIN_MODE_INPUT    0
#define CYW43_HAL_PIN_MODE_OUTPUT   1
#define CYW43_HAL_PIN_PULL_NONE     0
#define CYW43_HAL_PIN_PULL_UP       1
#define CYW43_HAL_PIN_PULL_DOWN     2
static inline int cyw43_hal_pin_read(cyw43_hal_pin_obj_t pin) { return nwc_pinRead(pin); }
static inline void cyw43_hal_pin_low(cyw43_hal_pin_obj_t pin) { nwc_pinWrite(pin, false); }
static inline void cyw43_hal_pin_high(cyw43_hal_pin_obj_t pin) { nwc_pinWrite(pin, true); }
static inline void cyw43_hal_pin_config(cyw43_hal_pin_obj_t pin, uint32_t mode, uint32_t pull, uint32_t alt)
{
    (void)alt;
    nwc_pinConfig(pin, mode == CYW43_HAL_PIN_MODE_OUTPUT, pull == CYW43_HAL_PIN_PULL_UP, pull == CYW43_HAL_PIN_PULL_DOWN);
}

void cyw43_hal_get_mac(int idx, uint8_t buf[6]);
void cyw43_hal_generate_laa_mac(int idx, uint8_t buf[6]);

/* ---- time ---------------------------------------------------------------------------- */

static inline uint32_t cyw43_hal_ticks_us(void) { return nwc_nowUs(); }
static inline uint32_t cyw43_hal_ticks_ms(void) { return nwc_nowUs() / 1000u; }
void cyw43_delay_ms(uint32_t ms);
void cyw43_delay_us(uint32_t us);
/* The driver's waits inside an ioctl and for transmit credit: a tick of the kernel,
   other tasks run meanwhile. */
#define CYW43_SDPCM_SEND_COMMON_WAIT    nwc_waitTick();
#define CYW43_DO_IOCTL_WAIT             nwc_waitTick();

/* ---- the lock and the poll ------------------------------------------------------------ */

#define CYW43_THREAD_ENTER          nwc_lock();
#define CYW43_THREAD_EXIT           nwc_unlock();
#define CYW43_THREAD_LOCK_CHECK     nwc_lockCheck();
void cyw43_schedule_internal_poll_dispatch(void (*func)(void));
#define CYW43_POST_POLL_HOOK        nwc_postPoll();

/* ---- the log: the driver's lines through nornWIFI's log classes --------------------- */

#define CYW43_PRINTF(...)           nwc_printf(3, __VA_ARGS__)
#define CYW43_INFO(...)             nwc_printf(3, __VA_ARGS__)
#define CYW43_WARN(...)             nwc_printf(2, __VA_ARGS__)
#define CYW43_DEBUG(...)            nwc_printf(4, __VA_ARGS__)
#define CYW43_VDEBUG(...)           ((void)0)
#define CYW43_VERBOSE_DEBUG         0

#endif  /* CYW43_CONFIGPORT_INCLUDED */
