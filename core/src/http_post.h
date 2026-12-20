#pragma once
// A small blocking HTTP(S) POST for JSON-RPC to the LEZ sequencer. OpenSSL (already bundled with
// the module for the Logos SDK), no other dependency. Certificates are checked against the system's
// CA bundle (SSL_CERT_FILE, or the usual Linux/macOS paths).

#include <string>

namespace httppost {

// POST body (application/json) to url (http:// or https://). true + the reply body on a 2xx.
bool post(const std::string& url, const std::string& body, std::string& reply, std::string& error, int timeoutSec = 15,
          size_t maxReply = 8 * 1024 * 1024);

}  // namespace httppost
