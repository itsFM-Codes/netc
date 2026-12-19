#include "netc.h"
#include <stdio.h>

int main(void)
{
    int server = netc_listen(8080);
    if (server < 0) {
        fputs("Failed to listen on port 8080\n", stderr);
        return 1;
    }

    puts("Listening on port 8080");
    for (;;) {
        int client = netc_accept(server);
        if (client < 0)
            break;

        char buffer[256];
        int count;
        while ((count = netc_read(client, buffer, sizeof buffer)) > 0) {
            if (netc_write(client, buffer, count) < 0) {
                fputs("Client write failed\n", stderr);
                break;
            }
        }

        if (count < 0)
            fputs("Client read failed\n", stderr);

        netc_close(client);
    }

    fputs("Accept failed\n", stderr);
    netc_close(server);
    return 1;
}
