/* Not the ESP-IDF event loop: only the event base type the WiFi headers need. Events
   reach the application through nw_onEvent (nw.h). */
#ifndef NW_STUB_ESP_EVENT_INCLUDED
#define NW_STUB_ESP_EVENT_INCLUDED
#include "esp_event_base.h"
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

/* ESP-IDF's post call, used by the hostapd part of the supplicant (WIFI_EVENT_AP_WRONG_PASSWORD):
   defined in nw_osi.c with the soft AP (NW_CFG_SOFTAP), the same queue the library posts to. */
esp_err_t esp_event_post(const char *eventBase, int32_t eventId, const void *eventData, size_t eventDataSize, uint32_t ticksToWait);
#endif
