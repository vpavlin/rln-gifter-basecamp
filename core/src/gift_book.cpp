#include "gift_book.h"

#include <sodium.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sys/stat.h>

namespace gifter {

namespace {
constexpr int64_t kDayMs = 86400000;

bool isHex(const std::string& s) {
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string stripHex(std::string s) {
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    return lower(s);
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
        } else if (s[i] == '+') o += ' ';
        else o += s[i];
    }
    return o;
}
}  // namespace

std::string GiftBook::hex(const unsigned char* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string o;
    o.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { o += d[p[i] >> 4]; o += d[p[i] & 15]; }
    return o;
}

std::string GiftBook::sha256Hex(const std::string& bytes) {
    unsigned char h[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(h, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
    return hex(h, sizeof h);
}

GiftBook::GiftBook(std::string path, std::function<void(unsigned char*, size_t)> random, std::function<int64_t()> nowMs)
    : path_(std::move(path)), random_(std::move(random)), now_(std::move(nowMs)) {
    if (path_.empty()) return;
    std::ifstream f(path_);
    if (!f) return;
    json j = json::parse(f, nullptr, false);
    if (j.is_object() && j["gifts"].is_array()) {
        gifts_ = j["gifts"];
        paused = j.value("paused", false);
    } else {
        std::fprintf(stderr, "[gifter] %s is not a gift book; starting empty (the file is left alone)\n", path_.c_str());
        path_ += ".new";
    }
}

void GiftBook::save() const {
    if (path_.empty()) return;
    const std::string tmp = path_ + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) { std::fprintf(stderr, "[gifter] can't write %s\n", tmp.c_str()); return; }
        f << json{{"v", 1}, {"paused", paused}, {"gifts", gifts_}}.dump(1);
    }
    ::chmod(tmp.c_str(), 0600);
    std::rename(tmp.c_str(), path_.c_str());
}

std::string GiftBook::state(const json& g, int64_t now) const {
    if (g.value("revoked", false)) return "revoked";
    if ((int64_t)g["claims"].size() >= g.value("uses", 1)) return "spent";
    if (now >= g.value("expiresMs", (int64_t)0)) return "expired";
    return "open";
}

json GiftBook::create(const std::string& label, int64_t validDays, int64_t uses) {
    if (validDays < 1 || validDays > 365) return {{"error", "validDays must be 1 to 365"}};
    if (uses < 1 || uses > 1000) return {{"error", "uses must be 1 to 1000"}};
    if (label.size() > 200) return {{"error", "label: at most 200 characters"}};
    std::lock_guard<std::recursive_mutex> l(m_);
    unsigned char secret[16], id[4];
    random_(secret, sizeof secret);
    random_(id, sizeof id);
    const int64_t now = now_();
    json g = {{"id", hex(id, sizeof id)}, {"code", hex(secret, sizeof secret)}, {"label", label},
              {"createdMs", now}, {"expiresMs", now + validDays * kDayMs}, {"uses", uses},
              {"claims", json::array()}, {"revoked", false}};
    gifts_.push_back(g);
    save();
    g["state"] = "open";
    return {{"ok", true}, {"gift", g}};
}

json GiftBook::revoke(const std::string& id) {
    std::lock_guard<std::recursive_mutex> l(m_);
    for (auto& g : gifts_)
        if (g.value("id", std::string()) == id) { g["revoked"] = true; save(); return {{"ok", true}}; }
    return {{"error", "no gift " + id}};
}

json GiftBook::remove(const std::string& id) {
    std::lock_guard<std::recursive_mutex> l(m_);
    const int64_t now = now_();
    for (size_t i = 0; i < gifts_.size(); i++) {
        if (gifts_[i].value("id", std::string()) != id) continue;
        if (state(gifts_[i], now) == "open") return {{"error", "revoke the gift first; it can still be claimed"}};
        gifts_.erase(gifts_.begin() + (long)i);
        save();
        return {{"ok", true}};
    }
    return {{"error", "no gift " + id}};
}

json GiftBook::list() const {
    std::lock_guard<std::recursive_mutex> l(m_);
    const int64_t now = now_();
    json out = json::array();
    for (auto it = gifts_.rbegin(); it != gifts_.rend(); ++it) {
        json g = *it;
        g["state"] = state(g, now);
        out.push_back(g);
    }
    return out;
}

json GiftBook::counts() const {
    std::lock_guard<std::recursive_mutex> l(m_);
    const int64_t now = now_();
    json c = {{"open", 0}, {"spent", 0}, {"expired", 0}, {"revoked", 0}, {"claims", 0}};
    for (const auto& g : gifts_) {
        c[state(g, now)] = c[state(g, now)].get<int>() + 1;
        c["claims"] = c["claims"].get<int>() + (int)g["claims"].size();
    }
    return c;
}

