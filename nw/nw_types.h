#ifndef NW_TYPES_INCLUDED
#define NW_TYPES_INCLUDED
/**
 * @file nw_types.h
 * The types of nornWIFI's API, the same on every chip: the error code, the security
 * mode, a scan record, the station list of the soft AP, the event ids and their data,
 * the disconnect reasons and the power save modes.
 *
 * Two backends build them. On the ESP32 (NW_BACKEND_ESP32) they are Espressif's own
 * types under nornWIFI's names, so that the radio libraries' structures pass through
 * untouched and an ESP32 image is the same to the byte as before the names existed. On
 * the CYW43439 (NW_BACKEND_CYW43, the Pico 2 W) they are nornWIFI's own definitions.
 *
 * The Espressif names (esp_err_t, ESP_OK, wifi_ap_record_t, WIFI_AUTH_OPEN,
 * WIFI_EVENT_STA_CONNECTED, ...) remain available on both chips as aliases, at the end
 * of this file, so that an application written against them builds on either. New code
 * uses the nw_ and NW_ names.
 */

#include <stdint.h>
#include <stdbool.h>

#ifndef NW_BACKEND_CYW43
# define NW_BACKEND_CYW43   0
#endif
#ifndef NW_BACKEND_ESP32
# define NW_BACKEND_ESP32   (!NW_BACKEND_CYW43)
#endif

#if NW_BACKEND_ESP32

#include "esp_err.h"
#include "esp_wifi_types.h"

/** Error codes: NW_OK is 0, the rest ESP-IDF's (esp_err.h). */
typedef esp_err_t nw_err_t;
#define NW_OK                   ESP_OK
#define NW_FAIL                 ESP_FAIL
#define NW_ERR_TIMEOUT          ESP_ERR_TIMEOUT
#define NW_ERR_INVALID_STATE    ESP_ERR_INVALID_STATE
#define NW_ERR_INVALID_ARG      ESP_ERR_INVALID_ARG
#define NW_ERR_NOT_SUPPORTED    ESP_ERR_NOT_SUPPORTED
#define NW_ERR_NO_MEM           ESP_ERR_NO_MEM

typedef wifi_auth_mode_t nw_authMode_t;
#define NW_AUTH_OPEN            WIFI_AUTH_OPEN
#define NW_AUTH_WEP             WIFI_AUTH_WEP
#define NW_AUTH_WPA_PSK         WIFI_AUTH_WPA_PSK
#define NW_AUTH_WPA2_PSK        WIFI_AUTH_WPA2_PSK
#define NW_AUTH_WPA_WPA2_PSK    WIFI_AUTH_WPA_WPA2_PSK
#define NW_AUTH_ENTERPRISE      WIFI_AUTH_ENTERPRISE
#define NW_AUTH_WPA3_PSK        WIFI_AUTH_WPA3_PSK
#define NW_AUTH_WPA2_WPA3_PSK   WIFI_AUTH_WPA2_WPA3_PSK
#define NW_AUTH_OTHER           WIFI_AUTH_MAX

/** A network seen by a scan: ssid (NUL terminated), bssid, primary (the channel), rssi
    (dBm) and authmode; Espressif's record carries more. */
typedef wifi_ap_record_t nw_apRecord_t;

#define NW_AP_MAX_STA           ESP_WIFI_MAX_CONN_NUM
typedef wifi_sta_info_t nw_staInfo_t;       /**< mac, rssi */
typedef wifi_sta_list_t nw_staList_t;       /**< sta[NW_AP_MAX_STA], num */

/* Events (nw_onEvent): the id and the data that comes with it. */
#define NW_EVENT_STA_START          WIFI_EVENT_STA_START
#define NW_EVENT_STA_STOP           WIFI_EVENT_STA_STOP
#define NW_EVENT_SCAN_DONE          WIFI_EVENT_SCAN_DONE
#define NW_EVENT_STA_CONNECTED      WIFI_EVENT_STA_CONNECTED
#define NW_EVENT_STA_DISCONNECTED   WIFI_EVENT_STA_DISCONNECTED
#define NW_EVENT_AP_START           WIFI_EVENT_AP_START
#define NW_EVENT_AP_STOP            WIFI_EVENT_AP_STOP
#define NW_EVENT_AP_STACONNECTED    WIFI_EVENT_AP_STACONNECTED
#define NW_EVENT_AP_STADISCONNECTED WIFI_EVENT_AP_STADISCONNECTED
#define NW_EVENT_AP_WRONG_PASSWORD  WIFI_EVENT_AP_WRONG_PASSWORD
typedef wifi_event_sta_connected_t nw_eventStaConnected_t;          /**< ssid, ssid_len, bssid, channel */
typedef wifi_event_sta_disconnected_t nw_eventStaDisconnected_t;    /**< ssid, ssid_len, bssid, reason, rssi */
typedef wifi_event_ap_staconnected_t nw_eventApStaConnected_t;      /**< mac, aid */
typedef wifi_event_ap_stadisconnected_t nw_eventApStaDisconnected_t; /**< mac, aid, reason */
typedef wifi_event_ap_wrong_password_t nw_eventApWrongPassword_t;   /**< mac */

