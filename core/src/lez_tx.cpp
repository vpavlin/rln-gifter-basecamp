#include "lez_tx.h"

#include <sodium.h>
#include <cstring>
#include <vector>

namespace leztx {

namespace {

struct Reader {
    const unsigned char* p;
    size_t n, o = 0;
    bool bad = false;
    Reader(const std::string& s, size_t at = 0) : p(reinterpret_cast<const unsigned char*>(s.data())), n(s.size()), o(at) {}
    bool need(size_t k) {
        if (bad || k > n - o || o > n) { bad = true; return false; }
        return true;
    }
    void skip(size_t k) { if (need(k)) o += k; }
    // a count of k-byte items, bounded so a damaged length can't overflow
    void skipN(uint32_t count, size_t each) {
        if (each && count > (n - o) / each) { bad = true; return; }
        skip((size_t)count * each);
    }
    uint8_t u8() { if (!need(1)) return 0; return p[o++]; }
    uint32_t u32() {
        if (!need(4)) return 0;
        uint32_t v = (uint32_t)p[o] | (uint32_t)p[o + 1] << 8 | (uint32_t)p[o + 2] << 16 | (uint32_t)p[o + 3] << 24;
        o += 4;
        return v;
    }
    uint64_t u64() {
        if (!need(8)) return 0;
        uint64_t v = 0;
        for (int i = 7; i >= 0; i--) v = v << 8 | p[o + i];
        o += 8;
        return v;
    }
    void bytes(unsigned char* out, size_t k) { if (need(k)) { std::memcpy(out, p + o, k); o += k; } }
};

struct PublicTx {
    Id rootAccount{}, rootProgram{};
    std::string message;
};

// Reads one Public transaction body (after its tag). false when it doesn't parse.
bool readPublic(Reader& r, PublicTx* out) {
    r.skipN(r.u32(), 65);   // actors: Actor + Authority
    r.skipN(r.u32(), 32);   // authorized accounts
    r.skipN(r.u32(), 8);    // promotions
    r.skipN(r.u32(), 64);   // private signers
    PublicTx t;
    r.bytes(t.rootAccount.data(), 32);
    r.bytes(t.rootProgram.data(), 32);
    const uint32_t ml = r.u32();
    if (r.need(ml)) { t.message.assign(reinterpret_cast<const char*>(r.p + r.o), ml); r.o += ml; }
    r.skipN(r.u32(), 48);   // nonces
    const uint8_t hasFee = r.u8();
    if (hasFee == 1) r.skip(64); else if (hasFee != 0) r.bad = true;
    for (uint32_t i = 0, c = r.u32(); i < c && !r.bad; i++) {
        const uint8_t tag = r.u8();
        if (tag == 0) r.skip(33); else if (tag == 1) r.skip(64); else r.bad = true;
    }
    for (uint32_t i = 0, c = r.u32(); i < c && !r.bad; i++) {
        r.skipN(r.u32(), 1);
        r.skip(33);
    }
    if (r.bad) return false;
    if (out) *out = t;
    return true;
}

const char* kB58 = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

}  // namespace

Transfer readTransfer(const std::string& tx) {
    Transfer t;
    Reader r(tx);
    if (r.u8() != 0 || r.bad) { t.why = "not a public transaction"; return t; }
    PublicTx p;
    if (!readPublic(r, &p) || r.o != r.n) { t.why = "the transaction doesn't parse (not LEZ v0.4.1?)"; return t; }
    static const Id zero{};
    if (p.rootProgram != zero) { t.why = "not a native token transfer"; return t; }
    if (p.message.size() != 49 || p.message[0] != 0) { t.why = "not a native token transfer"; return t; }
    const auto* m = reinterpret_cast<const unsigned char*>(p.message.data());
    t.from = p.rootAccount;
    std::memcpy(t.to.data(), m + 1, 32);
    uint64_t lo = 0, hi = 0;
    for (int i = 7; i >= 0; i--) lo = lo << 8 | m[33 + i];
    for (int i = 7; i >= 0; i--) hi = hi << 8 | m[41 + i];
    t.amount = hi ? UINT64_MAX : lo;
    t.ok = true;
    return t;
}

Inclusion readInclusion(const std::string& block, const std::string& tx) {
    Inclusion in;
    if (tx.empty() || block.size() < 85) { in.why = "empty block or transaction"; return in; }
    in.found = block.find(tx) != std::string::npos;
    if (!in.found) { in.why = "the transaction is not in that block"; return in; }
    Reader r(block, 72);
    in.timestampMs = (int64_t)r.u64();
    const uint32_t count = r.u32();
    in.status = (unsigned char)block.back();
    // Walk the transactions while they are public; a privacy-preserving one stops the walk.
    long index = -1;
    bool walked = true;
    for (uint32_t i = 0; i < count; i++) {
        const size_t start = r.o;
        if (r.u8() != 0 || r.bad || !readPublic(r, nullptr)) { walked = false; break; }
        if (index < 0 && r.o - start == tx.size() && std::memcmp(block.data() + start, tx.data(), tx.size()) == 0) index = (long)i;
    }
    // Then the receipts: u32 count, count × 65 bytes, the status byte, the end.
    size_t nrec = 0, recStart = 0;
    if (walked) {
        nrec = r.u32();
        recStart = r.o;
        if (r.bad || nrec > count || recStart + nrec * 65 + 1 != block.size()) { in.why = "the block's receipts don't parse"; return in; }
    } else {
        // Unknown where the transactions end: find the receipts from the end (largest count that fits).
        bool located = false;
        for (size_t k = count; k + 1 > 0 && !located; k--) {
            const size_t tail = 1 + k * 65 + 4;
            if (tail > block.size()) continue;
            Reader rr(block, block.size() - tail);
            if (rr.u32() != k) continue;
            bool flags = true;
            for (size_t i = 0; i < k; i++) flags = flags && (unsigned char)block[block.size() - 1 - k * 65 + i * 65] <= 1;
            if (flags) { nrec = k; recStart = block.size() - 1 - k * 65; located = true; }
            if (k == 0) break;
        }
        if (!located) { in.why = "the block's receipts don't parse"; return in; }
    }
    auto receiptOk = [&](size_t i) { return block[recStart + i * 65] == 1; };
    if (walked && index >= 0) {
        in.parsed = true;
        if ((size_t)index >= nrec) { in.why = "the transaction has no receipt (a system transaction?)"; return in; }
        in.success = receiptOk((size_t)index);
        if (!in.success) in.why = "the transaction reverted (it paid its fee, the transfer didn't happen)";
        return in;
    }
    // Its index is unknown (a privacy-preserving transaction in the block). Accept only a block in
    // which every user transaction succeeded.
    in.success = nrec > 0;
    for (size_t i = 0; i < nrec; i++) in.success = in.success && receiptOk(i);
    if (!in.success) in.why = "can't tell this transaction's receipt and some transaction in its block reverted";
    return in;
}

std::string txHash(const std::string& tx) {
    if (tx.empty()) return "";
    unsigned char h[32];
    crypto_hash_sha256(h, reinterpret_cast<const unsigned char*>(tx.data()) + 1, tx.size() - 1);
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : h) { o += d[c >> 4]; o += d[c & 15]; }
    return o;
}

