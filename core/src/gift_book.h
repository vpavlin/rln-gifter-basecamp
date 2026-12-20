#pragma once
// The gift book: the codes a gifter hands out and the claims made with them. Plain C++, no module
// code, so it is tested on its own (test/gift_book_test.cpp).
//
// A gift is a 16-byte random secret. Its link carries the secret; whoever holds the link may claim
// as many times as the gift allows (usually once). The allocator asks verify() through this
// gifter's own auth type, "gift-<gifter id>" (a claimant finds the gifter by it on the network's
// service discovery); the verdict names a nullifier per use, so the allocator's own replay store
// stops a second registration for the same use.

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <nlohmann/json.hpp>

namespace gifter {

using json = nlohmann::json;


struct GiftBook {
    // path: where the book is kept (JSON, mode 0600). Empty = memory only (tests).
    // random: fills n bytes; nowMs: wall clock. Both are injectable for tests.
    GiftBook(std::string path, std::function<void(unsigned char*, size_t)> random, std::function<int64_t()> nowMs);

    // A new gift. label is for you only (it never leaves this machine). validDays 1..365, uses 1..1000.
    // -> {"ok", "gift": {...}} or {"error"}.
    json create(const std::string& label, int64_t validDays, int64_t uses);
    json revoke(const std::string& id);
    json remove(const std::string& id);   // forget a revoked or spent gift
    json list() const;                     // newest first, each with its state
    json counts() const;                   // {"open","spent","expired","revoked","claims"}

    // The auth vector's verify. request: {"auth_type", "payload_hex", "domain", "action_hex", "config"?}.
    // -> {"ok": true, "identity", "scheme", "nullifier"} | {"ok": false, "reason"} | {"error"}.
    json verify(const json& request);

    // A claim that came back (from status polling): which gift, when, which leaf. Optional bookkeeping.
    void noteGrant(const std::string& nullifier, const json& info);

    void setPaused(bool on);   // kept in the book, so it survives a restart
    bool paused = false;
    std::string authType = "gift-test";   // this gifter's auth type, "gift-<id>"

    static std::string hex(const unsigned char* p, size_t n);
    static std::string sha256Hex(const std::string& bytes);

private:
    std::string state(const json& g, int64_t now) const;
    void save() const;
    std::string path_;
    std::function<void(unsigned char*, size_t)> random_;
    std::function<int64_t()> now_;
    mutable std::recursive_mutex m_;
    json gifts_ = json::array();
};

// The registry Delivery's logos.test preset uses (devnet-0.4-relay). A link for it leaves r and c out.
constexpr const char* kDefaultRegistry = "logos:testnet:e72240617cdefc92c4f7ec302bbc0127e74ea426ec5680fcea4ba3058071c834";
constexpr const char* kDefaultConfig = "GZFUHLEcsGeQFXHeKJGGGWXU1meq385vXGYqnQttW26P";

// The link a gift travels as. Everything the recipient's rln_module needs to ask this gifter.
struct GiftLink {
    std::string registry;   // CAIP-10 registry id (rln_module)
    std::string config;     // the registry's config account (allocator request), base58
    std::string authType;   // "gift-<gifter id>": what the claimant looks the gifter up by
    std::string peer;       // optional hint: the allocator's libp2p peer id when the link was made
    std::string addr;       // optional hint: its multiaddr (without /p2p/)
    std::string code;       // 32 hex
    int64_t rate = 100;
    std::string encode() const;                          // logos-rln-gift:1?...
    static bool decode(const std::string& s, GiftLink& out, std::string& why);
};

}  // namespace gifter
