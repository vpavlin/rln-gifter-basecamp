#include "mint_book.h"
#include "lez_tx.h"

#include <sodium.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <set>
#include <sys/stat.h>

namespace mint {

namespace {
constexpr int64_t kMinuteMs = 60000;
constexpr int64_t kQuoteMs = 24 * 60 * kMinuteMs;   // pay within a day
constexpr int64_t kMaxN = 100;
const char* kReq = "rlnmint-req1.";
const char* kSig = "rlnmint-sig1.";

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string urlEncode(const std::string& s) {
    static const char* d = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { o += '%'; o += d[c >> 4]; o += d[c & 15]; }
    }
    return o;
}

std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else o += s[i];
    }
    return o;
}

// A blob is a prefix and base64url(JSON); whitespace around it (from pasting) is dropped.
std::string packBlob(const char* prefix, const json& j) { return std::string(prefix) + bdhke::b64(j.dump()); }

bool unpackBlob(const char* prefix, const std::string& in, json& out) {
    const size_t at = in.find(prefix);
    if (at == std::string::npos) return false;
    std::string s = in.substr(at + std::string(prefix).size());
    const size_t end = s.find_first_of(" \t\r\n\"'<>");
    if (end != std::string::npos) s = s.substr(0, end);
    std::string raw;
    if (!bdhke::fromB64(s, raw)) return false;
    out = json::parse(raw, nullptr, false);
    return out.is_object();
}

bool isAuthType(const std::string& t) {
    return t.rfind("mint-", 0) == 0 && t.size() >= 6 && t.size() <= 40 &&
           std::all_of(t.begin(), t.end(), [](unsigned char c) { return std::islower(c) || std::isdigit(c) || c == '-'; });
}

bool isKeysetId(const std::string& s) {
    return s.size() == 16 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) || (c >= 'a' && c <= 'f'); });
}

int64_t num(const json& o, const char* k, int64_t dflt) {
    if (!o.contains(k)) return dflt;
    const auto& v = o[k];
    if (v.is_number_integer()) return v.get<int64_t>();
    if (v.is_string()) { try { return std::stoll(v.get<std::string>()); } catch (...) {} }
    return INT64_MIN;
}

std::string randomHex(const Random& rnd, size_t n) {
    unsigned char b[32];
    rnd(b, n);
    return bdhke::hex(b, n);
}

json publicKeyset(const json& k) {
    return {{"id", k["id"]}, {"K", k["K"]}, {"price", k["price"]}, {"rate", k["rate"]}, {"claimUntilMs", k["claimUntilMs"]},
            {"refundUntilMs", k["refundUntilMs"]}, {"refundFee", k["refundFee"]}};
}

void writeFile(const std::string& path, const json& j) {
    if (path.empty()) return;
    const std::string tmp = path + ".tmp";
    {
        // created 0600 before anything is written to it
        FILE* f = std::fopen(tmp.c_str(), "w");
        if (!f) { std::fprintf(stderr, "[mint] can't write %s\n", tmp.c_str()); return; }
        ::fchmod(fileno(f), 0600);
        const std::string s = j.dump(1);
        std::fwrite(s.data(), 1, s.size(), f);
        std::fclose(f);
    }
    std::rename(tmp.c_str(), path.c_str());
}

json readFile(std::string& path, const char* what) {
    if (path.empty()) return json();
    std::ifstream f(path);
    if (!f) return json();
    json j = json::parse(f, nullptr, false);
    if (!j.is_object()) {
        std::fprintf(stderr, "[mint] %s is not a %s; starting empty (the file is left alone)\n", path.c_str(), what);
        path += ".new";
        return json();
    }
    return j;
}
}  // namespace

std::string keysetId(const bdhke::Point& K, int64_t price, int64_t rate, int64_t claimUntilMs, int64_t refundUntilMs, int64_t refundFee) {
    const std::string terms = "rln-mint-v1/keyset|" + bdhke::hex(K) + "|" + std::to_string(price) + "|" + std::to_string(rate) + "|" +
                              std::to_string(claimUntilMs) + "|" + std::to_string(refundUntilMs) + "|" + std::to_string(refundFee);
    return MintBook::sha256Hex(terms).substr(0, 16);
}

