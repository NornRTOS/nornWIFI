/**
 * @file nw_ap.c
 * The soft AP (NW_CFG_SOFTAP, `NW_SOFTAP=1` in app.mk): the radio as an access point for
 * the configuration portal, nothing else. One mode at a time: nw_apStart() stops the
 * station and starts the AP, nw_apStop() the reverse. With nornNET (NW_CFG_NORNNET) the AP
 * is a second network device, NW_CFG_SOFTAP_DEV_NAME, with its own receive and transmit
 * on WIFI_IF_AP; nw_netdev.c (the station) is not touched. WPA2-PSK is the default and
 * needs the supplicant's hostapd part (NW_CFG_SOFTAP_WPA2, nornwif.mk); an empty password
 * gives an open AP. Without NW_CFG_SOFTAP the file is empty.
 */

#include "nw_config.h"
#if NW_CFG_SOFTAP

#include <string.h>
#include "rtos.h"
#include "nw.h"
#include "nw_internal.h"
#include "esp_wifi.h"
#include "esp_private/wifi.h"
#if NW_CFG_NORNNET
#include "nn_netdev.h"
#include "nn_net.h"
#include "nn_buf.h"
#include "nn_eth.h"
#include "nn_cfg.h"
#include "nn_ip.h"
#endif

#define TAG     "ap"

static rtos_sem_t _apSem = RTOS_SEM_INIT_BINARY(0);
static volatile bool _up = false;
static volatile uint8_t _stations = 0;
static uint32_t _joins, _leaves, _wrongPasswords;
static uint8_t _mac[6];
static char _ssid[33];
static uint8_t _channel;
static bool _open;


/*
 * The nornNET device of the AP
 */

#if NW_CFG_NORNNET

static nn_netdev_t _dev;
static nn_iface_t _iface;
static bool _devRegistered, _ifaceAdded;
static uint32_t _rxFrames, _rxDropped, _txFrames, _txErrors;

static esp_err_t receive(void *buffer, uint16_t len, void *eb)
{
    nn_buf_t *pB = nn_bufAlloc(NN_CFG_RX_OFFSET);
    if(pB == NULL  ||  len > nn_bufTailroom(pB)  ||  len < NN_ETH_HDR_LEN)
    {
        if(pB != NULL)
            nn_bufFree(pB);
        ++ _rxDropped;
    }
    else
    {
        memcpy(nn_bufPut(pB, len), buffer, len);
        ++ _rxFrames;
        nn_net_rx(&_dev, pB);
    }
    esp_wifi_internal_free_rx_buffer(eb);
    return ESP_OK;
}

static nn_err_t transmit(nn_netdev_t *pDev, nn_buf_t *pB)
{
    (void)pDev;
    if(!(_dev.flags & NN_DEVF_LINK))
        return NN_ERR_DOWN;
    if(esp_wifi_internal_tx(WIFI_IF_AP, pB->pData, pB->len) != ESP_OK)
    {
        ++ _txErrors;
        return NN_ERR_IO;
    }
    ++ _txFrames;
    nn_bufFree(pB);
    return NN_OK;
}

static const nn_netdevOps_t _ops = { NULL, NULL, transmit };

static void devRegister(void)
{
    if(_devRegistered)
    {
        memcpy(_dev.hwaddr, _mac, NN_ETH_ALEN);
        return;
    }
    memset(&_dev, 0, sizeof(_dev));
    _dev.name = NW_CFG_SOFTAP_DEV_NAME;
    _dev.type = NN_DEV_ETHERNET;
    _dev.flags = NN_DEVF_BROADCAST;
    _dev.hwlen = NN_ETH_ALEN;
    memcpy(_dev.hwaddr, _mac, NN_ETH_ALEN);
    _dev.mtu = NN_ETH_MTU;
    _dev.pOps = &_ops;
    if(nn_netdevRegister(&_dev) != NN_OK)
        NW_LOGE(TAG, "nn_netdevRegister failed");
    else
        _devRegistered = true;
}

/* In the service task, above the stack lock's ceiling: only the posted link change. */
static void devLink(bool up)
{
    if(up)
        esp_wifi_internal_reg_rxcb(WIFI_IF_AP, receive);
    else
        esp_wifi_internal_reg_rxcb(WIFI_IF_AP, NULL);
    nn_netdevLinkChanged(&_dev, up);
}

struct nn_netdev *nw_apNetdev(void)
{
    return &_dev;
}

const nn_iface_t *nw_apIface(void)
{
    return _ifaceAdded ? &_iface : NULL;
}

#endif  /* NW_CFG_NORNNET */


/*
 * Events, in the service task (from nw_wifi_event)
 */

