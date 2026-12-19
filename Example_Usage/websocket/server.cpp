#include "netc.h"
#include <stdio.h>

int main()
{
    int server = netc_ws_listen(9000, "/socket");
    if (server < 0) {
        fputs("Failed to listen on port 9000\n", stderr);
        return 1;
    }

    puts("Listening on port 9000");
    for (;;) {
        int ws = netc_ws_accept(server);
        if (ws < 0)
            break;

        // This echo example expects one text message per connection.
        char buffer[256];
        int count = netc_ws_receive(ws, buffer, sizeof buffer);
        if (count >= 0) {
            if (netc_ws_send(ws, buffer, count) < 0)
                fputs("Failed to send echo\n", stderr);
        } else if (count != NETC_WS_CLOSED) {
            fputs("Failed to receive message\n", stderr);
        }

        netc_ws_close(ws);
    }

    fputs("WebSocket accept failed\n", stderr);
    netc_close(server);
    return 1;
}