std::string MintBook::sha256Hex(const std::string& bytes) {
    unsigned char h[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(h, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
    return bdhke::hex(h, sizeof h);
}

// ---- the mint -----------------------------------------------------------------------------------

MintBook::MintBook(std::string path, Random random, Clock nowMs) : path_(std::move(path)), random_(std::move(random)), now_(std::move(nowMs)) {
    st_ = readFile(path_, "mint state");
    if (!st_.is_object()) st_ = json::object();
    for (const char* k : {"keysets", "quotes", "usedTx", "spent", "refunds"})
        if (!st_.contains(k) || !st_[k].is_array()) st_[k] = json::array();
    if (!st_.contains("counters") || !st_["counters"].is_object()) st_["counters"] = json::object();
    st_["v"] = 1;
    paused = st_.value("paused", false);
}

void MintBook::save() const {
    json s = st_;
    s["paused"] = paused;
    writeFile(path_, s);
}

json* MintBook::keyset(const std::string& id) {
    for (auto& k : st_["keysets"]) if (k.value("id", std::string()) == id) return &k;
    return nullptr;
}
const json* MintBook::keyset(const std::string& id) const {
    for (const auto& k : st_["keysets"]) if (k.value("id", std::string()) == id) return &k;
    return nullptr;
}

void MintBook::bump(const std::string& id, const char* counter, int64_t by) {
    json& c = st_["counters"][id];
    if (!c.is_object()) c = json::object();
    c[counter] = c.value(counter, (int64_t)0) + by;
}

void MintBook::setPayTo(const std::string& account) {
    std::lock_guard<std::recursive_mutex> l(m_);
    st_["payTo"] = account;
    save();
}

std::string MintBook::payTo() const {
    std::lock_guard<std::recursive_mutex> l(m_);
    return st_.value("payTo", std::string());
}

json MintBook::createKeyset(const json& o) {
    if (!o.is_object()) return {{"error", "options: expected a JSON object"}};
    const int64_t now = now_();
    const int64_t price = num(o, "price", INT64_MIN), rate = num(o, "rate", 100), fee = num(o, "refundFee", 0);
    int64_t claimUntil = num(o, "claimUntilMs", 0);
    const int64_t claimMinutes = num(o, "claimMinutes", 0), refundMinutes = num(o, "refundMinutes", 7 * 24 * 60);
    if (price < 1 || price > (int64_t)1e15) return {{"error", "price: a whole number of units, 1 to 10^15"}};
    if (rate < 100 || rate > 600) return {{"error", "rate: 100 to 600 messages per epoch (the registry's bounds)"}};
    if (fee < 0 || fee > price) return {{"error", "refundFee: 0 to the price"}};
    if (claimUntil == INT64_MIN || claimMinutes == INT64_MIN || refundMinutes == INT64_MIN) return {{"error", "times: whole numbers"}};
    if (claimUntil == 0) {
        if (claimMinutes < 1 || claimMinutes > 2 * 366 * 24 * 60) return {{"error", "claimMinutes: 1 minute to 2 years"}};
        claimUntil = now + claimMinutes * kMinuteMs;
    }
    if (claimUntil <= now) return {{"error", "claimUntilMs is in the past"}};
    if (refundMinutes < 1 || refundMinutes > 366 * 24 * 60) return {{"error", "refundMinutes: 1 minute to a year"}};
    const int64_t refundUntil = claimUntil + refundMinutes * kMinuteMs;

    bdhke::Scalar k{};
    random_(k.data(), k.size());
    unsigned char wide[64] = {0};
    std::copy(k.begin(), k.end(), wide);
    random_(wide + 32, 32);
    crypto_core_ristretto255_scalar_reduce(k.data(), wide);
    sodium_memzero(wide, sizeof wide);
    bdhke::Point K{};
    if (!bdhke::publicKey(k, K)) return {{"error", "key generation failed"}};
    json ks = {{"id", keysetId(K, price, rate, claimUntil, refundUntil, fee)}, {"K", bdhke::hex(K)}, {"k", bdhke::hex(k)},
               {"price", price}, {"rate", rate}, {"claimUntilMs", claimUntil}, {"refundUntilMs", refundUntil},
               {"refundFee", fee}, {"createdMs", now}};
    sodium_memzero(k.data(), k.size());
    std::lock_guard<std::recursive_mutex> l(m_);
    st_["keysets"].push_back(ks);
    save();
    std::fprintf(stderr, "[mint] keyset %s: price %lld, rate %lld, claims until %lld, refunds until %lld\n",
                 ks["id"].get<std::string>().c_str(), (long long)price, (long long)rate, (long long)claimUntil, (long long)refundUntil);
    return {{"ok", true}, {"keyset", publicKeyset(ks)}};
}

json MintBook::info() const {
    std::lock_guard<std::recursive_mutex> l(m_);
    const int64_t now = now_();
    json out = {{"mint", authType}, {"payTo", st_.value("payTo", std::string())}, {"keysets", json::array()}};
    for (const auto& k : st_["keysets"])
        if (now < k.value("refundUntilMs", (int64_t)0)) out["keysets"].push_back(publicKeyset(k));
    return out;
}

json MintBook::quote(const std::string& keysetId, int64_t n) {
    std::lock_guard<std::recursive_mutex> l(m_);
    if (paused) return {{"error", "this mint is paused"}};
    const json* ks = keyset(keysetId);
    if (!ks) return {{"error", "no keyset " + keysetId}};
    if (now_() >= ks->value("claimUntilMs", (int64_t)0)) return {{"error", "this keyset's claim period has ended; it sells nothing more"}};
    if (n < 1 || n > kMaxN) return {{"error", "n: 1 to 100 tokens"}};
    if (st_.value("payTo", std::string()).empty()) return {{"error", "the mint has no payment account yet (refresh the wallet)"}};
    const int64_t now = now_();
    // The amount carries a small random tag (1..99,999 units), unique among open quotes: the payment
    // is matched to its quote by its exact amount, so a payment someone sees on chain can't be
    // redeemed by another buyer's quote.
    std::set<int64_t> taken;
    for (const auto& q : st_["quotes"])
        if (q.value("state", std::string()) == "open" && now < q.value("expiresMs", (int64_t)0)) taken.insert(q.value("tag", (int64_t)0));
    int64_t tag = 0;
    for (int tries = 0; tries < 1000 && (tag == 0 || taken.count(tag)); tries++) {
        unsigned char b[4];
        random_(b, sizeof b);
        tag = 1 + (int64_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24) % 99999;
    }
    if (taken.count(tag)) return {{"error", "too many open quotes; try again later"}};
    json q = {{"quoteId", randomHex(random_, 8)}, {"keyset", keysetId}, {"n", n}, {"tag", tag},
              {"amount", std::to_string(n * ks->value("price", (int64_t)0) + tag)},
              {"payTo", st_["payTo"]}, {"createdMs", now}, {"expiresMs", now + kQuoteMs}, {"state", "open"}};
    st_["quotes"].push_back(q);
    save();
    json pub = q;
    pub.erase("state");
    pub.erase("createdMs");
    pub.erase("tag");
    return {{"ok", true}, {"quote", pub}};
}

// Signs every blinded point in a request for keyset ks. The request names the mint and keyset.
json MintBook::signRequest(const json& ks, const std::string& blob, int64_t expectN, std::string& why) const {
    json req;
    if (!unpackBlob(kReq, blob, req)) { why = "not a token request (it starts with rlnmint-req1.)"; return json(); }
    if (req.value("mint", std::string()) != authType) { why = "the request is for another mint (" + req.value("mint", std::string("?")) + ")"; return json(); }
    if (req.value("keyset", std::string()) != ks.value("id", std::string())) { why = "the request is for another keyset"; return json(); }
    if (!req.contains("B") || !req["B"].is_array() || (int64_t)req["B"].size() != expectN) {
        why = "the request asks for " + std::to_string(req.contains("B") && req["B"].is_array() ? req["B"].size() : 0) + " tokens, the quote is for " + std::to_string(expectN);
        return json();
    }
    bdhke::Scalar k{};
    bdhke::Point K{};
    if (!bdhke::fromHex(ks.value("k", std::string()), k) || !bdhke::fromHex(ks.value("K", std::string()), K)) { why = "the keyset is damaged"; return json(); }
    json sigs = json::array();
    std::set<std::string> seen;
    for (const auto& b : req["B"]) {
        bdhke::Point B_{}, C_{};
        bdhke::Dleq proof;
        if (!b.is_string() || !bdhke::fromB64(b.get<std::string>(), B_) || !bdhke::validPoint(B_.data())) { why = "a blinded point is not a valid ristretto255 point"; break; }
        if (!seen.insert(b.get<std::string>()).second) { why = "the request repeats a blinded point"; break; }
        if (!bdhke::sign(k, K, B_, C_, proof)) { why = "a blinded point can't be signed"; break; }
        sigs.push_back({{"c", bdhke::b64(C_)}, {"e", bdhke::b64(proof.e)}, {"s", bdhke::b64(proof.s)}});
    }
    sodium_memzero(k.data(), k.size());
    if (!why.empty()) return json();
    return {{"mint", authType}, {"keyset", ks["id"]}, {"ref", req.value("ref", std::string())}, {"sigs", sigs}};
}

json MintBook::issueCheck(const std::string& quoteId, const std::string& txHash, const std::string& blob) const {
    std::lock_guard<std::recursive_mutex> l(m_);
    const std::string tx = lower(txHash.size() > 2 && txHash[0] == '0' && txHash[1] == 'x' ? txHash.substr(2) : txHash);
    if (tx.size() != 64 || !std::all_of(tx.begin(), tx.end(), [](unsigned char c) { return std::isxdigit(c); })) return {{"error", "txHash: 64 hex characters"}};
    for (const auto& u : st_["usedTx"]) if (u == tx) return {{"error", "this payment has already been used for tokens"}};
    for (const auto& q : st_["quotes"]) {
        if (q.value("quoteId", std::string()) != quoteId) continue;
        if (q.value("state", std::string()) != "open") return {{"error", "this quote has already been issued"}};
        if (now_() >= q.value("expiresMs", (int64_t)0)) return {{"error", "this quote has expired; ask for a new one"}};
        const json* ks = keyset(q.value("keyset", std::string()));
        if (!ks) return {{"error", "the quote's keyset is gone"}};
        json req;
        if (!unpackBlob(kReq, blob, req)) return {{"error", "not a token request (it starts with rlnmint-req1.)"}};
        if (req.value("mint", std::string()) != authType || req.value("keyset", std::string()) != ks->value("id", std::string()))
            return {{"error", "the request is for another mint or keyset"}};
        if (!req.contains("B") || !req["B"].is_array() || (int64_t)req["B"].size() != q.value("n", (int64_t)0))
            return {{"error", "the request's token count doesn't match the quote"}};
        return {{"ok", true}, {"payTo", q["payTo"]}, {"amount", q["amount"]}, {"txHash", tx}, {"createdMs", q["createdMs"]}};
    }
    return {{"error", "no quote " + quoteId}};
}

json MintBook::issue(const std::string& quoteId, const std::string& txHash, const std::string& blob, const json& payment) {
    std::lock_guard<std::recursive_mutex> l(m_);
    json c = issueCheck(quoteId, txHash, blob);
    if (!c.value("ok", false)) return c;
    if (!payment.is_object() || !payment.value("ok", false))
        return {{"error", "the payment doesn't check out: " + (payment.is_object() ? payment.value("reason", std::string("no answer")) : std::string("no answer"))}};
    json* q = nullptr;
    for (auto& x : st_["quotes"]) if (x.value("quoteId", std::string()) == quoteId) q = &x;
    // What the chain says (the module read it): paid to us, exactly the quote's amount, after the quote.
    leztx::Id want{}, got{};
    if (!leztx::parseAccount((*q).value("payTo", std::string()), want) || !leztx::parseAccount(payment.value("to", std::string()), got) || want != got)
        return {{"error", "the payment went to another account, not " + (*q).value("payTo", std::string())}};
    if (payment.value("amount", std::string()) != (*q).value("amount", std::string()))
        return {{"error", "the payment is " + payment.value("amount", std::string("?")) + ", the quote asks for exactly " + (*q).value("amount", std::string())}};
    if (payment.value("blockTimeMs", (int64_t)0) < (*q).value("createdMs", (int64_t)0) - 5 * kMinuteMs)
        return {{"error", "the payment is older than the quote"}};
    const json* ks = keyset((*q)["keyset"].get<std::string>());
    std::string why;
    json signedJ = signRequest(*ks, blob, (*q)["n"].get<int64_t>(), why);
    if (!why.empty()) return {{"error", why}};
    // The issue record: which quote, which payment. Nothing about the blinded points or signatures.
    (*q)["state"] = "issued";
    (*q)["txHash"] = c["txHash"];
    (*q)["issuedMs"] = now_();
    st_["usedTx"].push_back(c["txHash"]);
    bump((*q)["keyset"], "sold", (*q)["n"].get<int64_t>());
    save();
    std::fprintf(stderr, "[mint] quote %s issued: %lld token(s), paid by tx %s\n", quoteId.c_str(), (long long)(*q)["n"].get<int64_t>(), c["txHash"].get<std::string>().c_str());
    return {{"ok", true}, {"n", (*q)["n"]}, {"signed", packBlob(kSig, signedJ)}};
}

// A token presented back (claim, swap, refund): its keyset, its proof C == k·Y, its nullifier.
json MintBook::checkToken(const std::string& link, std::string& nullifier, json*& ks, const char* use) {
    TokenLink t;
    std::string why;
    if (!TokenLink::decode(link, t, why)) return {{"error", why}};
    if (t.authType != authType) return {{"error", "this token is from another mint (" + t.authType + ")"}};
    ks = keyset(t.keysetId);
    if (!ks) return {{"error", "unknown keyset"}};
    bdhke::Scalar k{};
    if (!bdhke::fromHex(ks->value("k", std::string()), k)) return {{"error", "the keyset is damaged"}};
    const bool good = bdhke::verifyToken(k, t.x, t.C);
    sodium_memzero(k.data(), k.size());
    if (!good) return {{"error", "not a valid token (the signature doesn't verify)"}};
    nullifier = sha256Hex(std::string(reinterpret_cast<const char*>(t.x.data()), t.x.size()));
    for (const auto& s : st_["spent"])
        if (s.value("nf", std::string()) == nullifier) {
            const std::string kind = s.value("kind", std::string());
            return {{"error", kind == "refunded" ? "this token was refunded" : kind == "swapped" ? "this token was swapped for another" : "this token has already been claimed"}};
        }
    (void)use;
    return {{"ok", true}};
}

json MintBook::verify(const json& req) {
    if (!req.is_object()) return {{"error", "request: expected a JSON object"}};
    if (req.value("auth_type", std::string()) != authType) return {{"error", "auth_type: this mint verifies " + authType}};
    if (!req.contains("action_hex") || !req["action_hex"].is_string() || !req.contains("payload_hex") || !req["payload_hex"].is_string())
        return {{"error", "request: action_hex and payload_hex are required strings"}};
    std::string action = lower(req["action_hex"].get<std::string>());
    if (action.rfind("0x", 0) == 0) action = action.substr(2);
    if (action.size() != 64 || !std::all_of(action.begin(), action.end(), [](unsigned char c) { return std::isxdigit(c); }))
        return {{"ok", false}, {"reason", "action is not 32 bytes of hex"}};
    unsigned char raw[72];
    if (!bdhke::fromHex(req["payload_hex"].get<std::string>(), raw, sizeof raw)) return {{"ok", false}, {"reason", "not a mint token"}};
    TokenLink t;
    t.authType = authType;
    t.keysetId = bdhke::hex(raw, 8);
    std::copy(raw + 8, raw + 40, t.x.begin());
    std::copy(raw + 40, raw + 72, t.C.begin());

    std::lock_guard<std::recursive_mutex> l(m_);
    if (paused) return {{"ok", false}, {"reason", "this mint is paused"}};
    json* ks = keyset(t.keysetId);
    if (!ks) return {{"ok", false}, {"reason", "unknown token keyset"}};
    const std::string nf = sha256Hex(std::string(reinterpret_cast<const char*>(t.x.data()), t.x.size()));
    const json yes = {{"ok", true}, {"identity", t.keysetId}, {"scheme", kScheme}, {"nullifier", nf}};
    // The same claim again (the allocator retrying): the same verdict; its nullifier store decides.
    for (const auto& s : st_["spent"])
        if (s.value("nf", std::string()) == nf) {
            const bool sameClaim = s.value("kind", std::string()) == "claimed" && s.value("action", std::string()) == action;
            if (sameClaim) return yes;
            const std::string kind = s.value("kind", std::string());
            return {{"ok", false}, {"reason", kind == "refunded" ? "this token was refunded" : kind == "swapped" ? "this token was swapped for another" : "this token has already been claimed"}};
        }
    if (now_() >= ks->value("claimUntilMs", (int64_t)0)) return {{"ok", false}, {"reason", "this token's claim period has ended"}};
    bdhke::Scalar k{};
    if (!bdhke::fromHex(ks->value("k", std::string()), k)) return {{"error", "the keyset is damaged"}};
    const bool good = bdhke::verifyToken(k, t.x, t.C);
    sodium_memzero(k.data(), k.size());
    if (!good) return {{"ok", false}, {"reason", "not a valid mint token"}};
    st_["spent"].push_back({{"nf", nf}, {"kind", "claimed"}, {"action", action}, {"keyset", t.keysetId}, {"atMs", now_()}});
    bump(t.keysetId, "claimed", 1);
    save();
    std::fprintf(stderr, "[mint] token claimed in keyset %s\n", t.keysetId.c_str());
    return yes;
}

json MintBook::swap(const std::string& link, const std::string& blob) {
    std::lock_guard<std::recursive_mutex> l(m_);
    if (paused) return {{"error", "this mint is paused"}};
    std::string nf;
    json* ks = nullptr;
    json c = checkToken(link, nf, ks, "swap");
    if (!c.value("ok", false)) return c;
    if (now_() >= ks->value("claimUntilMs", (int64_t)0)) return {{"error", "this token's claim period has ended; it can only be refunded"}};
    std::string why;
    json signedJ = signRequest(*ks, blob, 1, why);
    if (!why.empty()) return {{"error", why}};
    st_["spent"].push_back({{"nf", nf}, {"kind", "swapped"}, {"keyset", ks->value("id", std::string())}, {"atMs", now_()}});
    bump(ks->value("id", std::string()), "swapped", 1);
    save();
    return {{"ok", true}, {"signed", packBlob(kSig, signedJ)}};
}

json MintBook::refund(const std::string& link, const std::string& payout) {
    std::lock_guard<std::recursive_mutex> l(m_);
    leztx::Id acct{};
    if (!leztx::parseAccount(payout, acct)) return {{"error", "payoutAccount: a LEZ account id (base58)"}};
    std::string nf;
    json* ks = nullptr;
    json c = checkToken(link, nf, ks, "refund");
    if (!c.value("ok", false)) return c;
    const int64_t now = now_();
    if (now < ks->value("claimUntilMs", (int64_t)0)) return {{"error", "refunds for this keyset open when its claim period ends"}};
    if (now >= ks->value("refundUntilMs", (int64_t)0)) return {{"error", "the refund period for this keyset has ended"}};
    const int64_t amount = ks->value("price", (int64_t)0) - ks->value("refundFee", (int64_t)0);
    json r = {{"id", randomHex(random_, 6)}, {"keyset", ks->value("id", std::string())}, {"amount", std::to_string(amount)},
              {"payout", leztx::base58(acct)}, {"atMs", now}, {"paid", false}};
    st_["spent"].push_back({{"nf", nf}, {"kind", "refunded"}, {"keyset", ks->value("id", std::string())}, {"atMs", now}});
    st_["refunds"].push_back(r);
    bump(ks->value("id", std::string()), "refunded", 1);
    save();
    return {{"ok", true}, {"refund", r},
            {"note", "Recorded. The mint's operator pays refunds out with the LEZ wallet; this module can't send transfers."}};
}

json MintBook::markRefundPaid(const std::string& id, const std::string& txHash) {
    std::lock_guard<std::recursive_mutex> l(m_);
    for (auto& r : st_["refunds"])
        if (r.value("id", std::string()) == id) {
            r["paid"] = true;
            r["txHash"] = txHash;
            r["paidMs"] = now_();
            save();
            return {{"ok", true}, {"refund", r}};
        }
    return {{"error", "no refund " + id}};
}

json MintBook::status(int64_t approxCost) const {
    std::lock_guard<std::recursive_mutex> l(m_);
    const int64_t now = now_();
    json out = {{"mint", authType}, {"payTo", st_.value("payTo", std::string())}, {"paused", paused}, {"keysets", json::array()},
                {"refundsOwed", json::array()}, {"approxCost", approxCost}};
    int64_t owedTotal = 0;
    for (const auto& k : st_["keysets"]) {
        const std::string id = k["id"];
        const json c = st_["counters"].contains(id) ? st_["counters"][id] : json::object();
        const int64_t sold = c.value("sold", (int64_t)0), claimed = c.value("claimed", (int64_t)0), refunded = c.value("refunded", (int64_t)0),
                      swapped = c.value("swapped", (int64_t)0);
        const int64_t price = k.value("price", (int64_t)0);
        const std::string phase = now < k.value("claimUntilMs", (int64_t)0) ? "claiming" : now < k.value("refundUntilMs", (int64_t)0) ? "refunding" : "closed";
        json p = publicKeyset(k);
        p["phase"] = phase;
        // A swap spends one token and issues another: the number in circulation stays the same.
        p["sold"] = sold;
        p["claimed"] = claimed;
        p["refunded"] = refunded;
        p["swapped"] = swapped;
        p["outstanding"] = sold - claimed - refunded;
        p["marginPerClaim"] = price - approxCost;
        out["keysets"].push_back(p);
    }
    for (const auto& r : st_["refunds"])
        if (!r.value("paid", false)) {
            out["refundsOwed"].push_back(r);
            try { owedTotal += std::stoll(r.value("amount", std::string("0"))); } catch (...) {}
        }
    out["owedTotal"] = std::to_string(owedTotal);
    return out;
}

json MintBook::dumpState() const {
    std::lock_guard<std::recursive_mutex> l(m_);
    return st_;
}

// ---- the token link -----------------------------------------------------------------------------

std::string TokenLink::encode() const {
    std::string s = "logos-rln-token:1?t=" + urlEncode(authType) + "&s=" + keysetId + "&x=" + bdhke::b64(x) + "&c=" + bdhke::b64(C);
    if (rate != 100) s += "&rate=" + std::to_string(rate);
    if (!registry.empty() && !config.empty()) s += "&r=" + urlEncode(registry) + "&g=" + urlEncode(config);
    if (!peer.empty() && !addr.empty()) s += "&p=" + urlEncode(peer) + "&a=" + urlEncode(addr);
    return s;
}

bool TokenLink::decode(const std::string& in, TokenLink& o, std::string& why) {
    const std::string prefix = "logos-rln-token:1?";
    const size_t at = in.find(prefix);
    if (at == std::string::npos) { why = "not a token link (it starts with logos-rln-token:1?)"; return false; }
    std::string s = in.substr(at + prefix.size());
    const size_t end = s.find_first_of(" \t\r\n\"'<>");
    if (end != std::string::npos) s = s.substr(0, end);
    while (!s.empty() && (s.back() == '.' || s.back() == ',' || s.back() == ')')) s.pop_back();
    o = TokenLink{};
    std::string xs, cs;
    size_t i = 0;
    while (i <= s.size()) {
        size_t amp = s.find('&', i);
        if (amp == std::string::npos) amp = s.size();
        const std::string kv = s.substr(i, amp - i);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            const std::string k = kv.substr(0, eq), v = urlDecode(kv.substr(eq + 1));
            if (k == "t") o.authType = lower(v);
            else if (k == "s") o.keysetId = lower(v);
            else if (k == "x") xs = v;
            else if (k == "c") cs = v;
            else if (k == "r") o.registry = v;
            else if (k == "g") o.config = v;
            else if (k == "p") o.peer = v;
            else if (k == "a") o.addr = v;
            else if (k == "rate") { try { o.rate = std::stoll(v); } catch (...) { o.rate = 0; } }
        }
        i = amp + 1;
    }
    if (!isAuthType(o.authType)) { why = "the link names no mint"; return false; }
    if (!isKeysetId(o.keysetId)) { why = "the link's keyset is damaged"; return false; }
    if (!bdhke::fromB64(xs, o.x) || !bdhke::fromB64(cs, o.C) || !bdhke::validPoint(o.C.data())) { why = "the link's token is damaged"; return false; }
    if (o.rate < 1 || o.rate > 100000) { why = "the link's rate is damaged"; return false; }
    if (!o.registry.empty() && o.registry.rfind("logos:", 0) != 0) { why = "the link names no registry"; return false; }
    if (o.peer.empty() != o.addr.empty() || (!o.addr.empty() && o.addr[0] != '/')) { o.peer.clear(); o.addr.clear(); }
    return true;
}

std::string TokenLink::payloadHex() const {
    unsigned char raw[72];
    bdhke::fromHex(keysetId, raw, 8);
    std::copy(x.begin(), x.end(), raw + 8);
    std::copy(C.begin(), C.end(), raw + 40);
    return bdhke::hex(raw, sizeof raw);
}

// ---- the buyer's wallet -------------------------------------------------------------------------

TokenWallet::TokenWallet(std::string path, Random random, Clock nowMs) : path_(std::move(path)), random_(std::move(random)), now_(std::move(nowMs)) {
    st_ = readFile(path_, "token wallet");
    if (!st_.is_object()) st_ = json::object();
    for (const char* k : {"pending", "tokens"})
        if (!st_.contains(k) || !st_[k].is_array()) st_[k] = json::array();
    st_["v"] = 1;
}

void TokenWallet::save() const { writeFile(path_, st_); }

json TokenWallet::prepare(const json& info, const std::string& ksId, int64_t n) {
    if (!info.is_object()) return {{"error", "mintInfo: expected the mint's info (JSON)"}};
    const std::string mint = info.value("mint", std::string());
    if (!isAuthType(mint)) return {{"error", "mintInfo names no mint"}};
    if (n < 1 || n > kMaxN) return {{"error", "n: 1 to 100 tokens"}};
    const json* ks = nullptr;
    if (info.contains("keysets") && info["keysets"].is_array())
        for (const auto& k : info["keysets"]) if (k.is_object() && k.value("id", std::string()) == ksId) ks = &k;
    if (!ks) return {{"error", "mintInfo has no keyset " + ksId}};
    bdhke::Point K{};
    if (!bdhke::fromHex(ks->value("K", std::string()), K) || !bdhke::validPoint(K.data())) return {{"error", "the keyset's key is not a valid point"}};
    const int64_t price = num(*ks, "price", -1), rate = num(*ks, "rate", -1), cu = num(*ks, "claimUntilMs", -1), ru = num(*ks, "refundUntilMs", -1),
                  fee = num(*ks, "refundFee", -1);
    // The id pins the key and its terms: a mint can't show this buyer another key under a known id.
    if (keysetId(K, price, rate, cu, ru, fee) != ksId) return {{"error", "the keyset's id doesn't match its key and terms; don't buy from this mint"}};
    if (now_() >= cu) return {{"error", "this keyset's claim period has ended"}};

    json items = json::array(), B = json::array();
    for (int64_t i = 0; i < n; i++) {
        bdhke::Secret x{};
        random_(x.data(), x.size());
        bdhke::Scalar r{};
        bdhke::Point B_{};
        if (!bdhke::blind(x, r, B_)) return {{"error", "blinding failed"}};
        items.push_back({{"x", bdhke::b64(x)}, {"r", bdhke::b64(r)}, {"B", bdhke::b64(B_)}});
        B.push_back(bdhke::b64(B_));
        sodium_memzero(r.data(), r.size());
    }
    const std::string ref = randomHex(random_, 8);
    json p = {{"ref", ref}, {"mint", mint}, {"keyset", *ks}, {"items", items}, {"createdMs", now_()},
              {"peer", info.value("peer", std::string())}, {"addr", info.value("addr", std::string())},
              {"registry", info.value("registry", std::string())}, {"config", info.value("config", std::string())}};
    std::lock_guard<std::recursive_mutex> l(m_);
    st_["pending"].push_back(p);
    save();
    return {{"ok", true}, {"request", packBlob(kReq, {{"mint", mint}, {"keyset", ksId}, {"ref", ref}, {"B", B}})}, {"ref", ref},
            {"n", n}, {"price", std::to_string(n * price)}, {"payTo", info.value("payTo", std::string())},
            {"next", "Ask the mint for a quote (mintQuote) for this keyset and n, pay its exact amount, then have it issue (mintIssue) with this request."}};
}

json TokenWallet::finish(const std::string& blob) {
    json s;
    if (!unpackBlob(kSig, blob, s)) return {{"error", "not the mint's answer (it starts with rlnmint-sig1.)"}};
    std::lock_guard<std::recursive_mutex> l(m_);
    auto& pend = st_["pending"];
    long at = -1;
    for (size_t i = 0; i < pend.size(); i++)
        if (pend[i].value("ref", std::string()) == s.value("ref", std::string()) && pend[i].value("mint", std::string()) == s.value("mint", std::string())) at = (long)i;
    if (at < 0) return {{"error", "no request of yours matches this answer (was it made on another Basecamp?)"}};
    const json p = pend[(size_t)at];
    if (s.value("keyset", std::string()) != p["keyset"].value("id", std::string())) return {{"error", "the answer is for another keyset"}};
    if (!s.contains("sigs") || !s["sigs"].is_array() || s["sigs"].size() != p["items"].size()) return {{"error", "the answer has the wrong number of signatures"}};
    bdhke::Point K{};
    bdhke::fromHex(p["keyset"].value("K", std::string()), K);
    json fresh = json::array();
    for (size_t i = 0; i < p["items"].size(); i++) {
        const json& it = p["items"][i];
        const json& sg = s["sigs"][i];
        bdhke::Point B_{}, C_{}, C{};
        bdhke::Scalar r{};
        bdhke::Secret x{};
        bdhke::Dleq proof;
        if (!sg.is_object() || !bdhke::fromB64(sg.value("c", std::string()), C_) || !bdhke::fromB64(sg.value("e", std::string()), proof.e) ||
            !bdhke::fromB64(sg.value("s", std::string()), proof.s))
            return {{"error", "the answer is damaged"}};
        bdhke::fromB64(it.value("B", std::string()), B_);
        bdhke::fromB64(it.value("r", std::string()), r);
        bdhke::fromB64(it.value("x", std::string()), x);
        // The proof: the mint signed with the k behind the PUBLISHED K (not a key kept for tagging this buyer).
        if (!bdhke::verifyDleq(K, B_, C_, proof)) return {{"error", "the mint's proof doesn't verify: it didn't sign with the keyset's published key. Nothing was kept."}};
        if (!bdhke::unblind(C_, r, K, C)) return {{"error", "unblinding failed"}};
        sodium_memzero(r.data(), r.size());
        json tok = {{"id", MintBook::sha256Hex(std::string(reinterpret_cast<const char*>(C.data()), 32)).substr(0, 12)},
                    {"mint", p["mint"]}, {"keyset", p["keyset"]}, {"x", bdhke::b64(x)}, {"C", bdhke::b64(C)},
                    {"peer", p.value("peer", std::string())}, {"addr", p.value("addr", std::string())},
                    {"registry", p.value("registry", std::string())}, {"config", p.value("config", std::string())},
                    {"state", "held"}, {"addedMs", now_()}};
        fresh.push_back(tok);
    }
    json ids = json::array();
    for (auto& t : fresh) { ids.push_back(t["id"]); st_["tokens"].push_back(t); }
    if (p.contains("replaces")) {
        const long old = find(p["replaces"].get<std::string>());
        if (old >= 0) st_["tokens"][(size_t)old]["state"] = "swapped";
    }
    pend.erase(pend.begin() + at);
    save();
    return {{"ok", true}, {"tokens", ids}};
}

long TokenWallet::find(const std::string& key) const {
    const auto& t = st_["tokens"];
    for (size_t i = 0; i < t.size(); i++) if (t[i].value("id", std::string()) == key) return (long)i;
    if (!key.empty() && std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isdigit(c); }) && key.size() < 7) {
        const size_t i = std::stoul(key);
        if (i < t.size()) return (long)i;
    }
    return -1;
}

