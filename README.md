# NetC

A small networking library for C and C++. [netc.c](netc.c) implements blocking
IPv4 TCP. [netc_http.c](netc_http.c) provides an optional HTTP server for a
fixed text response or a configured text file. The HTTP client and WebSocket
examples use proposed APIs.

Start the TCP server before running the TCP client. Build each TCP example with netc.c and add -lws2_32 on Windows when using GCC.

| Protocol | Server | Client | Address |
| --- | --- | --- | --- |
| TCP | [tcp.c](Example_Usage/tcp/tcp.c) | [client.c](Example_Usage/tcp/client.c) | `localhost:8080` |
| WebSocket | [server.cpp](Example_Usage/websocket/server.cpp) | [websocket.cpp](Example_Usage/websocket/websocket.cpp) | `ws://localhost:9000/socket` |
| HTTP | [server.c](Example_Usage/http/server.c) | [http.c](Example_Usage/http/http.c) | `http://localhost:8000/` |

## TCP

The server accepts one client at a time and echoes each chunk of bytes.
The client sends one string and reads until it has received the same number
of bytes. The server closes the connection on EOF or an I/O error.

## WebSocket

The server accepts upgrades on `/socket` and echoes one text message per
connection. The client sends a message, prints the reply, and closes.
Receive delivers one complete
message at a time, and a zero-byte message is valid. Peer close, an undersized
buffer, and other errors have distinct results. An oversized message remains
pending so the caller can retry with a larger buffer.

## HTTP server

The optional server uses libmicrohttpd and serves `GET /` and `HEAD /`
on IPv4 loopback. It reuses one copy of the response and supports HTTP
keep-alive. The example caps concurrent connections at 512, libmicrohttpd's
memory pool at 8 KiB per connection, and inactivity at five seconds. The
pool also holds parsed headers, so requests with large headers may be rejected.
Requests with bodies are rejected.

Build with a maintained libmicrohttpd development package. The HTTP example
was tested with libmicrohttpd 1.0.11.

```sh
cc -O2 -std=c11 -pthread -I. netc_http.c Example_Usage/http/server.c \
  $(pkg-config --cflags --libs libmicrohttpd) -o netc-http
./netc-http
```

In another terminal, run `curl http://127.0.0.1:8000/`. To measure local
HTTP keep-alive throughput, run
`wrk -t4 -c64 -d30s --latency http://127.0.0.1:8000/`.
The example defaults to one HTTP worker. Pass a worker count, such as
`./netc-http 2`, to test parallel processing on your hardware.

The second argument sets the libmicrohttpd memory pool per connection, in
KiB. Run `./netc-http 2 4` for two workers with 4 KiB pools. With 384 open
connections on Linux under WSL, this used about 3.67 MiB of server RSS,
down from about 5.16 MiB with the default 8 KiB pools. Both were tested
with a 2 KiB request header. The 4 KiB pool gives the parser less room for
large cookies and headers forwarded by a proxy.

`netc_http_start` copies the response once and retains the 16 KiB default
connection pool. Use `netc_http_start_with_options` to set the worker count,
stack size, connection limit, pool size, and inactivity timeout. The example
borrows its static response buffer and reserves a 512 KiB stack per HTTP worker
on Linux. When borrowing, keep the buffer valid and immutable until
`netc_http_stop` returns.

### Serve a file

```sh
./netc-http 1 8 ./payload.txt
curl http://127.0.0.1:8000/
```

`netc_http_start_file` opens one regular file at startup and serves it at
`/`. The file must stay immutable while the server runs. Keep the file path
in local configuration. HTTP requests cannot select a file. Where supported,
libmicrohttpd sends the file from its descriptor with `sendfile`. Windows
maps the file read-only, with pages loaded as needed. The connection pool,
request handling, and routes are shared with the in-memory server.

### Cache repeat downloads

Supply a revision to let clients revalidate their cached response. Use a
different revision whenever the bytes change. Revisions can contain letters,
digits, dots, underscores, and hyphens.

```sh
./netc-http 1 8 ./payload.txt release-1
curl -i -H 'If-None-Match: "release-1"' http://127.0.0.1:8000/
```

A matching request receives `304 Not Modified` with the validator and
cache policy and no body. To let a private cache reuse a fresh copy without
contacting NetC for up to five minutes, add `300` after the revision. Choose
a lifetime that fits how quickly clients need to see updates. Library
callers can set `cache_revision` and `cache_max_age_seconds` in
`netc_http_options` for either a memory-backed or file-backed response.

### Serve precompressed text

```sh
gzip -n -k ./payload.txt
./netc-http 1 8 ./payload.txt release-1 300 --gzip ./payload.txt.gz
curl --compressed http://127.0.0.1:8000/
```

Generate the gzip file from the original and keep both files immutable
while NetC runs. NetC serves the compressed bytes to clients that prefer
gzip and can still serve the original. Compression runs when you generate
the file. The responses vary on `Accept-Encoding` and use separate ETags,
so each encoding revalidates independently. Change the revision whenever
either file's bytes change. Library callers can set `gzip_path` in
`netc_http_options` when calling `netc_http_start_file`.

### Local measurements

Linux under WSL with libmicrohttpd 1.0.11, a 13-byte response, and 64
keep-alive connections for 15 seconds. CPU time includes server user and
system time. RSS was sampled separately with 384 open connections.

| Build | Requests/s | p99 | CPU per request | RSS at 384 connections |
| --- | ---: | ---: | ---: | ---: |
| Previous server | 28,255 | 4.29 ms | 35.38 µs | 8.12 MiB |
| Tuned, one worker | 30,319 | 3.43 ms | 32.95 µs | 5.16 MiB |
| Tuned, two workers | 93,336 | 5.53 ms | 17.69 µs | 5.11 MiB |

At a fixed rate of 10,000 requests per second with the 8 KiB pool, one worker
averaged 41% of one logical CPU core and two workers averaged 45%. Both
completed all requests in two six-second runs per configuration with
64 keep-alive connections and the same 13-byte response. The table above
measures each configuration at saturation.

In a separate loopback test, one worker served the same 32 MiB text payload
over eight keep-alive connections for five seconds, twice per mode. The
file-backed response averaged about 3.0 GiB/s and 7.8 ms of server CPU per
completed response, versus 2.3 GiB/s and 13.6 ms from the heap buffer.
Process RSS after a warm-up download was about 1.9 MiB and 33.8 MiB,
respectively. The file-backed measurement excludes the OS page cache.

Serving the same synthetic text records with gzip reduced the response body
from 9.32 MiB to 0.96 MiB. With one worker, eight keep-alive connections, and
two five-second loopback runs per encoding, throughput averaged 340
requests/sec for the original file and 2,584 requests/sec for gzip. Server
CPU per completed response averaged 2.87 ms and 0.38 ms, respectively.
The load generator measured transfer. A separate client check decompressed
the response and compared it byte for byte with the original.

For a public deployment, publish the loopback endpoint through a maintained
TLS reverse proxy. Configure a total header deadline, connection and request
limits, and upstream timeouts at the proxy. The server's inactivity timeout
resets when data arrives. Measure through the proxy with your response sizes,
connection churn, and target latency before setting a capacity limit.

## Contributing

Pull requests are welcome. For major changes, please open an issue first to
discuss the change.

## License

[MIT](https://choosealicense.com/licenses/mit/)

