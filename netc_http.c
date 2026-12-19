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

struct representation {
    struct MHD_Response *ok;
    struct MHD_Response *not_modified;
    char *etag;
    size_t etag_size;
};

struct netc_http_server {
    struct MHD_Daemon *daemon;
    struct representation identity;
    struct representation gzip;
    struct MHD_Response *not_found;
    struct MHD_Response *method_not_allowed;
    struct MHD_Response *precondition_failed;
    struct MHD_Response *not_acceptable;
};

static int set_cache_headers(struct representation *representation,
                             const struct netc_http_options *options, const char *suffix)
{
    char cache_control[48] = "private, no-cache";
    if (options->cache_max_age_seconds) {
        int written = snprintf(cache_control, sizeof cache_control, "private, max-age=%u",
                               options->cache_max_age_seconds);
        if (written < 0 || (size_t)written >= sizeof cache_control)
            return 0;
    }
    if (MHD_add_response_header(representation->ok, MHD_HTTP_HEADER_CACHE_CONTROL,
                                cache_control) != MHD_YES)
        return 0;

    const char *revision = options->cache_revision;
    if (!revision)
        return 1;

    size_t length = strspn(revision, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                     "0123456789._-");
    size_t suffix_size = strlen(suffix);
    if (!length || revision[length] || length > SIZE_MAX - 3 - suffix_size)
        return 0;
    representation->etag = malloc(length + suffix_size + 3);
    if (!representation->etag)
        return 0;
    representation->etag[0] = '"';
    memcpy(representation->etag + 1, revision, length);
    memcpy(representation->etag + 1 + length, suffix, suffix_size);
    representation->etag_size = length + suffix_size + 2;
    representation->etag[representation->etag_size - 1] = '"';
    representation->etag[representation->etag_size] = '\0';

    representation->not_modified = MHD_create_response_from_buffer_static(0, "");
    return representation->not_modified &&
           MHD_set_response_options(representation->not_modified, MHD_RF_HEAD_ONLY_RESPONSE,
                                    MHD_RO_END) == MHD_YES &&
           MHD_add_response_header(representation->ok, MHD_HTTP_HEADER_ETAG,
                                   representation->etag) == MHD_YES &&
           MHD_add_response_header(representation->not_modified, MHD_HTTP_HEADER_ETAG,
                                   representation->etag) == MHD_YES &&
           MHD_add_response_header(representation->not_modified, MHD_HTTP_HEADER_CACHE_CONTROL,
                                   cache_control) == MHD_YES;
}

struct etag_condition {
    int seen;
    int invalid;
    int wildcard;
    int matched;
};

struct conditional_request {
    const struct representation *representation;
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

struct encoding_quality {
    int identity;
    int gzip;
    int wildcard;
};

/* Use integer thousandths for the HTTP quality weight. */
static int read_quality(const char *p, const char *end)
{
    p = skip_whitespace(p, end);
    if (p == end)
        return 1000;
    if (*p++ != ';')
        return -1;
    p = skip_whitespace(p, end);
    if (end - p < 3 || (p[0] != 'q' && p[0] != 'Q') || p[1] != '=' ||
        (p[2] != '0' && p[2] != '1'))
        return -1;

    int weight = (p[2] - '0') * 1000;
    p += 3;
    if (p < end && *p == '.') {
        ++p;
        int decimal = 100;
        while (p < end && *p >= '0' && *p <= '9') {
            if (!decimal)
                return -1;
            weight += (*p++ - '0') * decimal;
            decimal /= 10;
        }
    }
    return weight <= 1000 && skip_whitespace(p, end) == end ? weight : -1;
}

static enum MHD_Result check_accept_encoding(void *context, enum MHD_ValueKind kind,
                                              const char *name, size_t name_size,
                                              const char *value, size_t value_size)
{
    (void)kind;
    if (!value || !header_is(name, name_size, "accept-encoding"))
        return MHD_YES;

    struct encoding_quality *quality = context;
    const char *end = value + value_size;
    for (const char *field = value; field < end;) {
        const char *separator = memchr(field, ',', (size_t)(end - field));
        const char *limit = separator ? separator : end;
        const char *coding = skip_whitespace(field, limit);
        const char *p = coding;
        while (p < limit && *p != ';' && *p != ' ' && *p != '\t')
            ++p;

        size_t size = (size_t)(p - coding);
        int *preferred = NULL;
        if (header_is(coding, size, "gzip") || header_is(coding, size, "x-gzip"))
            preferred = &quality->gzip;
        else if (header_is(coding, size, "identity"))
            preferred = &quality->identity;
        else if (size == 1 && *coding == '*')
            preferred = &quality->wildcard;

        if (preferred) {
            int weight = read_quality(p, limit);
            if (weight < 0)
                weight = 0;
            if (*preferred < 0 || weight < *preferred)
                *preferred = weight;
        }
        field = separator ? separator + 1 : end;
    }
    return MHD_YES;
}

static const struct representation *select_representation(
    const struct netc_http_server *server, struct MHD_Connection *connection)
{
    struct encoding_quality quality = { .identity = -1, .gzip = -1, .wildcard = -1 };
    MHD_get_connection_values_n(connection, MHD_HEADER_KIND, check_accept_encoding, &quality);
    int gzip = quality.gzip >= 0 ? quality.gzip : quality.wildcard;
    int identity = quality.identity >= 0 ? quality.identity : (quality.wildcard == 0 ? 0 : 1000);
    if (gzip > 0 && gzip >= identity)
        return &server->gzip;
    return identity > 0 ? &server->identity : NULL;
}

static int read_etags(struct etag_condition *condition,
                      const struct representation *representation, const char *value,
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
        if ((!weak || weak_comparison) && (size_t)(p - tag) == representation->etag_size &&
            memcmp(tag, representation->etag, representation->etag_size) == 0)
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
        (!value || !read_etags(condition, request->representation, value, value_size,
                              weak_comparison)))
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

static const unsigned char gzip_signature[] = {0x1f, 0x8b, 0x08};

#ifdef _WIN32
static void release_file_view(void *view)
{
    UnmapViewOfFile(view);
}

static struct MHD_Response *make_file_response(const char *path, int gzip)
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
    if (gzip) {
        unsigned char header[sizeof gzip_signature];
        DWORD bytes_read;
        if (size.QuadPart < 18 || !ReadFile(file, header, sizeof header, &bytes_read, NULL) ||
            bytes_read != sizeof header || memcmp(header, gzip_signature, sizeof header)) {
            CloseHandle(file);
            return NULL;
        }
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
static struct MHD_Response *make_file_response(const char *path, int gzip)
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
    if (gzip) {
        unsigned char header[sizeof gzip_signature];
        if (info.st_size < 18 || pread(fd, header, sizeof header, 0) != sizeof header ||
            memcmp(header, gzip_signature, sizeof header)) {
            close(fd);
            return NULL;
        }
    }

    struct MHD_Response *response = MHD_create_response_from_fd64((uint64_t)info.st_size, fd);
    if (!response)
        close(fd);
    return with_text_headers(response);
}
#endif

static int vary_encoding(struct MHD_Response *response)
{
    return MHD_add_response_header(response, MHD_HTTP_HEADER_VARY,
                                   MHD_HTTP_HEADER_ACCEPT_ENCODING) == MHD_YES;
}

static int configure_representations(struct netc_http_server *server,
                                     const struct netc_http_options *options)
{
    if (options->cache_revision) {
        server->precondition_failed = MHD_create_response_from_buffer_static(0, "");
        if (!server->precondition_failed)
            return 0;
    }
    int cache_enabled = options->cache_revision || options->cache_max_age_seconds;
    if (cache_enabled && !set_cache_headers(&server->identity, options, ""))
        return 0;
    if (!options->gzip_path)
        return 1;

    server->gzip.ok = make_file_response(options->gzip_path, 1);
    server->not_acceptable = MHD_create_response_from_buffer_static(0, "");
    return server->gzip.ok && server->not_acceptable &&
           MHD_add_response_header(server->gzip.ok, MHD_HTTP_HEADER_CONTENT_ENCODING,
                                   "gzip") == MHD_YES &&
           (!cache_enabled || set_cache_headers(&server->gzip, options, "+gzip")) &&
           vary_encoding(server->identity.ok) && vary_encoding(server->gzip.ok) &&
           vary_encoding(server->not_acceptable) &&
           (!server->precondition_failed || vary_encoding(server->precondition_failed)) &&
           (!server->identity.not_modified ||
            (vary_encoding(server->identity.not_modified) &&
             vary_encoding(server->gzip.not_modified)));
}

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