static std::string linkOf(const json& t) {
    TokenLink l;
    l.authType = t.value("mint", std::string());
    l.keysetId = t["keyset"].value("id", std::string());
    bdhke::fromB64(t.value("x", std::string()), l.x);
    bdhke::fromB64(t.value("C", std::string()), l.C);
    l.rate = t["keyset"].value("rate", (int64_t)100);
    l.peer = t.value("peer", std::string());
    l.addr = t.value("addr", std::string());
    l.registry = t.value("registry", std::string());
    l.config = t.value("config", std::string());
    return l.encode();
}

json TokenWallet::list() const {
    std::lock_guard<std::recursive_mutex> l(m_);
    json out = json::array();
    const int64_t now = now_();
    for (size_t i = 0; i < st_["tokens"].size(); i++) {
        const json& t = st_["tokens"][i];
        const json& k = t["keyset"];
        std::string phase = now < k.value("claimUntilMs", (int64_t)0) ? "claimable" : now < k.value("refundUntilMs", (int64_t)0) ? "refundable" : "expired";
        json e = {{"index", i}, {"id", t.value("id", std::string())}, {"mint", t.value("mint", std::string())}, {"keyset", k.value("id", std::string())},
                  {"state", t.value("state", std::string())}, {"phase", phase}, {"claimUntilMs", k.value("claimUntilMs", (int64_t)0)},
                  {"refundUntilMs", k.value("refundUntilMs", (int64_t)0)}};
        if (k.contains("price")) e["price"] = k["price"];
        if (t.value("imported", false) && !k.contains("K")) e["phase"] = "unknown (imported; its keyset's terms come with a swap)";
        out.push_back(e);
    }
    return out;
}

