/**
 * @file nw06_ap.c
 * nw06: the soft AP. A scan first (the environment, and the radio's station side still
 * works), then nw_apStartNet() with the defaults (nornSpot, WPA2-PSK; an open AP when the
 * image was built with NW_SOFTAP_WPA2=0) at 192.168.4.1/24. Every five seconds a line
 * with the stations (MAC, RSSI), the frames seen and the ARP table; every DHCP discover a
 * station sends is reported with its MAC (UDP port 67, no server yet). After NW06_SECS
 * the AP is stopped, the station comes back, and the result is printed: PASS when the AP
 * came up, stayed up, and stopped cleanly. Who joined is for the reader of the log.
 */

#include <string.h>
#include "rtos.h"
#include "uart.h"
#include "nw.h"
#include "nw_internal.h"
#include "nn_net.h"
#include "nn_ip.h"
#include "nn_arp.h"
#include "nn_udp.h"
#include "nn_cfg.h"

#ifndef NW06_SECS
# define NW06_SECS          75
#endif

#define TASK_TEST       1

static uint8_t _stackTest[6144] __attribute__((aligned(16)));
static nn_udp_t _dhcpSock;
static uint8_t _failures = 0;
static volatile uint32_t _discovers = 0;
static wifi_ap_record_t _records[8];

static void expect(const char *what, bool ok)
{
    if(!ok)
    {
        ++ _failures;
        nw_puts("CHECK FAILED: ");
        nw_puts(what);
        nw_puts("\r\n");
    }
}

static void say(const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    nw_vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    strcat(line, "\r\n");
    nw_puts(line);
}

static void onEvent(int32_t id, const void *data, void *arg)
{
    (void)data; (void)arg;
    switch(id)
    {
    case WIFI_EVENT_AP_START:           say("nw06: event AP_START"); break;
    case WIFI_EVENT_AP_STOP:            say("nw06: event AP_STOP"); break;
    case WIFI_EVENT_AP_STACONNECTED:    say("nw06: event AP_STACONNECTED"); break;
    case WIFI_EVENT_AP_STADISCONNECTED: say("nw06: event AP_STADISCONNECTED"); break;
    case WIFI_EVENT_STA_STOP:           say("nw06: event STA_STOP"); break;
    case WIFI_EVENT_STA_START:          say("nw06: event STA_START"); break;
    default: break;
    }
}

/* In the net task: a datagram on port 67 is a DHCP message from a station without an
   address yet; its MAC is chaddr at offset 28. */
static void onDhcp(nn_udp_t *pSock, void *arg)
{
    static uint8_t msg[320];
    nn_ip4_t from;
    uint16_t port;
    int32_t n;
    (void)arg;
    n = nn_udpRecvFrom(pSock, msg, sizeof(msg), &from, &port, 0);
    if(n >= 240)
    {
        char s[16];
        ++ _discovers;
        say("nw06: DHCP %s from %02x:%02x:%02x:%02x:%02x:%02x (ip %s:%u, %ld bytes)",
            msg[0] == 1 ? "request/discover" : "reply", msg[28], msg[29], msg[30], msg[31], msg[32], msg[33],
            nn_ip4ToStr(s, from), (unsigned)port, (long)n);
    }
}

static void sayStations(void)
{
    static wifi_sta_list_t list;
    nw_apStats_t st;
    uint8_t i;
    nw_apGetStats(&st);
    say("nw06: %u station(s), %lu joins %lu leaves; rx %lu (dropped %lu) tx %lu (errors %lu) frames; %lu dhcp; heap free %lu",
        st.stations, (unsigned long)st.joins, (unsigned long)st.leaves, (unsigned long)st.rxFrames, (unsigned long)st.rxDropped,
        (unsigned long)st.txFrames, (unsigned long)st.txErrors, (unsigned long)_discovers, (unsigned long)nw_heapFree());
    if(st.stations > 0  &&  nw_apStationList(&list) == ESP_OK)
    {
        int k;
        for(k = 0; k < list.num; ++k)
            say("nw06:   %02x:%02x:%02x:%02x:%02x:%02x rssi %d", list.sta[k].mac[0], list.sta[k].mac[1], list.sta[k].mac[2],
                list.sta[k].mac[3], list.sta[k].mac[4], list.sta[k].mac[5], (int)list.sta[k].rssi);
    }
    for(i = 0; i < NN_CFG_ARP_ENTRIES; ++i)
    {
        nn_arpInfo_t info;
        char s[16];
        if(nn_arpEntry(i, &info)  &&  info.resolved)
            say("nw06:   arp %s at %02x:%02x:%02x:%02x:%02x:%02x on %s", nn_ip4ToStr(s, info.ip),
                info.mac[0], info.mac[1], info.mac[2], info.mac[3], info.mac[4], info.mac[5], info.devName);
    }
}

static void testTask(void *arg)
{
    uint16_t n = 8;
    uint32_t heapBefore;
    unsigned t;
    (void)arg;

    nw_onEvent(onEvent, NULL);
    expect("nw_start", nw_start() == ESP_OK);
    if(nw_scan(_records, &n, 6000) == ESP_OK)
    {
        uint16_t i;
        say("nw06: %u network(s) in range before the AP starts:", (unsigned)n);
        for(i = 0; i < n; ++i)
            say("nw06:   ch %2u rssi %4d auth %u", _records[i].primary, (int)_records[i].rssi, (unsigned)_records[i].authmode);
    }
    else
        say("nw06: scan failed (not a check)");

    heapBefore = nw_heapFree();
    expect("nw_apStartNet", nw_apStartNet(NULL, nn_ip4(192, 168, 4, 1), nn_ip4(255, 255, 255, 0)) == ESP_OK);
    expect("ap up", nw_apIsUp());
    say("nw06: heap free %lu before the AP, %lu after (%ld bytes taken)", (unsigned long)heapBefore, (unsigned long)nw_heapFree(),
        (long)heapBefore - (long)nw_heapFree());
    say("nw06: join '%s' (%s) and ping 192.168.4.1; %u seconds", nw_apSsid(), nw_apIsOpen() ? "open" : "psk nornSpot", NW06_SECS);

    expect("udp open", nn_udpOpen(&_dhcpSock) == NN_OK);
    expect("udp bind 67", nn_udpBind(&_dhcpSock, nn_ipAny(), 67) == NN_OK);
    nn_udpOnReadable(&_dhcpSock, onDhcp, NULL);

    for(t = 0; t < NW06_SECS; t += 5)
    {
        rtos_delay(RTOS_MS(5000));
        sayStations();
        expect("ap stays up", nw_apIsUp());
    }
    nn_udpClose(&_dhcpSock);
    expect("nw_apStop", nw_apStop() == ESP_OK);
    expect("ap down", !nw_apIsUp());
    rtos_delay(RTOS_MS(500));
    say("nw06: heap free %lu after the stop", (unsigned long)nw_heapFree());
    nw_puts(_failures == 0 ? "RESULT nw06 PASS\r\n" : "RESULT nw06 FAIL\r\n");
    uart_flush();
    for(;;)
        rtos_delay(RTOS_MS(1000));
}

int main(void)
{
    uart_init(115200);
    rtos_init();
    nn_init();
    nw_init();
    rtos_createTask(TASK_TEST, testTask, NULL, _stackTest, sizeof(_stackTest));
    rtos_start();
    return 0;
}