void nw_ap_event(int32_t id, const void *data)
{
    switch(id)
    {
    case WIFI_EVENT_AP_START:
        _up = true;
#if NW_CFG_NORNNET
        devLink(true);
#endif
        rtos_semGive(&_apSem);
        break;
    case WIFI_EVENT_AP_STOP:
        _up = false;
        _stations = 0;
#if NW_CFG_NORNNET
        devLink(false);
#endif
        break;
    case WIFI_EVENT_AP_STACONNECTED:
    {
        const wifi_event_ap_staconnected_t *pE = data;
        ++ _stations;
        ++ _joins;
        if(pE != NULL)
            NW_LOGI(TAG, "station %02x:%02x:%02x:%02x:%02x:%02x joined, aid %u, %u on",
                    pE->mac[0], pE->mac[1], pE->mac[2], pE->mac[3], pE->mac[4], pE->mac[5], pE->aid, _stations);
        break;
    }
    case WIFI_EVENT_AP_STADISCONNECTED:
    {
        const wifi_event_ap_stadisconnected_t *pE = data;
        if(_stations > 0)
            -- _stations;
        ++ _leaves;
        if(pE != NULL)
            NW_LOGI(TAG, "station %02x:%02x:%02x:%02x:%02x:%02x left, reason %u, %u on",
                    pE->mac[0], pE->mac[1], pE->mac[2], pE->mac[3], pE->mac[4], pE->mac[5], (unsigned)pE->reason, _stations);
        break;
    }
    case WIFI_EVENT_AP_WRONG_PASSWORD:
    {
        const wifi_event_ap_wrong_password_t *pE = data;
        ++ _wrongPasswords;
        if(pE != NULL)
            NW_LOGW(TAG, "wrong password from %02x:%02x:%02x:%02x:%02x:%02x",
                    pE->mac[0], pE->mac[1], pE->mac[2], pE->mac[3], pE->mac[4], pE->mac[5]);
        break;
    }
    default:
        break;
    }
}


/*
 * API
 */

static esp_err_t startInner(const nw_apConfig_t *pCfg)
{
    wifi_config_t cfg;
    esp_err_t err;
    const char *ssid = pCfg != NULL  &&  pCfg->ssid != NULL ? pCfg->ssid : NW_CFG_SOFTAP_SSID;
    const char *pw = pCfg != NULL  &&  pCfg->password != NULL ? pCfg->password : NW_CFG_SOFTAP_PSK;
    const size_t ssidLen = strlen(ssid), pwLen = strlen(pw);

    if(_up)
        return ESP_ERR_INVALID_STATE;
    if(ssidLen == 0  ||  ssidLen > 32  ||  (pwLen != 0  &&  (pwLen < 8  ||  pwLen > 63)))
        return ESP_ERR_INVALID_ARG;
#if !NW_CFG_SOFTAP_WPA2
    if(pwLen != 0)
        return ESP_ERR_NOT_SUPPORTED;               /* the hostapd part is not in this image */
#endif
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.ap.ssid, ssid, ssidLen);
    cfg.ap.ssid_len = (uint8_t)ssidLen;
    memcpy(cfg.ap.password, pw, pwLen);
    cfg.ap.channel = pCfg != NULL  &&  pCfg->channel != 0 ? pCfg->channel : NW_CFG_SOFTAP_CHANNEL;
    cfg.ap.authmode = pwLen != 0 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    cfg.ap.ssid_hidden = pCfg != NULL  &&  pCfg->hidden ? 1 : 0;
    cfg.ap.max_connection = pCfg != NULL  &&  pCfg->maxStations != 0 ? pCfg->maxStations : NW_CFG_SOFTAP_MAX_STA;
    cfg.ap.beacon_interval = 100;
    cfg.ap.csa_count = 3;
    cfg.ap.dtim_period = 1;
    if(pwLen != 0)
    {
        cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        cfg.ap.pmf_cfg.capable = NW_CFG_PMF != 0;
        cfg.ap.pmf_cfg.required = false;
    }

    /* One mode at a time: the station leaves (its policy stops reconnecting) and stops. */
    (void)nw_disconnect();
    (void)esp_wifi_stop();
    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if(err != ESP_OK)
    {
        NW_LOGE(TAG, "esp_wifi_set_mode: 0x%x", err);
        return err;
    }
    err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
    if(err != ESP_OK)
    {
        NW_LOGE(TAG, "esp_wifi_set_config: 0x%x", err);
        return err;
    }
    err = esp_wifi_set_bandwidth(WIFI_IF_AP, NW_CFG_BANDWIDTH);
    if(err != ESP_OK)
        NW_LOGW(TAG, "esp_wifi_set_bandwidth: 0x%x", err);
    if(NW_CFG_PROTOCOL != 0)
    {
        err = esp_wifi_set_protocol(WIFI_IF_AP, NW_CFG_PROTOCOL);
        if(err != ESP_OK)
            NW_LOGW(TAG, "esp_wifi_set_protocol: 0x%x", err);
    }
    if(esp_wifi_get_mac(WIFI_IF_AP, _mac) != ESP_OK)
        nw_readMac(_mac, 1);
    memcpy(_ssid, ssid, ssidLen);
    _ssid[ssidLen] = '\0';
    _channel = cfg.ap.channel;
    _open = pwLen == 0;
