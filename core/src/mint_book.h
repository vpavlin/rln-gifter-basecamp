#pragma once
// Mint mode (prototype): sell RLN memberships as blind-signed bearer tokens. Plain C++ and
// libsodium, no module code; tested in test/mint_test.cpp.
//
// MintBook is the mint: keysets, quotes, issuing blind signatures for paid quotes, and the spent
// set it checks when a token is claimed (through the allocator's auth vector "mint-<id>"), swapped
// or refunded. TokenWallet is the buyer's (or claimer's) side: it blinds token secrets, checks the
// mint's proofs, unblinds, keeps the tokens and makes links.
//
// Privacy: the mint signs blinded points it can't link to the tokens later shown to it. It keeps no
// blinded point, signature or token secret from an issue; a spent token is recorded by
// SHA-256(x), a value it has never seen at issue time. Expiry is per keyset, never per token.

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <nlohmann/json.hpp>

#include "bdhke.h"

namespace mint {

using json = nlohmann::json;
using Random = std::function<void(unsigned char*, size_t)>;
using Clock = std::function<int64_t()>;

constexpr const char* kScheme = "rln-mint-bdhke";

struct MintBook {
    // path: the mint's state (JSON, mode 0600). Empty = memory only (tests).
    MintBook(std::string path, Random random, Clock nowMs);

    std::string authType = "mint-test";   // "mint-<mint id>"
    bool paused = false;

    // A new keyset. o: {"price" (units per membership), "rate" (100..600), "claimUntilMs" | "claimMinutes",
    // "refundMinutes" (after claimUntil), "refundFee" (units kept from a refund)}. -> {"ok", "keyset": public part}.
    json createKeyset(const json& o);
    // What buyers need: {"mint", "keysets": [{id, K, price, rate, claimUntilMs, refundUntilMs, refundFee}]}.
    json info() const;

    // Payment accounts (see mint_book.cpp): one fresh LEZ account per quote, activated by the mint.
    json addDeposit(const std::string& account);                       // created, activation sent
    json depositActivated(const std::string& account, int64_t balance);  // it exists; balance = baseline
    json deposits(const std::string& state = "") const;               // activating|ready|assigned|paid|swept
    json markSwept(const std::string& account, const std::string& txHash);
    json patchDeposit(const std::string& account, const json& patch);   // bookkeeping fields (activation tries)

    // A quote for n tokens of a keyset, made for one token request (its blinded points). It takes a
    // ready deposit account. -> {"ok", "quote": {quoteId, keyset, n, amount, payTo, expiresMs}}, or
    // {"error", "retry": true} while no deposit account is ready.
    json quote(const std::string& keysetId, int64_t n, const std::string& requestBlob);
    // Which account to read the balance of before issue(). -> {"ok", "payTo", "state"} or {"error"}.
    json issueCheck(const std::string& quoteId) const;
    // balance: what the quote's deposit account holds now (-1 = unknown). Issues once baseline +
    // amount has arrived; the same request asked again later gets the same tokens signed again.
    // -> {"ok", "state": "waiting", "amount", "received"} | {"ok", "state": "issued", "signed", "n"} | {"error"}.
    json issue(const std::string& quoteId, const std::string& requestBlob, int64_t balance);

    // The allocator's auth question. request: {"auth_type", "payload_hex", "action_hex", ...}.
    json verify(const json& request);
    // A token (its link) for a fresh one in the same keyset: {"ok", "signed"} or {"error"}.
    json swap(const std::string& tokenLink, const std::string& requestBlob);
    // A token back for a refund (only in its keyset's refund window). -> {"ok", "refund": {...}} or {"error"}.
    json refund(const std::string& tokenLink, const std::string& payoutAccount);
    json markRefundPaid(const std::string& refundId, const std::string& txHash);
    json refundsDue() const;   // owed, not being sent
    json markRefundSending(const std::string& refundId, bool on, const std::string& error = "");

