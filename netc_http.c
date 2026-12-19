#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "netc.h"
#include <microhttpd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct netc_http_server {
    struct MHD_Daemon *daemon;
    struct MHD_Response *ok;
    struct MHD_Response *not_found;
    struct MHD_Response *method_not_allowed;
    struct MHD_Response *not_modified;
    struct MHD_Response *precondition_failed;
    char *etag;
    size_t etag_size;
};

static int set_cache_headers(struct netc_http_server *server,
                             const struct netc_http_options *options)
{
    char cache_control[48] = "private, no-cache";
    if (options->cache_max_age_seconds) {
        int written = snprintf(cache_control, sizeof cache_control, "private, max-age=%u",
                               options->cache_max_age_seconds);
        if (written < 0 || (size_t)written >= sizeof cache_control)
            return 0;
    }
    if (MHD_add_response_header(server->ok, MHD_HTTP_HEADER_CACHE_CONTROL,
                                cache_control) != MHD_YES)
        return 0;

    const char *revision = options->cache_revision;
    if (!revision)
        return 1;

    size_t length = strspn(revision, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                     "0123456789._-");
    if (!length || revision[length] || length > SIZE_MAX - 3)
        return 0;
    server->etag = malloc(length + 3);
    if (!server->etag)
        return 0;
    server->etag[0] = '"';
    memcpy(server->etag + 1, revision, length);
    server->etag[length + 1] = '"';
    server->etag[length + 2] = '\0';
    server->etag_size = length + 2;

    server->not_modified = MHD_create_response_from_buffer_static(0, "");
    server->precondition_failed = MHD_create_response_from_buffer_static(0, "");
    return server->not_modified && server->precondition_failed &&
           MHD_set_response_options(server->not_modified, MHD_RF_HEAD_ONLY_RESPONSE,
                                    MHD_RO_END) == MHD_YES &&
           MHD_add_response_header(server->ok, MHD_HTTP_HEADER_ETAG, server->etag) == MHD_YES &&
           MHD_add_response_header(server->not_modified, MHD_HTTP_HEADER_ETAG,
                                   server->etag) == MHD_YES &&
           MHD_add_response_header(server->not_modified, MHD_HTTP_HEADER_CACHE_CONTROL,
                                   cache_control) == MHD_YES;
}

struct etag_condition {
    int seen;
    int invalid;
    int wildcard;
    int matched;
};

struct conditional_request {
    const struct netc_http_server *server;
    struct etag_condition if_match;
    struct etag_condition if_none_match;
};

static int header_is(const char *name, size_t size, const char *lowercase)
{
    if (size != strlen(lowercase))
        return 0;
    for (size_t i = 0; i < size; ++i) {
        char ch = name[i];
        if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch + ('a' - 'A'));
        if (ch != lowercase[i])
            return 0;
    }
    return 1;
}

static const char *skip_whitespace(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t'))
        ++p;
    return p;
}

static int read_etags(struct etag_condition *condition,
                      const struct netc_http_server *server, const char *value,
                      size_t size, int weak_comparison)
{
    const char *end = value + size;
    const char *p = skip_whitespace(value, end);
    if (condition->wildcard)
        return 0;
    if (p < end && *p == '*') {
        if (condition->seen || skip_whitespace(p + 1, end) != end)
            return 0;
        condition->wildcard = condition->matched = 1;
        return 1;
    }

    while (p < end) {
        if (*p == ',') {
            p = skip_whitespace(p + 1, end);
            continue;
        }
        int weak = end - p >= 2 && p[0] == 'W' && p[1] == '/';
        if (weak)
            p += 2;
        if (p == end || *p != '"')
            return 0;

        const char *tag = p++;
        while (p < end && *p != '"') {
            unsigned char ch = (unsigned char)*p++;
            if (ch <= ' ' || ch == 0x7f)
                return 0;
        }
        if (p == end)
            return 0;
        ++p;
        if ((!weak || weak_comparison) && (size_t)(p - tag) == server->etag_size &&
            memcmp(tag, server->etag, server->etag_size) == 0)
            condition->matched = 1;

        p = skip_whitespace(p, end);
        if (p < end && *p != ',')
            return 0;
    }
    return 1;
}

