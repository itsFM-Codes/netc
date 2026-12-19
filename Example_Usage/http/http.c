#include "netc.h"
#include <stdio.h>

int main(void)
{
    int status;
    int response = netc_http_get("http://localhost:8000/", &status);
    if (response < 0) {
        fputs("HTTP GET failed\n", stderr);
        return 1;
    }

    fprintf(stderr, "HTTP status %d\n", status);
    char buffer[1024];
    int count;
    while ((count = netc_read(response, buffer, sizeof buffer)) > 0)
        fwrite(buffer, 1, (size_t)count, stdout);

    netc_close(response);
    if (count < 0) {
        fputs("Failed to read the response body\n", stderr);
        return 1;
    }

    return status >= 200 && status < 300 ? 0 : 1;
}
