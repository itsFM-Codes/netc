#include "netc.h"
#include <stdio.h>

int main()
{
    int ws = netc_ws_open("ws://localhost:9000/socket");
    if (ws < 0) {
        fputs("Failed to connect to the WebSocket echo server\n", stderr);
        return 1;
    }

    const char message[] = "Hello, WebSocket!";
    if (netc_ws_send(ws, message, sizeof message - 1) < 0) {
        fputs("Failed to send message\n", stderr);
        netc_ws_close(ws);
        return 1;
    }

    char buffer[256];
    int count = netc_ws_receive(ws, buffer, sizeof buffer);
    netc_ws_close(ws);

    if (count == NETC_WS_CLOSED)
        fputs("Peer closed before sending an echo\n", stderr);
    else if (count == NETC_WS_BUFFER_TOO_SMALL)
        fputs("Echo exceeds the receive buffer\n", stderr);
    else if (count < 0)
        fputs("Failed to receive echo\n", stderr);
    else {
        fwrite(buffer, 1, (size_t)count, stdout);
        putchar('\n');
        return 0;
    }

    return 1;
}