/* Disconnect reasons (nw_lastDisconnectReason): 802.11's codes below 200, the
   station's own above. */
#define NW_REASON_UNSPECIFIED       WIFI_REASON_UNSPECIFIED
#define NW_REASON_AUTH_LEAVE        WIFI_REASON_AUTH_LEAVE
#define NW_REASON_ASSOC_LEAVE       WIFI_REASON_ASSOC_LEAVE
#define NW_REASON_BEACON_TIMEOUT    WIFI_REASON_BEACON_TIMEOUT
#define NW_REASON_NO_AP_FOUND       WIFI_REASON_NO_AP_FOUND
#define NW_REASON_AUTH_FAIL         WIFI_REASON_AUTH_FAIL
#define NW_REASON_ASSOC_FAIL        WIFI_REASON_ASSOC_FAIL
#define NW_REASON_HANDSHAKE_TIMEOUT WIFI_REASON_HANDSHAKE_TIMEOUT
#define NW_REASON_CONNECTION_FAIL   WIFI_REASON_CONNECTION_FAIL

/* Power save (NW_CFG_PS). */
#define NW_PS_NONE              WIFI_PS_NONE
#define NW_PS_MIN_MODEM         WIFI_PS_MIN_MODEM
#define NW_PS_MAX_MODEM         WIFI_PS_MAX_MODEM

#else  /* NW_BACKEND_CYW43 */

/** Error codes: 0 for success, negative otherwise. */
typedef int32_t nw_err_t;
#define NW_OK                   0
#define NW_FAIL                 (-1)
#define NW_ERR_TIMEOUT          (-2)
#define NW_ERR_INVALID_STATE    (-3)
#define NW_ERR_INVALID_ARG      (-4)
#define NW_ERR_NOT_SUPPORTED    (-5)
#define NW_ERR_NO_MEM           (-6)

typedef enum nw_authMode
{
    NW_AUTH_OPEN = 0,
    NW_AUTH_WEP,
    NW_AUTH_WPA_PSK,
    NW_AUTH_WPA2_PSK,
    NW_AUTH_WPA_WPA2_PSK,
    NW_AUTH_ENTERPRISE,
    NW_AUTH_WPA3_PSK,
    NW_AUTH_WPA2_WPA3_PSK,
    NW_AUTH_OTHER
} nw_authMode_t;

/** A network seen by a scan. */
typedef struct nw_apRecord
{
    uint8_t bssid[6];
    uint8_t ssid[33];           /**< NUL terminated */
    uint8_t primary;            /**< the channel */
    int8_t rssi;                /**< dBm */
    nw_authMode_t authmode;
} nw_apRecord_t;

#define NW_AP_MAX_STA           10
typedef struct nw_staInfo
{
    uint8_t mac[6];
    int8_t rssi;                /**< 0 when the chip does not report it */
} nw_staInfo_t;
typedef struct nw_staList
{
    nw_staInfo_t sta[NW_AP_MAX_STA];
    int num;
} nw_staList_t;

/* Events (nw_onEvent): the id and the data that comes with it. */
enum
{
    NW_EVENT_STA_START = 0,
    NW_EVENT_STA_STOP,
    NW_EVENT_SCAN_DONE,
    NW_EVENT_STA_CONNECTED,
    NW_EVENT_STA_DISCONNECTED,
    NW_EVENT_AP_START,
    NW_EVENT_AP_STOP,
    NW_EVENT_AP_STACONNECTED,
    NW_EVENT_AP_STADISCONNECTED,
    NW_EVENT_AP_WRONG_PASSWORD
};
typedef struct nw_eventStaConnected
{
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t channel;
} nw_eventStaConnected_t;
typedef struct nw_eventStaDisconnected
{
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t reason;             /**< NW_REASON_* */
    int8_t rssi;
} nw_eventStaDisconnected_t;
typedef struct nw_eventApStaConnected
{
    uint8_t mac[6];
    uint8_t aid;
} nw_eventApStaConnected_t;
typedef struct nw_eventApStaDisconnected
{
    uint8_t mac[6];
    uint8_t aid;
    uint8_t reason;
} nw_eventApStaDisconnected_t;
typedef struct nw_eventApWrongPassword
{
    uint8_t mac[6];
} nw_eventApWrongPassword_t;

/* Disconnect reasons (nw_lastDisconnectReason): 802.11's codes below 200, the
   station's own above, the numbers Espressif's station uses so that a log reads the
   same on both chips. */