static enum MHD_Result check_condition(void *context, enum MHD_ValueKind kind,
                                        const char *name, size_t name_size,
                                        const char *value, size_t value_size)
{
    (void)kind;
    struct conditional_request *request = context;
    int weak_comparison = header_is(name, name_size, "if-none-match");
    struct etag_condition *condition = &request->if_none_match;
    if (!weak_comparison) {
        if (!header_is(name, name_size, "if-match"))
            return MHD_YES;
        condition = &request->if_match;
    }

    if (!condition->invalid &&
        (!value || !read_etags(condition, request->server, value, value_size, weak_comparison)))
        condition->invalid = 1;
    condition->seen = 1;
    return MHD_YES;
}

static struct MHD_Response *with_text_headers(struct MHD_Response *response)
{
    if (!response)
        return NULL;

    if (MHD_add_response_header(response, MHD_HTTP_HEADER_CONTENT_TYPE,
                                "text/plain; charset=utf-8") != MHD_YES ||
        MHD_add_response_header(response, "X-Content-Type-Options",
                                "nosniff") != MHD_YES) {
        MHD_destroy_response(response);
        return NULL;
    }

    return response;
}

static struct MHD_Response *make_response(const void *body, size_t size,
                                          enum MHD_ResponseMemoryMode memory)
{
    return with_text_headers(
        MHD_create_response_from_buffer(size, (void *)body, memory));
}

#ifdef _WIN32
static void release_file_view(void *view)
{
    UnmapViewOfFile(view);
}

static struct MHD_Response *make_file_response(const char *path)
{
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;

    LARGE_INTEGER size;
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileSizeEx(file, &size) ||
        size.QuadPart < 0 || (uint64_t)size.QuadPart > SIZE_MAX) {
        CloseHandle(file);
        return NULL;
    }
    if (size.QuadPart == 0) {
        CloseHandle(file);
        return make_response("", 0, MHD_RESPMEM_PERSISTENT);
    }

    HANDLE mapping = CreateFileMappingA(file, NULL, PAGE_READONLY, 0, 0, NULL);
    CloseHandle(file);
    if (!mapping)
        return NULL;

    void *view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, (SIZE_T)size.QuadPart);
    CloseHandle(mapping);
    if (!view)
        return NULL;

    struct MHD_Response *response = MHD_create_response_from_buffer_with_free_callback_cls(
        (size_t)size.QuadPart, view, release_file_view, view);
    if (!response)
        release_file_view(view);
    return with_text_headers(response);
}
#else
static struct MHD_Response *make_file_response(const char *path)
{
    /* Open without blocking on a FIFO before checking the descriptor's type. */
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return NULL;

    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        fcntl(fd, F_SETFL, 0) != 0) {
        close(fd);
        return NULL;
    }

    struct MHD_Response *response = MHD_create_response_from_fd64((uint64_t)info.st_size, fd);
    if (!response)
        close(fd);
    return with_text_headers(response);
}
#endif

static enum MHD_Result serve(void *context, struct MHD_Connection *connection,
                             const char *url, const char *method,
                             const char *version, const char *upload_data,
                             size_t *upload_size, void **request_context)
{
    struct netc_http_server *server = context;
    (void)version;
    (void)upload_data;

    if (*upload_size != 0)
        return MHD_NO;

    if (!*request_context) {
        const char *length;
        size_t length_size;
        if (MHD_lookup_connection_value_n(
                connection, MHD_HEADER_KIND, MHD_HTTP_HEADER_CONTENT_LENGTH,
                sizeof MHD_HTTP_HEADER_CONTENT_LENGTH - 1, &length, &length_size) == MHD_YES &&
            (length_size != 1 || *length != '0'))
            return MHD_NO;
        const char *encoding;
        if (MHD_lookup_connection_value_n(
                connection, MHD_HEADER_KIND, MHD_HTTP_HEADER_TRANSFER_ENCODING,
                sizeof MHD_HTTP_HEADER_TRANSFER_ENCODING - 1, &encoding, NULL) == MHD_YES)
            return MHD_NO;

        /* Let MHD finish the request so the connection can stay open. */
        *request_context = server;
        return MHD_YES;
    }

    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0)
        return MHD_queue_response(connection, MHD_HTTP_METHOD_NOT_ALLOWED,
                                  server->method_not_allowed);

    if (strcmp(url, "/") != 0)
        return MHD_queue_response(connection, MHD_HTTP_NOT_FOUND, server->not_found);

    if (server->etag) {
        struct conditional_request request = { .server = server };
        MHD_get_connection_values_n(connection, MHD_HEADER_KIND, check_condition, &request);
        if (request.if_match.seen && (request.if_match.invalid || !request.if_match.matched))
            return MHD_queue_response(connection, MHD_HTTP_PRECONDITION_FAILED,
                                      server->precondition_failed);
        if (request.if_none_match.matched && !request.if_none_match.invalid)
            return MHD_queue_response(connection, MHD_HTTP_NOT_MODIFIED, server->not_modified);
    }
    return MHD_queue_response(connection, MHD_HTTP_OK, server->ok);
}