json TokenWallet::exportLink(const std::string& key) const {
    std::lock_guard<std::recursive_mutex> l(m_);
    const long i = find(key);
    if (i < 0) return {{"error", "no token " + key}};
    const json& t = st_["tokens"][(size_t)i];
    return {{"ok", true}, {"id", t["id"]}, {"state", t["state"]}, {"link", linkOf(t)}};
}

json TokenWallet::importLink(const std::string& link) {
    TokenLink t;
    std::string why;
    if (!TokenLink::decode(link, t, why)) return {{"error", why}};
    std::lock_guard<std::recursive_mutex> l(m_);
    const std::string id = MintBook::sha256Hex(std::string(reinterpret_cast<const char*>(t.C.data()), 32)).substr(0, 12);
    if (find(id) >= 0) return {{"ok", true}, {"id", id}, {"note", "already held"}};
    // A link carries only the keyset id and rate; the rest of its terms come with a swap.
    json tok = {{"id", id}, {"mint", t.authType}, {"keyset", {{"id", t.keysetId}, {"rate", t.rate}, {"claimUntilMs", 0}, {"refundUntilMs", 0}}},
                {"x", bdhke::b64(t.x)}, {"C", bdhke::b64(t.C)}, {"peer", t.peer}, {"addr", t.addr}, {"registry", t.registry},
                {"config", t.config}, {"state", "held"}, {"addedMs", now_()}, {"imported", true}};
    st_["tokens"].push_back(tok);
    save();
    return {{"ok", true}, {"id", id}};
}