    // Accounting: per keyset sold/claimed/refunded/swapped/outstanding, owed refunds.
    json status(int64_t approxCostPerMembership) const;
    // The whole persisted state, for the privacy test.
    json dumpState() const;

    static std::string sha256Hex(const std::string& bytes);

private:
    json* keyset(const std::string& id);
    const json* keyset(const std::string& id) const;
    json checkToken(const std::string& tokenLink, std::string& nullifier, json*& ks, const char* use);
    json signRequest(const json& ks, const std::string& requestBlob, int64_t expectN, std::string& why) const;
    void bump(const std::string& keysetId, const char* counter, int64_t by);
    void save() const;
    std::string path_;
    Random random_;
    Clock now_;
    mutable std::recursive_mutex m_;
    json st_;   // {"v", "paused", "keysets", "quotes", "deposits", "spent", "refunds", "counters"}
};

// A token as a link: logos-rln-token:1?t=mint-<id>&s=<keyset>&x=<b64>&c=<b64>[&rate=][&r=&c2=][&p=&a=]
struct TokenLink {
    std::string authType, keysetId, registry, config, peer, addr;
    bdhke::Secret x{};
    bdhke::Point C{};
    int64_t rate = 100;
    std::string encode() const;
    static bool decode(const std::string& s, TokenLink& out, std::string& why);
    // The allocator auth payload: keyset id (8 bytes) ‖ x ‖ C, hex.
    std::string payloadHex() const;
};

struct TokenWallet {
    TokenWallet(std::string path, Random random, Clock nowMs);

    // mintInfo: MintBook::info() (plus optional "peer"/"addr" hints). -> {"ok", "request": blob, "ref", "n", "price"}.
    json prepare(const json& mintInfo, const std::string& keysetId, int64_t n);
    // The mint's answer: check every proof against the published key, unblind, keep. -> {"ok", "tokens": [ids]}.
    json finish(const std::string& signedBlob);
    // A request for a fresh token in place of one held (id or index): {"ok", "request", "link"} for
    // MintBook::swap. mintInfo (may be null) supplies the keyset's key for an imported token.
    json swapPrepare(const std::string& idOrIndex, const json& mintInfo);
    json list() const;   // without secrets: id, mint, keyset, state, claim/refund windows
    json exportLink(const std::string& idOrIndex) const;
    // exportLink + remember when the link was first handed out (the mint never tells the buyer a token was used).
    json shareLink(const std::string& idOrIndex);
    json importLink(const std::string& link);
    json setState(const std::string& idOrIndex, const std::string& state);

    // Purchases over the network (the module drives them): one order per request, kept until its
    // tokens arrive. o: {"ref", "mintLink", "keyset", "n", "request", "quote", "state", ...}.
    json putOrder(const json& o);                 // insert or merge by ref
    json orders(bool withRequest = false) const;  // newest first; the request blob only when asked
    json order(const std::string& ref) const;     // null when unknown
    json dropOrder(const std::string& ref);       // and its pending request
    // The mint (its link) a held token came from, for a swap or a refund.
    json tokenInfo(const std::string& idOrIndex) const;   // {"id","mint","peer","addr","keyset","state","link"}

private:
    long find(const std::string& idOrIndex) const;
    void save() const;
    std::string path_;
    Random random_;
    Clock now_;
    mutable std::recursive_mutex m_;
    json st_;   // {"pending": [...], "tokens": [...]}
};

// Where a mint answers: logos-rln-mint:1?m=mint-<id>&p=<peer id>&a=<multiaddr>
struct MintLink {
    std::string mint, peer, addr;
    std::string encode() const;
    static bool decode(const std::string& s, MintLink& out, std::string& why);
};

// The keyset id: 16 hex of SHA-256 over K and its terms, so a published id pins the key (a buyer
// checks it; a mint can't hand one buyer a different K under the same id).
std::string keysetId(const bdhke::Point& K, int64_t price, int64_t rate, int64_t claimUntilMs, int64_t refundUntilMs, int64_t refundFee);

}  // namespace mint
