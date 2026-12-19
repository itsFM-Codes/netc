#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "netc.h"

#include <stdio.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET netc_socket;
#define NETC_INVALID_SOCKET INVALID_SOCKET
#else
#include <errno.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int netc_socket;
#define NETC_INVALID_SOCKET (-1)
#endif

enum { NETC_HANDLE_LIMIT = 256 };
enum handle_kind { HANDLE_FREE, HANDLE_LISTENER, HANDLE_CONNECTION };

static struct {
    netc_socket socket;
    enum handle_kind kind;
} handles[NETC_HANDLE_LIMIT];

static int start_sockets(void)
{
#ifdef _WIN32
    static int started;
    if (!started) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
            return -1;
        started = 1;
    }
#endif
    return 0;
}

static void close_socket(netc_socket socket)
{
#ifdef _WIN32
    closesocket(socket);
#else
    close(socket);
#endif
}

static int interrupted(void)
{
#ifdef _WIN32
    return WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}

static int register_socket(netc_socket socket, enum handle_kind kind)
{
    if (kind == HANDLE_CONNECTION) {
#ifdef SO_NOSIGPIPE
        int enabled = 1;
        if (setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &enabled,
                       sizeof enabled) != 0) {
            close_socket(socket);
            return -1;
        }
#endif
    }

    for (int handle = 0; handle < NETC_HANDLE_LIMIT; ++handle) {
        if (handles[handle].kind == HANDLE_FREE) {
            handles[handle].socket = socket;
            handles[handle].kind = kind;
            return handle;
        }
    }

    close_socket(socket);
    return -1;
}

static int valid_handle(int handle)
{
    return handle >= 0 && handle < NETC_HANDLE_LIMIT &&
           handles[handle].kind != HANDLE_FREE;
}

static int open_socket(const char *host, int port, enum handle_kind kind)
{
    if (port < 1 || port > 65535 || start_sockets() < 0)
        return -1;

    char service[6];
    snprintf(service, sizeof service, "%d", port);

    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = kind == HANDLE_LISTENER ? AI_PASSIVE : 0;

    struct addrinfo *addresses;
    if (getaddrinfo(host, service, &hints, &addresses) != 0)
        return -1;

    int handle = -1;
    for (struct addrinfo *address = addresses; address; address = address->ai_next) {
        netc_socket candidate = socket(address->ai_family, address->ai_socktype,
                                       address->ai_protocol);
        if (candidate == NETC_INVALID_SOCKET)
            continue;

        int result;
        if (kind == HANDLE_LISTENER) {
#ifdef _WIN32
            int enabled = 1;
            result = setsockopt(candidate, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                                (const char *)&enabled, sizeof enabled);
#else
            int enabled = 1;
            result = setsockopt(candidate, SOL_SOCKET, SO_REUSEADDR,
                                &enabled, sizeof enabled);
#endif
            if (result == 0)
                result = bind(candidate, address->ai_addr, address->ai_addrlen);
            if (result == 0)
                result = listen(candidate, SOMAXCONN);
        } else {
            result = connect(candidate, address->ai_addr, address->ai_addrlen);
        }

        if (result == 0) {
            handle = register_socket(candidate, kind);
            break;
        }

        close_socket(candidate);
    }

    freeaddrinfo(addresses);
    return handle;
}

int netc_listen(int port)
{
    return open_socket(NULL, port, HANDLE_LISTENER);
}

int netc_connect(const char *host, int port)
{
    if (!host || !*host)
        return -1;

    return open_socket(host, port, HANDLE_CONNECTION);
}

int netc_accept(int server)
{
    if (!valid_handle(server) || handles[server].kind != HANDLE_LISTENER)
        return -1;

    netc_socket client;
    do {
        client = accept(handles[server].socket, NULL, NULL);
    } while (client == NETC_INVALID_SOCKET && interrupted());

    if (client == NETC_INVALID_SOCKET)
        return -1;

    return register_socket(client, HANDLE_CONNECTION);
}

int netc_read(int handle, void *buffer, int size)
{
    if (!valid_handle(handle) || handles[handle].kind != HANDLE_CONNECTION ||
        !buffer || size <= 0)
        return -1;

    int count;
    do {
        count = (int)recv(handles[handle].socket, (char *)buffer, size, 0);
    } while (count < 0 && interrupted());

    return count;
}

int netc_write(int client, const void *data, int size)
{
    if (!valid_handle(client) || handles[client].kind != HANDLE_CONNECTION ||
        size < 0 || (!data && size > 0))
        return -1;

    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif

    const char *bytes = data;
    while (size > 0) {
        int count = (int)send(handles[client].socket, bytes, size, flags);
        if (count < 0 && interrupted())
            continue;
        if (count <= 0)
            return -1;

        bytes += count;
        size -= count;
    }

    return 0;
}

void netc_close(int handle)
{
    if (!valid_handle(handle))
        return;

    close_socket(handles[handle].socket);
    handles[handle].kind = HANDLE_FREE;
}
