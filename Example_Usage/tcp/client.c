#include "netc.h"
#include <stdio.h>

int main(void)
{
    int client = netc_connect("localhost", 8080);
    if (client < 0) {
        fputs("Failed to connect to the TCP server\n", stderr);
        return 1;
    }

    const char message[] = "Hello, TCP!\n";
    int remaining = sizeof message - 1;
    if (netc_write(client, message, remaining) < 0) {
        fputs("Failed to send message\n", stderr);
        netc_close(client);
        return 1;
    }

    char buffer[sizeof message - 1];
    while (remaining > 0) {
        int count = netc_read(client, buffer, remaining);
        if (count <= 0) {
            fputs("Connection ended before the full echo arrived\n", stderr);
            netc_close(client);
            return 1;
        }

        fwrite(buffer, 1, (size_t)count, stdout);
        remaining -= count;
    }

    netc_close(client);
    return 0;
}
