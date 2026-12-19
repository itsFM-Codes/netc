#ifndef NETC_H
#define NETC_H

#ifdef __cplusplus
extern "C" {
#endif

/* TCP supports blocking IPv4 sockets on Windows and POSIX.
 * Calls must be serialized within a process. Close each handle exactly once.
 * Open calls and accept return a nonnegative handle or a negative error.
 */
int netc_listen(int port);
int netc_accept(int server);
int netc_connect(const char *host, int port);

/* Read from a TCP client or HTTP body. Returns bytes, 0 at EOF, or a negative error. */
int netc_read(int handle, void *buffer, int size);
/* Write all bytes to a TCP connection. Returns 0 on success or a negative error. */
int netc_write(int client, const void *data, int size);
void netc_close(int handle);

/* Proposed WebSocket API. */
int netc_ws_open(const char *url);
/* Accept performs the WebSocket upgrade for the configured path. */
int netc_ws_listen(int port, const char *path);
int netc_ws_accept(int server);

/* Send one text message. Returns 0 on success or a negative error. */
int netc_ws_send(int ws, const char *data, int size);

enum {
    NETC_WS_CLOSED = -1,
    NETC_WS_BUFFER_TOO_SMALL = -2,
    NETC_WS_ERROR = -3
};

/* Returns the size of one complete message, which may be zero, or a status above.
 * If the buffer is too small, the message remains pending for a retry.
 */
int netc_ws_receive(int ws, void *buffer, int size);
void netc_ws_close(int ws);

/* Proposed HTTP client and request-handle API.
 * Send a GET, store the HTTP status, and return a handle to the response body.
 * HTTP error statuses still return a body handle if the response is valid.
 */
int netc_http_get(const char *url, int *status);

/* Read one HTTP request and return a handle for sending its response.
 * NetC handles request parsing and HTTP framing. Close the handle after replying.
 */
int netc_http_accept(int server);
/* Send a complete HTTP response. Returns 0 on success or a negative error. */
int netc_http_respond(int request, int status, const char *content_type,
                      const void *body, int size);

/* Optional HTTP server in netc_http.c. Serves a copy of body at GET/HEAD / on
 * IPv4 loopback. Returns NULL on failure. Stop once from the owning thread.
 */
struct netc_http_server;
struct netc_http_server *netc_http_start(int port, const void *body, int size);

/* Zero selects the default for each limit. */
struct netc_http_options {
    unsigned int workers;              /* Default: 1. */
    unsigned int connection_limit;     /* Default: 512. */
    unsigned int connection_pool_bytes; /* Default: 16 KiB. */
    unsigned int idle_timeout_seconds; /* Default: 5. */
    unsigned int worker_stack_bytes;   /* Default: platform stack size. */
    /* With a nonzero value, body must remain valid and immutable until stop returns. */
    int borrow_body;
    /* Optional revision using letters, digits, dots, underscores or hyphens.
     * Change it whenever the response bytes change.
     */
    const char *cache_revision;
    /* Private cache lifetime. Zero with a revision requires revalidation. */
    unsigned int cache_max_age_seconds;
    /* For netc_http_start_file, an optional gzip copy of the original file. */
    const char *gzip_path;
};

struct netc_http_server *netc_http_start_with_options(
    int port, const void *body, int size, const struct netc_http_options *options);

/* Serve one local regular file at GET/HEAD / as plain text.
 * Files are opened at startup and must stay immutable until stop returns.
 * The path comes from the caller. HTTP requests cannot select files.
 */
struct netc_http_server *netc_http_start_file(
    int port, const char *path, const struct netc_http_options *options);
void netc_http_stop(struct netc_http_server *server);

#ifdef __cplusplus
}
#endif

#endif
