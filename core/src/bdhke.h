#pragma once
// Blind Diffie-Hellman key exchange (BDHKE, the Cashu / ecash scheme) on ristretto255, with a
// Chaum-Pedersen DLEQ proof. libsodium only; no module code, tested in test/mint_test.cpp.
//
//   mint key        k (scalar), K = k·G (published, part of a keyset)
//   token secret    x (32 random bytes), Y = hash_to_curve(x)
//   buyer blinds    B_ = Y + r·G             (r: random scalar, never leaves the buyer)
//   mint signs      C_ = k·B_, plus a DLEQ proof that log_G(K) == log_B_(C_)
//   buyer unblinds  C = C_ − r·K = k·Y       (after checking the proof: the mint used the PUBLISHED K,
//                                             so it can't tag a buyer with a key of their own)
//   mint checks     C == k·Y when (x, C) is spent; it never saw x, Y or C before.
//
// All points are 32-byte canonical ristretto255 encodings; the identity is refused everywhere.

#include <array>
#include <cstddef>
#include <string>

namespace bdhke {

using Point = std::array<unsigned char, 32>;
using Scalar = std::array<unsigned char, 32>;
using Secret = std::array<unsigned char, 32>;   // x

struct Dleq {
    Scalar e{}, s{};
};

// A canonical encoding of a ristretto255 point that is not the identity.
bool validPoint(const unsigned char* p);
// A canonical scalar (< L) that is not zero.
bool validScalar(const unsigned char* s);

Scalar randomScalar();
// K = k·G. false for a bad k.
bool publicKey(const Scalar& k, Point& K);
// Y = from_hash(SHA-512("rln-mint-v1/hash-to-curve" ‖ x)).
Point hashToCurve(const Secret& x);

// Buyer: B_ = Y + r·G. r is drawn here.
bool blind(const Secret& x, Scalar& r, Point& B_);
// Mint: C_ = k·B_ and its proof. false for a bad B_ (not a point, the identity).
bool sign(const Scalar& k, const Point& K, const Point& B_, Point& C_, Dleq& proof);
// Buyer: does the proof show C_ = k·B_ for the k behind K?
bool verifyDleq(const Point& K, const Point& B_, const Point& C_, const Dleq& proof);
// Buyer: C = C_ − r·K.
bool unblind(const Point& C_, const Scalar& r, const Point& K, Point& C);
// Mint: is C == k·Y(x)? Constant-time compare.
bool verifyToken(const Scalar& k, const Secret& x, const Point& C);

std::string hex(const unsigned char* p, size_t n);
template <size_t N> std::string hex(const std::array<unsigned char, N>& a) { return hex(a.data(), N); }
bool fromHex(const std::string& h, unsigned char* out, size_t n);
template <size_t N> bool fromHex(const std::string& h, std::array<unsigned char, N>& a) { return fromHex(h, a.data(), N); }
// URL-safe base64 without padding (links and blobs).
std::string b64(const unsigned char* p, size_t n);
template <size_t N> std::string b64(const std::array<unsigned char, N>& a) { return b64(a.data(), N); }
std::string b64(const std::string& bytes);
bool fromB64(const std::string& s, unsigned char* out, size_t n);
template <size_t N> bool fromB64(const std::string& s, std::array<unsigned char, N>& a) { return fromB64(s, a.data(), N); }
bool fromB64(const std::string& s, std::string& bytes);   // any length (max 64 KiB)

}  // namespace bdhke