json TokenWallet::swapPrepare(const std::string& key, const json& mintInfo) {
    std::lock_guard<std::recursive_mutex> l(m_);
    const long i = find(key);
    if (i < 0) return {{"error", "no token " + key}};
    const json t = st_["tokens"][(size_t)i];
    if (t.value("state", std::string()) != "held") return {{"error", "this token is " + t.value("state", std::string())}};
    json ks = t["keyset"];
    // An imported token (a link from someone) knows only its keyset id: the key and terms come from
    // the mint's info, checked against that id in prepare().
    if (mintInfo.is_object() && mintInfo.value("mint", std::string()) == t.value("mint", std::string()) && mintInfo.contains("keysets") && mintInfo["keysets"].is_array())
        for (const auto& k : mintInfo["keysets"])
            if (k.is_object() && k.value("id", std::string()) == ks.value("id", std::string())) ks = k;
    if (!ks.contains("K")) return {{"error", "an imported token: give the mint's info (mintInfo) too, so its keyset's key can be checked"}};
    json info = {{"mint", t["mint"]}, {"keysets", json::array({ks})}, {"peer", t["peer"]}, {"addr", t["addr"]},
                 {"registry", t["registry"]}, {"config", t["config"]}};
    json r = prepare(info, t["keyset"]["id"], 1);
    if (!r.value("ok", false)) return r;
    st_["pending"].back()["replaces"] = t["id"];
    save();
    return {{"ok", true}, {"request", r["request"]}, {"link", linkOf(t)}, {"replaces", t["id"]}};
}

json TokenWallet::setState(const std::string& key, const std::string& state) {
    std::lock_guard<std::recursive_mutex> l(m_);
    const long i = find(key);
    if (i < 0) return {{"error", "no token " + key}};
    st_["tokens"][(size_t)i]["state"] = state;
    save();
    return {{"ok", true}};
}

}  // namespace mint