json GiftBook::verify(const json& req) {
    if (!req.is_object()) return {{"error", "request: expected a JSON object"}};
    if (req.value("auth_type", std::string()) != authType) return {{"error", "auth_type: this gifter verifies " + authType}};
    if (!req.contains("action_hex") || !req["action_hex"].is_string() || !req.contains("payload_hex") || !req["payload_hex"].is_string())
        return {{"error", "request: action_hex and payload_hex are required strings"}};
    const std::string action = stripHex(req["action_hex"].get<std::string>());
    if (action.size() != 64 || !isHex(action)) return {{"ok", false}, {"reason", "action is not 32 bytes of hex"}};
    const std::string code = stripHex(req["payload_hex"].get<std::string>());
    if (code.size() != 32 || !isHex(code)) return {{"ok", false}, {"reason", "not a gift code"}};

    std::lock_guard<std::recursive_mutex> l(m_);
    if (paused) return {{"ok", false}, {"reason", "this gifter is paused"}};
    const int64_t now = now_();
    for (auto& g : gifts_) {
        // Compare in constant time; a code is a secret.
        const std::string mine = g.value("code", std::string());
        if (mine.size() != code.size() || sodium_memcmp(mine.data(), code.data(), code.size()) != 0) continue;
        const std::string id = g.value("id", std::string());
        // The same request again (the allocator retrying, or the recipient asking twice): the same
        // verdict. The allocator's nullifier store decides whether it registers again.
        for (const auto& c : g["claims"])
            if (c.value("action", std::string()) == action)
                return {{"ok", true}, {"identity", "gift:" + id}, {"scheme", "gift"}, {"nullifier", c.value("nullifier", std::string())}};
        const std::string st = state(g, now);
        if (st == "revoked") return {{"ok", false}, {"reason", "this gift was revoked"}};
        if (st == "expired") return {{"ok", false}, {"reason", "this gift has expired"}};
        if (st == "spent") return {{"ok", false}, {"reason", "this gift has already been claimed"}};
        const size_t use = g["claims"].size();
        const std::string nullifier = sha256Hex(code + ":" + std::to_string(use));
        g["claims"].push_back({{"action", action}, {"nullifier", nullifier}, {"atMs", now}});
        save();
        std::fprintf(stderr, "[gifter] gift %s claimed (use %zu of %lld)\n", id.c_str(), use + 1, (long long)g.value("uses", 1));
        return {{"ok", true}, {"identity", "gift:" + id}, {"scheme", "gift"}, {"nullifier", nullifier}};
    }
    return {{"ok", false}, {"reason", "unknown gift code"}};
}

void GiftBook::setPaused(bool on) {
    std::lock_guard<std::recursive_mutex> l(m_);
    paused = on;
    save();
}

void GiftBook::noteGrant(const std::string& nullifier, const json& info) {
    std::lock_guard<std::recursive_mutex> l(m_);
    for (auto& g : gifts_)
        for (auto& c : g["claims"])
            if (c.value("nullifier", std::string()) == nullifier) { c["grant"] = info; save(); return; }
}

// logos-rln-gift:1?t=<auth type>&k=<code>[&rate=<n>][&r=<registry>&c=<config>][&p=<peer>&a=<multiaddr>]
// Short on purpose (it goes in a chat message and a QR code): the default registry and rate are left out.
std::string GiftLink::encode() const {
    std::string s = "logos-rln-gift:1?t=" + urlEncode(authType) + "&k=" + code;
    if (rate != 100) s += "&rate=" + std::to_string(rate);
    if (registry != kDefaultRegistry || config != kDefaultConfig) s += "&r=" + urlEncode(registry) + "&c=" + urlEncode(config);
    if (!peer.empty() && !addr.empty()) s += "&p=" + urlEncode(peer) + "&a=" + urlEncode(addr);
    return s;
}

bool GiftLink::decode(const std::string& in, GiftLink& o, std::string& why) {
    // Tolerate what chat and copy-paste do to a link: surrounding text, spaces, a trailing period.
    const std::string prefix = "logos-rln-gift:1?";
    const size_t at = in.find(prefix);
    if (at == std::string::npos) { why = "not a gift link (it starts with logos-rln-gift:1?)"; return false; }
    std::string s = in.substr(at + prefix.size());
    const size_t end = s.find_first_of(" \t\r\n\"'<>");
    if (end != std::string::npos) s = s.substr(0, end);
    while (!s.empty() && (s.back() == '.' || s.back() == ',' || s.back() == ')')) s.pop_back();
    o = GiftLink{};
    o.registry = kDefaultRegistry;
    o.config = kDefaultConfig;
    size_t i = 0;
    while (i <= s.size()) {
        size_t amp = s.find('&', i);
        if (amp == std::string::npos) amp = s.size();
        const std::string kv = s.substr(i, amp - i);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            const std::string k = kv.substr(0, eq), v = urlDecode(kv.substr(eq + 1));
            if (k == "r") o.registry = v;
            else if (k == "c") o.config = v;
            else if (k == "t") o.authType = lower(v);
            else if (k == "p") o.peer = v;
            else if (k == "a") o.addr = v;
            else if (k == "k") o.code = lower(v);
            else if (k == "rate") { try { o.rate = std::stoll(v); } catch (...) { o.rate = 0; } }
        }
        i = amp + 1;
    }
    if (o.registry.rfind("logos:", 0) != 0) { why = "the link names no registry"; return false; }
    if (o.config.empty() || o.authType.rfind("gift-", 0) != 0 || o.authType.size() < 6 || o.authType.size() > 40 ||
        !std::all_of(o.authType.begin(), o.authType.end(), [](unsigned char ch) { return std::islower(ch) || std::isdigit(ch) || ch == '-'; })) {
        why = "the link names no gifter"; return false;
    }
    if (o.peer.empty() != o.addr.empty() || (!o.addr.empty() && o.addr[0] != '/')) { o.peer.clear(); o.addr.clear(); }
    if (o.code.size() != 32 || !isHex(o.code)) { why = "the link's code is damaged"; return false; }
    if (o.rate < 1 || o.rate > 100000) { why = "the link's rate is damaged"; return false; }
    return true;
}

}  // namespace gifter
