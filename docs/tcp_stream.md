> **Component documentation.** Files to take: `streams.hpp`, `streams/tcp_stream.hpp`, `streams/tls.hpp`, `streams/proxy.hpp`. Dependencies: Boost.Asio, OpenSSL;
> on macOS the Security and CoreFoundation frameworks, on Windows crypt32 (CMake target `ashprenger::streams` links all of them). Namespace: `ashprenger::streams`. Index: [system.md](system.md).


# TCP/TLS stream (`streams::tcp_stream`)

An asynchronous client stream over Boost.Asio with TLS. Created with
`tcp_stream::create(executor, host, port, tls_mode mode = implicit_tls, tls_options options = {})` (a `shared_ptr`),
where `executor` is an `asio::any_io_executor`: the type of the executor is not a part of the stream, so an
`io_context`, a `thread_pool` or a strand of the caller all work, and `create(io_context&, ...)` is a shorthand for
`create(io.get_executor(), ...)`. The stream makes its own strand on top of it.

| `tls_mode` | Meaning |
|---|---|
| `plain` | No encryption ever (`async_upgrade_tls` is refused). |
| `implicit_tls` | TLS from the first byte (IMAP 993, SMTP 465). |
| `starttls` | Plain at first, `async_upgrade_tls()` switches TLS on (IMAP 143, SMTP 587). |

| Member | Meaning |
|---|---|
| `async_connect(cb)` | Resolve, connect (Happy Eyeballs: IPv6/IPv4 addresses take turns, the next starts after 250 ms) and, for `implicit_tls`, handshake. `cb(error_code, endpoint)`; `asio::error::timed_out` after the connect timeout. An open stream is closed first; the handlers of the old connection change nothing of the new one. |
| `async_connect(host, port, cb)` | The same to another server: the new host is also the name of the certificate (unless `expected_host` is set) and what `remote_endpoint()` reports. |
| `async_adopt(socket, endpoint, cb)` | A connection that is already open (SOCKS5, HTTP CONNECT, a domain socket, a test): TLS is started for `implicit_tls`, everything else is as after `async_connect`. The socket must be bound to `get_executor()`. |
| `set_connect_timeout(d)` | Default 30 s; also the limit of the STARTTLS handshake. |
| `set_max_line(n)` | The longest line of `async_read_until`, default 16 MiB. A longer one ends the connection with `asio::error::message_size`. |
| `set_max_buffer_size(n)` | The limit of the read buffer: default 256 MiB, and the largest size `async_read_exactly` and `async_read_some` accept (a size that came from the network is not a reason to allocate `n` bytes). `async_read_until` and `async_read_to_eof` give up with `message_size` when the peer sends more than that before the data is taken. |
| `async_upgrade_tls(cb)` | STARTTLS. Fails with `operation_not_supported` (not `starttls` mode), `not_connected`, `already_open` or `invalid_argument` (the read buffer is not empty). |
| `async_write(shared_ptr<const string>, cb)` | Writes the whole text; the stream keeps it alive. |
| `async_write(const_buffer, cb, owner)` | The same without a copy: the bytes are written where they are and `owner` keeps them alive until the callback. |
| `async_read_until(delim, cb)` | Reads up to and including `delim`; `cb` gets that size. A line longer than `set_max_line()` ends the connection with `asio::error::message_size`. The end of the stream before the delimiter is `asio::error::eof`: what has come stays in the buffer, and `available()` is the only count that says how much. |
| `async_read_exactly(n, cb)` | Makes the buffer hold at least `n` bytes (`cb` gets `n`); completes at once if it does. `message_size` for `n > set_max_buffer_size()`: nothing is read and allocated, and the connection stays open. |
| `async_read_to_eof(cb)` | Reads until the peer closes; the data stays in the buffer, `cb` gets its size. |
| `async_read_some(n, cb)` | Up to `n` bytes (64 KiB if 0, reduced to `set_max_buffer_size()` if that is smaller) as they come, straight from the socket: nothing is added to the read buffer, so an attachment of 50 MB is not held in memory. `cb(error_code, string_view)`; the next read is started by the user when it is ready for more, which is the backpressure. `message_size` for `n > set_max_buffer_size()`: nothing is read and allocated, and the connection stays open. |
| `available()`, `take(n)`, `take_exactly(n)`, `consume(n)` | The read buffer: its size, the first `n` bytes taken out, the same but nothing at all if fewer than `n` are there, the first `n` bytes dropped. |
| `disconnect()` | Closes; TLS sends close_notify in the background (at most 2 s). After any read/write error the stream is closed before the callback is called. |
| `async_disconnect(cb)` | The same, and `cb` is called once the socket is closed (at once when there is nothing to close), also for a stream that is not connected. |
| `connected()`, `tls_active()`, `mode()` | State. |
| `get_executor()` | The strand of the stream: the callbacks run on it; the user may post its own handlers there. |
| `local_endpoint()`, `remote_endpoint()` | The addresses of the two sides (`std::optional<tcp::endpoint>`, empty without a connection; the remote one is the address that has won the race). |
| `tls_version()`, `cipher()`, `peer_certificate()` | The current TLS connection. |
| `last_tls_failure()` | Why the last handshake has refused the certificate: `{error, reason, certificate}`. |
| `channel_binding_server_end_point()`, `channel_binding_exporter()` | Channel bindings for SASL `-PLUS` mechanisms (RFC 5929, RFC 9266). |