    const struct representation *representation = server->gzip.ok
        ? select_representation(server, connection)
        : &server->identity;
    if (!representation)
        return MHD_queue_response(connection, MHD_HTTP_NOT_ACCEPTABLE, server->not_acceptable);

    if (representation->etag) {
        struct conditional_request request = { .representation = representation };
        MHD_get_connection_values_n(connection, MHD_HEADER_KIND, check_condition, &request);
        if (request.if_match.seen && (request.if_match.invalid || !request.if_match.matched))
            return MHD_queue_response(connection, MHD_HTTP_PRECONDITION_FAILED,
                                      server->precondition_failed);
        if (request.if_none_match.matched && !request.if_none_match.invalid)
            return MHD_queue_response(connection, MHD_HTTP_NOT_MODIFIED,
                                      representation->not_modified);
    }
    return MHD_queue_response(connection, MHD_HTTP_OK, representation->ok);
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
    if (options->workers > limit || pool < 1024u || (options->gzip_path && !path))
        return NULL;

    struct netc_http_server *server = calloc(1, sizeof *server);
    if (!server)
        return NULL;

    enum MHD_ResponseMemoryMode memory =
        options->borrow_body ? MHD_RESPMEM_PERSISTENT : MHD_RESPMEM_MUST_COPY;
    server->identity.ok = path ? make_file_response(path, 0)
                               : make_response(size ? body : "", (size_t)size, memory);
    server->not_found = make_response("Not found\n", sizeof "Not found\n" - 1,
                                      MHD_RESPMEM_PERSISTENT);
    server->method_not_allowed = make_response("Method not allowed\n",
                                               sizeof "Method not allowed\n" - 1,
                                               MHD_RESPMEM_PERSISTENT);
    if (!server->identity.ok || !server->not_found || !server->method_not_allowed ||
        !configure_representations(server, options) ||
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

static void destroy_representation(struct representation *representation)
{
    if (representation->ok)
        MHD_destroy_response(representation->ok);
    if (representation->not_modified)
        MHD_destroy_response(representation->not_modified);
    free(representation->etag);
}

void netc_http_stop(struct netc_http_server *server)
{
    if (!server)
        return;

    if (server->daemon)
        MHD_stop_daemon(server->daemon);
    destroy_representation(&server->identity);
    destroy_representation(&server->gzip);
    if (server->not_found)
        MHD_destroy_response(server->not_found);
    if (server->method_not_allowed)
        MHD_destroy_response(server->method_not_allowed);
    if (server->precondition_failed)
        MHD_destroy_response(server->precondition_failed);
    if (server->not_acceptable)
        MHD_destroy_response(server->not_acceptable);
    free(server);
}