#if NW_CFG_NORNNET
    devRegister();
#endif
    (void)rtos_semTake(&_apSem, RTOS_NO_WAIT);
    err = esp_wifi_start();
    if(err != ESP_OK)
    {
        NW_LOGE(TAG, "esp_wifi_start: 0x%x", err);
        return err;
    }
    if(!rtos_semTake(&_apSem, RTOS_MS(5000)))
    {
        NW_LOGE(TAG, "no AP_START event");
        return ESP_ERR_TIMEOUT;
    }
    NW_LOGI(TAG, "soft AP '%s' on channel %u, %s, %02x:%02x:%02x:%02x:%02x:%02x, %lu bytes of heap free",
            _ssid, _channel, _open ? "open" : "wpa2", _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5],
            (unsigned long)nw_heapFree());
    return ESP_OK;
}

esp_err_t nw_apStart(const nw_apConfig_t *pCfg)
{
    const uint8_t aff = nw_core0Enter();
    const esp_err_t err = startInner(pCfg);
    nw_core0Leave(aff);
    return err;
}

static esp_err_t stopInner(void)
{
    esp_err_t err;
    if(!_up)
        return ESP_ERR_INVALID_STATE;
    err = esp_wifi_stop();                          /* AP_STOP: link down, stations gone */
    if(err != ESP_OK)
        NW_LOGW(TAG, "esp_wifi_stop: 0x%x", err);
    _up = false;
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if(err == ESP_OK)
        err = esp_wifi_start();                     /* the station is back as after nw_start */
    if(err != ESP_OK)
        NW_LOGE(TAG, "back to station mode: 0x%x", err);
    else
        NW_LOGI(TAG, "soft AP stopped, station mode");
    return err;
}

esp_err_t nw_apStop(void)
{
    const uint8_t aff = nw_core0Enter();
    const esp_err_t err = stopInner();
    nw_core0Leave(aff);
    return err;
}

bool nw_apIsUp(void)
{
    return _up;
}

uint8_t nw_apStations(void)
{
    return _stations;
}

const uint8_t *nw_apMac(void)
{
    return _mac;
}

const char *nw_apSsid(void)
{
    return _ssid;
}

uint8_t nw_apChannel(void)
{
    return _channel;
}

bool nw_apIsOpen(void)
{
    return _open;
}

esp_err_t nw_apStationList(wifi_sta_list_t *pList)
{
    uint8_t aff;
    esp_err_t err;
    if(!_up)
    {
        memset(pList, 0, sizeof(*pList));
        return ESP_ERR_INVALID_STATE;
    }
    aff = nw_core0Enter();
    err = esp_wifi_ap_get_sta_list(pList);
    nw_core0Leave(aff);
    return err;
}

void nw_apGetStats(nw_apStats_t *pStats)
{
    memset(pStats, 0, sizeof(*pStats));
    pStats->stations = _stations;
    pStats->joins = _joins;
    pStats->leaves = _leaves;
    pStats->wrongPasswords = _wrongPasswords;
#if NW_CFG_NORNNET
    pStats->rxFrames = _rxFrames;
    pStats->rxDropped = _rxDropped;
    pStats->txFrames = _txFrames;
    pStats->txErrors = _txErrors;
#endif
}

#if NW_CFG_NORNNET
esp_err_t nw_apStartNet(const nw_apConfig_t *pCfg, nn_ip4_t addr, nn_ip4_t mask)
{
    const esp_err_t err = nw_apStart(pCfg);
    if(err != ESP_OK)
        return err;
    if(_ifaceAdded)
        nn_ifaceSetAddr(&_iface, addr, mask, nn_ipAny());
    else if(nn_ifaceAdd(&_dev, &_iface, addr, mask, nn_ipAny()) != NN_OK)
        return ESP_FAIL;
    _ifaceAdded = true;
    return ESP_OK;
}
#endif

#else
typedef int nw_ap_unused_t;         /* without NW_CFG_SOFTAP the file is empty; ISO C wants a declaration */
#endif  /* NW_CFG_SOFTAP */