bool parseAccount(const std::string& in, Id& out) {
    std::string s = in;
    if (s.rfind("Public/", 0) == 0) s = s.substr(7);
    if (s.size() == 64 || (s.size() == 66 && s[0] == '0' && s[1] == 'x')) {
        if (s.size() == 66) s = s.substr(2);
        for (size_t i = 0; i < 32; i++) {
            auto v = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int a = v(s[2 * i]), b = v(s[2 * i + 1]);
            if (a < 0 || b < 0) return false;
            out[i] = (unsigned char)(a * 16 + b);
        }
        return true;
    }
    if (s.empty() || s.size() > 50) return false;
    std::vector<unsigned char> num;   // big-endian base-256
    size_t zeros = 0;
    while (zeros < s.size() && s[zeros] == '1') zeros++;
    for (char c : s) {
        const char* at = std::strchr(kB58, c);
        if (!at || c == 0) return false;
        int carry = (int)(at - kB58);
        for (auto it = num.rbegin(); it != num.rend(); ++it) {
            carry += 58 * (*it);
            *it = (unsigned char)(carry & 0xff);
            carry >>= 8;
        }
        while (carry) { num.insert(num.begin(), (unsigned char)(carry & 0xff)); carry >>= 8; }
    }
    if (zeros + num.size() != 32) return false;
    out.fill(0);
    std::memcpy(out.data() + zeros, num.data(), num.size());
    return true;
}

std::string base58(const Id& id) {
    std::vector<unsigned char> digits;   // little-endian base-58
    size_t zeros = 0;
    while (zeros < id.size() && id[zeros] == 0) zeros++;
    for (size_t i = zeros; i < id.size(); i++) {
        int carry = id[i];
        for (auto& d : digits) { carry += 256 * d; d = (unsigned char)(carry % 58); carry /= 58; }
        while (carry) { digits.push_back((unsigned char)(carry % 58)); carry /= 58; }
    }
    std::string s(zeros, '1');
    for (auto it = digits.rbegin(); it != digits.rend(); ++it) s += kB58[*it];
    return s;
}

}  // namespace leztx
