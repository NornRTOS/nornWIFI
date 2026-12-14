/* Copy to nw_secrets.h (which git ignores) and fill in the network nw02 should join.
   An empty password means an open network. */
#define NW_SECRET_SSID      "MyNetwork"
#define NW_SECRET_PASSWORD  "password"
/* Optional: a host on that network for the TCP checks, "address:port". nw02 and nw04 want
   an HTTP server there (python3 -m http.server in a directory with a tcp_echo.py of a few
   hundred bytes); nw05 uses the address with nornNET's tools/tcp_sink.py on port 17010.
   Without it those checks are skipped. */
/* #define NW_SECRET_HOST   "192.0.2.10:18081" */