#define NW_REASON_UNSPECIFIED       1
#define NW_REASON_AUTH_LEAVE        3
#define NW_REASON_ASSOC_LEAVE       8
#define NW_REASON_BEACON_TIMEOUT    200
#define NW_REASON_NO_AP_FOUND       201
#define NW_REASON_AUTH_FAIL         202
#define NW_REASON_ASSOC_FAIL        203
#define NW_REASON_HANDSHAKE_TIMEOUT 204
#define NW_REASON_CONNECTION_FAIL   205

/* Power save (NW_CFG_PS). */
#define NW_PS_NONE              0
#define NW_PS_MIN_MODEM         1
#define NW_PS_MAX_MODEM         2

/* ---- the Espressif names, for applications written against them ------------------- */

typedef nw_err_t esp_err_t;
#define ESP_OK                  NW_OK
#define ESP_FAIL                NW_FAIL
#define ESP_ERR_TIMEOUT         NW_ERR_TIMEOUT
#define ESP_ERR_INVALID_STATE   NW_ERR_INVALID_STATE
#define ESP_ERR_INVALID_ARG     NW_ERR_INVALID_ARG
#define ESP_ERR_NOT_SUPPORTED   NW_ERR_NOT_SUPPORTED
#define ESP_ERR_NO_MEM          NW_ERR_NO_MEM
typedef nw_authMode_t wifi_auth_mode_t;
#define WIFI_AUTH_OPEN          NW_AUTH_OPEN
#define WIFI_AUTH_WEP           NW_AUTH_WEP
#define WIFI_AUTH_WPA_PSK       NW_AUTH_WPA_PSK
#define WIFI_AUTH_WPA2_PSK      NW_AUTH_WPA2_PSK
#define WIFI_AUTH_WPA_WPA2_PSK  NW_AUTH_WPA_WPA2_PSK
#define WIFI_AUTH_ENTERPRISE    NW_AUTH_ENTERPRISE
#define WIFI_AUTH_WPA3_PSK      NW_AUTH_WPA3_PSK
#define WIFI_AUTH_WPA2_WPA3_PSK NW_AUTH_WPA2_WPA3_PSK
typedef nw_apRecord_t wifi_ap_record_t;
typedef nw_staInfo_t wifi_sta_info_t;
typedef nw_staList_t wifi_sta_list_t;
#define WIFI_EVENT_STA_START            NW_EVENT_STA_START
#define WIFI_EVENT_STA_STOP             NW_EVENT_STA_STOP
#define WIFI_EVENT_SCAN_DONE            NW_EVENT_SCAN_DONE
#define WIFI_EVENT_STA_CONNECTED        NW_EVENT_STA_CONNECTED
#define WIFI_EVENT_STA_DISCONNECTED     NW_EVENT_STA_DISCONNECTED
#define WIFI_EVENT_AP_START             NW_EVENT_AP_START
#define WIFI_EVENT_AP_STOP              NW_EVENT_AP_STOP
#define WIFI_EVENT_AP_STACONNECTED      NW_EVENT_AP_STACONNECTED
#define WIFI_EVENT_AP_STADISCONNECTED   NW_EVENT_AP_STADISCONNECTED
#define WIFI_EVENT_AP_WRONG_PASSWORD    NW_EVENT_AP_WRONG_PASSWORD
typedef nw_eventStaConnected_t wifi_event_sta_connected_t;
typedef nw_eventStaDisconnected_t wifi_event_sta_disconnected_t;
typedef nw_eventApStaConnected_t wifi_event_ap_staconnected_t;
typedef nw_eventApStaDisconnected_t wifi_event_ap_stadisconnected_t;
typedef nw_eventApWrongPassword_t wifi_event_ap_wrong_password_t;
#define WIFI_REASON_UNSPECIFIED         NW_REASON_UNSPECIFIED
#define WIFI_REASON_AUTH_LEAVE          NW_REASON_AUTH_LEAVE
#define WIFI_REASON_ASSOC_LEAVE         NW_REASON_ASSOC_LEAVE
#define WIFI_REASON_BEACON_TIMEOUT      NW_REASON_BEACON_TIMEOUT
#define WIFI_REASON_NO_AP_FOUND         NW_REASON_NO_AP_FOUND
#define WIFI_REASON_AUTH_FAIL           NW_REASON_AUTH_FAIL
#define WIFI_REASON_ASSOC_FAIL          NW_REASON_ASSOC_FAIL
#define WIFI_REASON_HANDSHAKE_TIMEOUT   NW_REASON_HANDSHAKE_TIMEOUT
#define WIFI_REASON_CONNECTION_FAIL     NW_REASON_CONNECTION_FAIL
#define WIFI_PS_NONE                    NW_PS_NONE
#define WIFI_PS_MIN_MODEM               NW_PS_MIN_MODEM
#define WIFI_PS_MAX_MODEM               NW_PS_MAX_MODEM

#endif  /* backend */

#endif  /* NW_TYPES_INCLUDED */