static struct netc_http_server *start_http(
    int port, const void *body, int size, const char *path,
    const struct netc_http_options *options)
{
    if (port < 1 || port > 65535)
        return NULL;

    const struct netc_http_options defaults = {0};
    if (!options)
        options = &defaults;

    unsigned int limit = options->connection_limit ? options->connection_limit : 512u;
    size_t pool = options->connection_pool_bytes ? options->connection_pool_bytes : 16u * 1024u;
    unsigned int timeout = options->idle_timeout_seconds ? options->idle_timeout_seconds : 5u;
    if (options->workers > limit || pool < 1024u)
        return NULL;

    struct netc_http_server *server = calloc(1, sizeof *server);
    if (!server)
        return NULL;

    enum MHD_ResponseMemoryMode memory =
        options->borrow_body ? MHD_RESPMEM_PERSISTENT : MHD_RESPMEM_MUST_COPY;
    server->ok = path ? make_file_response(path)
                      : make_response(size ? body : "", (size_t)size, memory);
    server->not_found = make_response("Not found\n", sizeof "Not found\n" - 1,
                                      MHD_RESPMEM_PERSISTENT);
    server->method_not_allowed = make_response("Method not allowed\n",
                                               sizeof "Method not allowed\n" - 1,
                                               MHD_RESPMEM_PERSISTENT);
    if (!server->ok || !server->not_found || !server->method_not_allowed ||
        ((options->cache_revision || options->cache_max_age_seconds) &&
         !set_cache_headers(server, options)) ||
        MHD_add_response_header(server->method_not_allowed, MHD_HTTP_HEADER_ALLOW,
                                "GET, HEAD") != MHD_YES) {
        netc_http_stop(server);
        return NULL;
    }

    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((unsigned short)port);

    server->daemon = MHD_start_daemon(
        MHD_USE_AUTO_INTERNAL_THREAD, (unsigned short)port, NULL, NULL,
        serve, server,
        MHD_OPTION_SOCK_ADDR, (struct sockaddr *)&address,
        MHD_OPTION_CONNECTION_LIMIT, limit,
        MHD_OPTION_CONNECTION_MEMORY_LIMIT, pool,
        MHD_OPTION_CONNECTION_TIMEOUT, timeout,
        MHD_OPTION_THREAD_POOL_SIZE, options->workers > 1 ? options->workers : 0u,
        MHD_OPTION_THREAD_STACK_SIZE, (size_t)options->worker_stack_bytes,
        MHD_OPTION_STRICT_FOR_CLIENT, 1,
        MHD_OPTION_END);
    if (!server->daemon) {
        netc_http_stop(server);
        return NULL;
    }

    return server;
}

struct netc_http_server *netc_http_start(int port, const void *body, int size)
{
    return netc_http_start_with_options(port, body, size, NULL);
}

struct netc_http_server *netc_http_start_with_options(
    int port, const void *body, int size, const struct netc_http_options *options)
{
    if (size < 0 || (!body && size > 0))
        return NULL;
    return start_http(port, body, size, NULL, options);
}

struct netc_http_server *netc_http_start_file(
    int port, const char *path, const struct netc_http_options *options)
{
    if (!path || !*path)
        return NULL;
    return start_http(port, NULL, 0, path, options);
}

void netc_http_stop(struct netc_http_server *server)
{
    if (!server)
        return;

    if (server->daemon)
        MHD_stop_daemon(server->daemon);
    if (server->ok)
        MHD_destroy_response(server->ok);
    if (server->not_found)
        MHD_destroy_response(server->not_found);
    if (server->method_not_allowed)
        MHD_destroy_response(server->method_not_allowed);
    if (server->not_modified)
        MHD_destroy_response(server->not_modified);
    if (server->precondition_failed)
        MHD_destroy_response(server->precondition_failed);
    free(server->etag);
    free(server);
}
