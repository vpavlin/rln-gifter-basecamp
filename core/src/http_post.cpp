#include "http_post.h"

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace httppost {

namespace {

struct Url {
    bool tls = false;
    std::string host, port, path;
};

bool parseUrl(const std::string& u, Url& o) {
    std::string rest;
    if (u.rfind("https://", 0) == 0) { o.tls = true; rest = u.substr(8); o.port = "443"; }
    else if (u.rfind("http://", 0) == 0) { rest = u.substr(7); o.port = "80"; }
    else return false;
    const size_t slash = rest.find('/');
    std::string hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
    o.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (!hostport.empty() && hostport[0] == '[') {   // [v6]:port
        const size_t end = hostport.find(']');
        if (end == std::string::npos) return false;
        o.host = hostport.substr(1, end - 1);
        if (end + 1 < hostport.size() && hostport[end + 1] == ':') o.port = hostport.substr(end + 2);
    } else {
        const size_t colon = hostport.rfind(':');
        if (colon != std::string::npos) { o.host = hostport.substr(0, colon); o.port = hostport.substr(colon + 1); }
        else o.host = hostport;
    }
    return !o.host.empty();
}

int dial(const Url& u, int timeoutSec, std::string& error) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    const int rc = getaddrinfo(u.host.c_str(), u.port.c_str(), &hints, &res);
    if (rc != 0) { error = "resolve " + u.host + ": " + gai_strerror(rc); return -1; }
    int fd = -1;
    for (addrinfo* a = res; a; a = a->ai_next) {
        fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        timeval tv{timeoutSec, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        ::close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) error = "connect " + u.host + ":" + u.port + " failed";
    return fd;
}

bool loadCAs(SSL_CTX* ctx) {
    const char* env = std::getenv("SSL_CERT_FILE");
    if (env && *env && SSL_CTX_load_verify_locations(ctx, env, nullptr) == 1) return true;
    static const char* files[] = {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem",
                                  "/etc/ssl/cert.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"};
    for (const char* f : files)
        if (access(f, R_OK) == 0 && SSL_CTX_load_verify_locations(ctx, f, nullptr) == 1) return true;
    if (access("/etc/ssl/certs", R_OK) == 0 && SSL_CTX_load_verify_locations(ctx, nullptr, "/etc/ssl/certs") == 1) return true;
    return SSL_CTX_set_default_verify_paths(ctx) == 1;
}

std::string decodeChunked(const std::string& b) {
    std::string out;
    size_t i = 0;
    while (i < b.size()) {
        const size_t eol = b.find("\r\n", i);
        if (eol == std::string::npos) break;
        const size_t n = std::strtoul(b.substr(i, eol - i).c_str(), nullptr, 16);
        if (n == 0) break;
        if (eol + 2 + n > b.size()) break;
        out.append(b, eol + 2, n);
        i = eol + 2 + n + 2;
    }
    return out;
}

}  // namespace

bool post(const std::string& url, const std::string& body, std::string& reply, std::string& error, int timeoutSec, size_t maxReply) {
    Url u;
    if (!parseUrl(url, u)) { error = "not an http(s) URL: " + url; return false; }
    const int fd = dial(u, timeoutSec, error);
    if (fd < 0) return false;
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(nullptr, SSL_CTX_free);
    std::unique_ptr<SSL, decltype(&SSL_free)> ssl(nullptr, SSL_free);
    if (u.tls) {
        ctx.reset(SSL_CTX_new(TLS_client_method()));
        if (!ctx) { ::close(fd); error = "TLS setup failed"; return false; }
        SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
        SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
        if (!loadCAs(ctx.get())) { ::close(fd); error = "no CA certificates found (set SSL_CERT_FILE)"; return false; }
        ssl.reset(SSL_new(ctx.get()));
        SSL_set_fd(ssl.get(), fd);
        SSL_set_tlsext_host_name(ssl.get(), u.host.c_str());
        SSL_set1_host(ssl.get(), u.host.c_str());
        if (SSL_connect(ssl.get()) != 1) {
            const long v = SSL_get_verify_result(ssl.get());
            error = "TLS handshake with " + u.host + " failed" + (v != X509_V_OK ? std::string(": ") + X509_verify_cert_error_string(v) : "");
            ::close(fd);
            return false;
        }
    }
    const std::string hostHeader = (u.host.find(':') != std::string::npos ? "[" + u.host + "]" : u.host) +
                                   ((u.tls && u.port == "443") || (!u.tls && u.port == "80") ? "" : ":" + u.port);
    const std::string req = "POST " + u.path + " HTTP/1.1\r\nHost: " + hostHeader +
                            "\r\nContent-Type: application/json\r\nAccept: application/json\r\nUser-Agent: rln-gifter-mint\r\nConnection: close\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body;
    auto writeAll = [&](const char* p, size_t n) -> bool {
        while (n) {
            const int w = u.tls ? SSL_write(ssl.get(), p, (int)n) : (int)::send(fd, p, n, MSG_NOSIGNAL);
            if (w <= 0) return false;
            p += w;
            n -= (size_t)w;
        }
        return true;
    };
    if (!writeAll(req.data(), req.size())) { ::close(fd); error = "send failed"; return false; }
    std::string raw;
    char buf[16384];
    for (;;) {
        const int r = u.tls ? SSL_read(ssl.get(), buf, sizeof buf) : (int)::recv(fd, buf, sizeof buf, 0);
        if (r <= 0) break;
        raw.append(buf, (size_t)r);
        if (raw.size() > maxReply + 65536) { ::close(fd); error = "reply too large"; return false; }
    }
    if (u.tls) SSL_shutdown(ssl.get());
    ::close(fd);
    const size_t hdrEnd = raw.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) { error = raw.empty() ? "no reply (timeout?)" : "malformed reply"; return false; }
    std::string head = raw.substr(0, hdrEnd);
    reply = raw.substr(hdrEnd + 4);
    int status = 0;
    if (head.rfind("HTTP/", 0) == 0) {
        const size_t sp = head.find(' ');
        if (sp != std::string::npos) status = std::atoi(head.c_str() + sp + 1);
    }
    for (auto& c : head) c = (char)std::tolower((unsigned char)c);
    if (head.find("transfer-encoding: chunked") != std::string::npos) reply = decodeChunked(reply);
    if (status < 200 || status >= 300) { error = "HTTP " + std::to_string(status); return false; }
    return true;
}

}  // namespace httppost
