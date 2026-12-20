#include "bdhke.h"

#include <sodium.h>
#include <cstring>

namespace bdhke {

namespace {
const char kH2C[] = "rln-mint-v1/hash-to-curve";
const char kDleq[] = "rln-mint-v1/dleq";

// e = H(K ‖ B_ ‖ C_ ‖ R1 ‖ R2) mod L, with G fixed by the domain tag.
Scalar challenge(const Point& K, const Point& B_, const Point& C_, const Point& R1, const Point& R2) {
    crypto_hash_sha512_state st;
    crypto_hash_sha512_init(&st);
    crypto_hash_sha512_update(&st, reinterpret_cast<const unsigned char*>(kDleq), sizeof kDleq - 1);
    for (const Point* p : {&K, &B_, &C_, &R1, &R2}) crypto_hash_sha512_update(&st, p->data(), p->size());
    unsigned char h[64];
    crypto_hash_sha512_final(&st, h);
    Scalar e{};
    crypto_core_ristretto255_scalar_reduce(e.data(), h);
    return e;
}
}  // namespace

bool validPoint(const unsigned char* p) {
    return crypto_core_ristretto255_is_valid_point(p) == 1 && sodium_is_zero(p, 32) == 0;
}

bool validScalar(const unsigned char* s) {
    unsigned char wide[64] = {0};
    std::memcpy(wide, s, 32);
    unsigned char red[32];
    crypto_core_ristretto255_scalar_reduce(red, wide);
    return sodium_memcmp(red, s, 32) == 0 && sodium_is_zero(s, 32) == 0;
}

Scalar randomScalar() {
    Scalar s{};
    do crypto_core_ristretto255_scalar_random(s.data()); while (sodium_is_zero(s.data(), 32));
    return s;
}

bool publicKey(const Scalar& k, Point& K) {
    if (!validScalar(k.data())) return false;
    return crypto_scalarmult_ristretto255_base(K.data(), k.data()) == 0;
}

Point hashToCurve(const Secret& x) {
    crypto_hash_sha512_state st;
    crypto_hash_sha512_init(&st);
    crypto_hash_sha512_update(&st, reinterpret_cast<const unsigned char*>(kH2C), sizeof kH2C - 1);
    crypto_hash_sha512_update(&st, x.data(), x.size());
    unsigned char h[64];
    crypto_hash_sha512_final(&st, h);
    Point Y{};
    crypto_core_ristretto255_from_hash(Y.data(), h);
    return Y;
}

bool blind(const Secret& x, Scalar& r, Point& B_) {
    const Point Y = hashToCurve(x);
    if (!validPoint(Y.data())) return false;
    r = randomScalar();
    Point rG{};
    if (crypto_scalarmult_ristretto255_base(rG.data(), r.data()) != 0) return false;
    if (crypto_core_ristretto255_add(B_.data(), Y.data(), rG.data()) != 0) return false;
    return validPoint(B_.data());
}

bool sign(const Scalar& k, const Point& K, const Point& B_, Point& C_, Dleq& proof) {
    if (!validScalar(k.data()) || !validPoint(B_.data()) || !validPoint(K.data())) return false;
    if (crypto_scalarmult_ristretto255(C_.data(), k.data(), B_.data()) != 0) return false;
    Scalar t = randomScalar();
    Point R1{}, R2{};
    bool ok = crypto_scalarmult_ristretto255_base(R1.data(), t.data()) == 0 &&
              crypto_scalarmult_ristretto255(R2.data(), t.data(), B_.data()) == 0;
    if (ok) {
        proof.e = challenge(K, B_, C_, R1, R2);
        Scalar ek{};
        crypto_core_ristretto255_scalar_mul(ek.data(), proof.e.data(), k.data());
        crypto_core_ristretto255_scalar_add(proof.s.data(), t.data(), ek.data());   // s = t + e·k
        sodium_memzero(ek.data(), ek.size());
    }
    sodium_memzero(t.data(), t.size());
    return ok;
}

bool verifyDleq(const Point& K, const Point& B_, const Point& C_, const Dleq& proof) {
    if (!validPoint(K.data()) || !validPoint(B_.data()) || !validPoint(C_.data())) return false;
    if (!validScalar(proof.e.data()) || !validScalar(proof.s.data())) return false;
    // R1 = s·G − e·K, R2 = s·B_ − e·C_; the proof holds when e == H(K, B_, C_, R1, R2).
    Point sG{}, eK{}, sB{}, eC{}, R1{}, R2{};
    if (crypto_scalarmult_ristretto255_base(sG.data(), proof.s.data()) != 0) return false;
    if (crypto_scalarmult_ristretto255(eK.data(), proof.e.data(), K.data()) != 0) return false;
    if (crypto_scalarmult_ristretto255(sB.data(), proof.s.data(), B_.data()) != 0) return false;
    if (crypto_scalarmult_ristretto255(eC.data(), proof.e.data(), C_.data()) != 0) return false;
    if (crypto_core_ristretto255_sub(R1.data(), sG.data(), eK.data()) != 0) return false;
    if (crypto_core_ristretto255_sub(R2.data(), sB.data(), eC.data()) != 0) return false;
    const Scalar e = challenge(K, B_, C_, R1, R2);
    return sodium_memcmp(e.data(), proof.e.data(), 32) == 0;
}

bool unblind(const Point& C_, const Scalar& r, const Point& K, Point& C) {
    if (!validPoint(C_.data()) || !validPoint(K.data()) || !validScalar(r.data())) return false;
    Point rK{};
    if (crypto_scalarmult_ristretto255(rK.data(), r.data(), K.data()) != 0) return false;
    if (crypto_core_ristretto255_sub(C.data(), C_.data(), rK.data()) != 0) return false;
    return validPoint(C.data());
}

bool verifyToken(const Scalar& k, const Secret& x, const Point& C) {
    if (!validPoint(C.data())) return false;
    const Point Y = hashToCurve(x);
    Point kY{};
    if (crypto_scalarmult_ristretto255(kY.data(), k.data(), Y.data()) != 0) return false;
    return sodium_memcmp(kY.data(), C.data(), 32) == 0;
}

std::string hex(const unsigned char* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string o;
    o.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { o += d[p[i] >> 4]; o += d[p[i] & 15]; }
    return o;
}

bool fromHex(const std::string& h, unsigned char* out, size_t n) {
    std::string s = h;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    if (s.size() != n * 2) return false;
    size_t got = 0;
    return sodium_hex2bin(out, n, s.data(), s.size(), nullptr, &got, nullptr) == 0 && got == n;
}

std::string b64(const unsigned char* p, size_t n) {
    std::string o(sodium_base64_ENCODED_LEN(n, sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(o.data(), o.size(), p, n, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    o.resize(std::strlen(o.c_str()));
    return o;
}

std::string b64(const std::string& bytes) { return b64(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()); }

bool fromB64(const std::string& s, unsigned char* out, size_t n) {
    size_t got = 0;
    return sodium_base642bin(out, n, s.data(), s.size(), nullptr, &got, nullptr, sodium_base64_VARIANT_URLSAFE_NO_PADDING) == 0 && got == n;
}

bool fromB64(const std::string& s, std::string& bytes) {
    if (s.size() > 90000) return false;
    std::string buf(s.size(), '\0');
    size_t got = 0;
    if (sodium_base642bin(reinterpret_cast<unsigned char*>(buf.data()), buf.size(), s.data(), s.size(), nullptr, &got, nullptr,
                          sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0)
        return false;
    buf.resize(got);
    bytes = std::move(buf);
    return true;
}

}  // namespace bdhke