A `stream_truncated` (the server closes without close_notify) is reported as `eof`, except by `async_read_exactly`.

Every read and write of a stream that is not connected is answered at once with `asio::error::not_connected`, so nothing ever waits for a connection that is not there. `async_upgrade_tls` of such a stream answers the same after the mode check: `operation_not_supported` comes first, because a mode without STARTTLS can never be upgraded.

### Tests

`tests/tcp_stream_test.cpp` runs on the loopback only: no network, no external server and no certificate file to download
— the tests make their own CA and their own certificates with OpenSSL and write them to a temporary folder that is
removed with the test. Each test has its own `io_context` and a watchdog of 10 s, so a test that hangs fails instead of
hanging the run. CTest runs it as `streams_local` (`ctest -R streams_local`); the program returns 0 when everything has passed.

What is covered: a line longer than `set_max_line`, EOF in the middle of `async_read_exactly` and before the delimiter of
`async_read_until`, the limit of the read buffer and of `async_read_exactly`, `take`/`consume`/`take_exactly`, two reads at
once, the writing of a `const_buffer` that the stream keeps alive, `async_read_some` chunks, `async_disconnect` while
connecting and when there is no connection, the refusals of `async_upgrade_tls` (no STARTTLS in the mode, no connection,
a read buffer that is not empty), a handshake against a server that is not TLS at all, the operations that are refused on
a stream that is not connected, `async_connect` to another host (a name with both families, one of them without a server),
`async_adopt` (`test_adopt`), and a stream that is created on an `asio::thread_pool` (the callbacks then run on the pool,
not on the caller's thread).

The TLS side of the same file, with a `tls_server` that completes the handshake and then says nothing:

| Test | What it shows |
|---|---|
| `test_tls_verified` | A certificate of the CA of the test for `localhost` is accepted through `ca_file` + `expected_host`: `tls_active()`, `tls_version()`, `cipher()`, the subject, the issuer and the fingerprints of `peer_certificate()`, `revoked == false`, no `last_tls_failure()`, and 32 bytes of `channel_binding_server_end_point()`. |
| `test_tls_name_mismatch` | A good certificate for another name is `tls_errc::certificate_name_mismatch`; nothing is connected, `peer_certificate()` is empty, `last_tls_failure()` keeps the reason and the certificate that has failed. |
| `test_tls_self_signed` | A certificate signed by itself is `tls_errc::certificate_self_signed`, and the fingerprint of it is in the failure. |
| `test_tls_untrusted` | `on_untrusted` is asked once, its `true` accepts the certificate, and the fingerprint it has shown is accepted by `trusted_sha256` on the next connection without anybody being asked again. |
| `test_tls_pin_and_revocation` | `pinned_spki_sha256` refuses a key that is not the pinned one even with `verify = false`; a serial in `crl_file` with `check_revocation` ends the connection with `certificate_invalid` and `certificate_info::revoked`; `check_revocation` without a `crl_file` is `asio::error::invalid_argument`. |
| `test_tls_cdp_revoked`, `test_tls_cdp_allowed`, `test_tls_cdp_local_file_refused` | S7: the CRL named by the CRL Distribution Points (`file://`, with `allow_local_urls = true`) is fetched during the handshake, added to the store and the chain is checked again: a revoked serial ends with `certificate_invalid` and `revoked`, another serial connects; without `allow_local_urls` a `file://` CDP is refused. |
| `test_tls_ocsp_request`, `test_tls_ocsp_stapled`, `test_tls_ocsp_missing` | S7: `check_ocsp` sends a signed OCSP request to the AIA responder (a local HTTP server on its own thread) and accepts a good response; a stapled OCSP response from the server is accepted without any request; without a staple, an AIA URI or a responder the check fails with `certificate_invalid`, not revoked. |
| `test_proxy_http_connect`, `test_proxy_socks5` | S8: HTTP CONNECT with Basic authorization and SOCKS5 with user name/password open a tunnel, the bytes after the handshake are the first bytes of the adopted stream. |

### TLS settings (`tls_options`)

| Field | Default | Meaning |
|---|---|---|
| `verify` | `true` | Check the certificate and the name of the server. `false` accepts anything: only for development and tests. |
| `use_system_store` | `true` | Roots of the system: macOS keychain, Windows "ROOT" store, OpenSSL folders, `SSL_CERT_FILE`/`SSL_CERT_DIR`. Loaded once per program. |
| `ca_file`, `ca_path` | | More trusted roots. |
| `crl_file` | | Lists of revoked certificates (PEM or DER, several in one file): the certificate of the server must not be named by one of them. A check that cannot be done (no CRL of the issuer) is not a check that has passed: the handshake fails. `certificate_info::revoked` says which case it was. |
| `check_revocation` | `false` | Asks for the check by the lists of `crl_file`; without the file `async_connect` ends with `asio::error::invalid_argument`. |
| `check_crl_distribution_points` | `false` | S7: fetch the CRLs named by the certificate's CRL Distribution Points (`http://`, or `file://` with `allow_local_urls`) during the handshake, cache them and check the chain again. Requires `verify`. |
| `allow_local_urls` | `false` | Allow `file://` URIs in the CRL Distribution Points and AIA OCSP of the server certificate. Off by default: a network certificate must not make the client read local files. `file://` in `ocsp_responder` is always allowed. |
| `check_ocsp` | `false` | S7: check by OCSP; a stapled response is preferred, then a request to `ocsp_responder` or the AIA OCSP URI. Requires `verify` and fails closed when no response can be obtained. |
| `ocsp_stapling` | `true` | Ask the server for a stapled OCSP response (`status_request` extension). |
| `ocsp_responder` | | Overrides the AIA OCSP URI, e.g. `http://ocsp.example.com`. |
| `revocation_timeout` | `2000 ms` | Limit of one OCSP HTTP request and of the whole CRL-DP fetch of one certificate during the handshake. |
| `expected_host` | host | The name the certificate must have (e.g. when connecting by IP address). No SNI is sent for an IP address. |
| `min_version` | TLS 1.2 | SSLv2/3, TLS 1.0/1.1 and compression are always off. |
| `ciphers`, `ciphersuites` | OpenSSL default | TLS 1.2 and TLS 1.3 lists. |
| `client_cert`, `client_key`, `client_key_password` | | Mutual TLS. |
| `trusted_sha256` | | Fingerprints (`certificate_info::sha256`) accepted even if the check fails ("remember this certificate"). |
| `pinned_spki_sha256` | | If not empty, a certificate of the chain must have one of these keys. |
| `on_untrusted(info, reason)` | | Asked when the check fails; `true` accepts for this connection. Must not block. |

Revocation details (S7): `crl_file` is parsed once and cached until its size or modification time changes; downloaded
CRLs are cached by URL for an hour; `clear_crl_cache()` drops both caches. A CRL-DP or OCSP URI that is `https://` or
`file://` (unless `allow_local_urls` is set for the certificate URIs) is not fetched by the built-in helper (use
`http://`, a pre-fetched CRL or a stapled response). File and HTTP reads are capped at 16 MiB. The fetch runs
synchronously inside the handshake, bounded by `revocation_timeout`; at most 8 CRL-DP URLs of one certificate are
fetched and the URL cache holds at most 256 entries (expired or oldest entries are evicted). If the responder lives on
the same `io_context` as the stream, run it on another thread.

The errors of the check are `streams::tls_errc` (`certificate_untrusted`, `certificate_expired`,
`certificate_not_yet_valid`, `certificate_self_signed`, `certificate_name_mismatch`, `certificate_invalid`,
`certificate_pin_mismatch`, `certificate_rejected`). The context of TLS is made once per stream; the session of the
server is resumed on reconnection.

Threads: every operation runs on the strand of the stream, callbacks are called on it and never from inside of the call
that has started the operation. Use the buffer and the TLS getters from the callbacks.

---

## Proxy (S8)

`streams/proxy.hpp` adds `proxy_options` (`kind` = `none`, `socks5` or `http_connect`; `host`, `port`, optional
`username`/`password`, `timeout` = 30 s) and:

```cpp
streams::async_connect_proxy(stream, target_host, target_port, proxy, callback);
```

It connects to the proxy, performs the SOCKS5 (with optional RFC 1929 user name/password) or HTTP CONNECT (with
optional Basic authorization) handshake, and then hands the socket to `tcp_stream::async_adopt`: the TLS mode of the
stream (including `implicit_tls` and `starttls`), SNI, certificate name check, timeouts and its strand work exactly as
for a direct connection. The HTTP response is read byte by byte, so not a single byte of the tunnel (the start of TLS)
is lost in a read-ahead buffer. The stream must be created for the target host and port; `remote_endpoint()` reports
the proxy endpoint (the real peer of the socket).

## Example: a line protocol with STARTTLS

```cpp
#include <ashprenger/streams.hpp>
using namespace ashprenger;

asio::io_context io;
auto s = streams::tcp_stream::create(io, "mail.example.com", 587, streams::tls_mode::starttls);
s->async_connect([s](const auto& ec, const auto&) {
    if (ec) return;
    s->async_read_until("\r\n", [s](const auto& ec, std::size_t size) {                  // the greeting
        const std::string line = s->take(size);
        s->async_write(std::make_shared<const std::string>("STARTTLS\r\n"), [s](const auto&, std::size_t) {
            /* read the answer, then: */
            s->async_upgrade_tls([](const auto& ec) { /* the connection is encrypted now */ });
        });
    });
});
io.run();
```

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
