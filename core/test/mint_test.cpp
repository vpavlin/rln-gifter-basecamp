// Tests for mint mode: BDHKE + DLEQ, the mint book, the token wallet, the token link, and reading a
// LEZ transfer (fixtures captured from the testnet). No Qt, no Logos SDK. Run: test/run.sh
#include "bdhke.h"
#include "lez_tx.h"
#include "mint_book.h"

#include <sodium.h>
#include <sys/stat.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace bdhke;
using mint::json;
using mint::MintBook;
using mint::TokenLink;
using mint::TokenWallet;

static int failures = 0;
#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) { std::fprintf(stderr, "FAIL %s (line %d)\n", what, __LINE__); failures++; } \
        else std::printf("ok   %s\n", what);                                                       \
    } while (0)

static int64_t clockMs = 1'800'000'000'000;
static const int64_t kMin = 60000;
static void rnd(unsigned char* p, size_t n) { randombytes_buf(p, n); }
static int64_t now() { return clockMs; }

static std::string readB64File(const std::string& path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    std::string out(s.size(), '\0');
    size_t got = 0;
    if (sodium_base642bin(reinterpret_cast<unsigned char*>(out.data()), out.size(), s.data(), s.size(), nullptr, &got, nullptr,
                          sodium_base64_VARIANT_ORIGINAL) != 0)
        return "";
    out.resize(got);
    return out;
}

static json paid(const json& q) { return {{"ok", true}, {"to", q["payTo"]}, {"amount", q["amount"]}, {"blockTimeMs", clockMs}}; }

static json claim(MintBook& m, const std::string& link, const std::string& action) {
    TokenLink t;
    std::string why;
    if (!TokenLink::decode(link, t, why)) return {{"error", why}};
    return m.verify({{"auth_type", t.authType}, {"payload_hex", t.payloadHex()}, {"domain", "rln-membership"}, {"action_hex", action}});
}

// Buy n tokens from m into w: prepare, quote, (pretend) pay, issue, finish. -> the token links.
static std::vector<std::string> buy(MintBook& m, TokenWallet& w, const std::string& ks, int n, const std::string& tx) {
    std::vector<std::string> links;
    json p = w.prepare(m.info(), ks, n);
    if (!p.value("ok", false)) { std::fprintf(stderr, "prepare: %s\n", p.dump().c_str()); return links; }
    json q = m.quote(ks, n)["quote"];
    json is = m.issue(q["quoteId"], tx, p["request"], paid(q));
    if (!is.value("ok", false)) { std::fprintf(stderr, "issue: %s\n", is.dump().c_str()); return links; }
    json f = w.finish(is["signed"]);
    if (!f.value("ok", false)) { std::fprintf(stderr, "finish: %s\n", f.dump().c_str()); return links; }
    for (const auto& id : f["tokens"]) links.push_back(w.exportLink(id)["link"]);
    return links;
}

static std::string txh(int i) { char b[65]; std::snprintf(b, sizeof b, "%064x", i); return b; }

int main(int argc, char** argv) {
    if (sodium_init() < 0) return 2;
    const std::string dir = argc > 1 ? argv[1] : "/tmp";
    const std::string fixtures = argc > 2 ? argv[2] : "test/fixtures";
    const std::string A1(64, 'a'), A2(64, 'b');

    // ---- BDHKE + DLEQ ----
    {
        Scalar k = randomScalar();
        Point K{};
        CHECK(publicKey(k, K), "a key pair");
        Secret x{};
        randombytes_buf(x.data(), x.size());
        Scalar r{};
        Point B_{}, C_{}, C{};
        Dleq pr;
        CHECK(blind(x, r, B_), "blinding");
        CHECK(sign(k, K, B_, C_, pr), "signing a blinded point");
        CHECK(verifyDleq(K, B_, C_, pr), "the DLEQ proof verifies");
        CHECK(unblind(C_, r, K, C), "unblinding");
        CHECK(verifyToken(k, x, C), "BDHKE round trip: C == k·Y");
        Secret x2 = x;
        x2[0] ^= 1;
        CHECK(!verifyToken(k, x2, C), "another secret doesn't verify");
        Point Cbad = C_;
        CHECK(!verifyToken(k, x, C_), "the blinded signature itself is not a token");
        (void)Cbad;
        Dleq t1 = pr;
        t1.e[0] ^= 1;
        Dleq t2 = pr;
        t2.s[3] ^= 0x10;
        CHECK(!verifyDleq(K, B_, C_, t1) && !verifyDleq(K, B_, C_, t2), "a tampered proof is refused");
        Point Y = hashToCurve(x);
        CHECK(!verifyDleq(K, Y, C_, pr), "a proof for another point is refused");

        // A mint that signs with a key other than the published one (to tag this buyer) is caught.
        Scalar k2 = randomScalar();
        Point K2{}, C2{};
        publicKey(k2, K2);
        Dleq pr2;
        CHECK(sign(k2, K2, B_, C2, pr2) && verifyDleq(K2, B_, C2, pr2), "a second key signs fine on its own");
        CHECK(!verifyDleq(K, B_, C2, pr2), "wrong key: the proof against the PUBLISHED key fails");
        Dleq pr3;
        CHECK(sign(k2, K, B_, C2, pr3) && !verifyDleq(K, B_, C2, pr3), "wrong key claiming the published K: refused");

        Point zero{};
        Point ff;
        ff.fill(0xff);
        Point neg = B_;
        neg[0] |= 1;   // a "negative" field element: not a canonical ristretto255 encoding
        CHECK(!validPoint(zero.data()), "the identity is refused");
        CHECK(!validPoint(ff.data()), "a non-canonical encoding is refused");
        CHECK(!validPoint(neg.data()), "a negative encoding is refused");
        CHECK(!sign(k, K, zero, C_, pr) && !sign(k, K, ff, C_, pr), "the mint won't sign a bad point");
        CHECK(!verifyDleq(K, B_, zero, pr), "a proof over the identity is refused");
        Scalar big;
        big.fill(0xff);
        CHECK(!validScalar(big.data()) && !validScalar(Scalar{}.data()), "non-canonical and zero scalars are refused");
    }

    // ---- the mint: purchase, claim, double spend, windows, refund, swap ----
    {
        MintBook m("", rnd, now);
        m.authType = "mint-test";
        TokenWallet w("", rnd, now);
        CHECK(m.createKeyset({{"price", 0}}).contains("error") && m.createKeyset({{"price", 5}, {"rate", 50}, {"claimMinutes", 5}}).contains("error"),
              "bad keyset terms are refused");
        json ks = m.createKeyset({{"price", 80'000'000}, {"rate", 100}, {"claimMinutes", 10}, {"refundMinutes", 10}, {"refundFee", 5'000'000}});
        CHECK(ks.value("ok", false), "a keyset");
        const std::string id = ks["keyset"]["id"];
        CHECK(!ks["keyset"].contains("k"), "the keyset's public part has no secret key");
        CHECK(m.quote(id, 1).contains("error"), "no quote without a payment account");
        m.setPayTo("Dif4y7UTXaUyLXNGZHnAtdHZ46nuri1BZ965RAfuEGe6");

        json p = w.prepare(m.info(), id, 3);
        CHECK(p.value("ok", false) && p["price"] == "240000000", "a request for 3 tokens costs 3 prices");
        json q = m.quote(id, 3)["quote"];
        const int64_t amt = std::stoll(q["amount"].get<std::string>());
        CHECK(amt > 240000000 && amt < 240100000 && q["payTo"] == "Dif4y7UTXaUyLXNGZHnAtdHZ46nuri1BZ965RAfuEGe6", "a quote: 3 prices plus a small tag");
        CHECK(m.quote(id, 3)["quote"]["amount"] != q["amount"], "another open quote gets another tag");
        CHECK(m.issue(q["quoteId"], txh(1), p["request"], {{"ok", false}, {"reason", "not on chain"}}).contains("error"), "no tokens without payment");
        json other = w.prepare(m.info(), id, 2);
        CHECK(m.issue(q["quoteId"], txh(1), other["request"], paid(q)).contains("error"), "a request for another count than the quote is refused");
        json wrongTo = paid(q);
        wrongTo["to"] = "9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58";
        CHECK(m.issue(q["quoteId"], txh(1), p["request"], wrongTo).contains("error"), "a payment to another account is refused");
        json wrongAmt = paid(q);
        wrongAmt["amount"] = "240000000";
        CHECK(m.issue(q["quoteId"], txh(1), p["request"], wrongAmt).contains("error"), "a payment of another amount (someone else's) is refused");
        json old = paid(q);
        old["blockTimeMs"] = clockMs - 3600000;
        CHECK(m.issue(q["quoteId"], txh(1), p["request"], old)["error"] == "the payment is older than the quote", "a payment older than the quote is refused");
        json is = m.issue(q["quoteId"], txh(1), p["request"], paid(q));
        CHECK(is.value("ok", false), "a paid quote is issued");
        CHECK(m.issue(q["quoteId"], txh(2), p["request"], paid(q)).contains("error"), "one quote, one issue");
        json q2 = m.quote(id, 2)["quote"];
        CHECK(m.issue(q2["quoteId"], txh(1), other["request"], paid(q2))["error"] == "this payment has already been used for tokens",
              "a payment can't be used twice");

        // Privacy: after issuing, the mint's state holds nothing from the request or its answer.
        const std::string stateAfterIssue = m.dumpState().dump();
        json f = w.finish(is["signed"]);
        CHECK(f.value("ok", false) && f["tokens"].size() == 3, "the buyer checks the proofs and keeps 3 tokens");
        std::vector<std::string> links;
        for (const auto& t : f["tokens"]) links.push_back(w.exportLink(t)["link"]);
        {
            json req;
            const std::string reqRaw = p["request"].get<std::string>().substr(13);
            std::string raw;
            fromB64(reqRaw, raw);
            req = json::parse(raw);
            std::string sigRaw;
            fromB64(is["signed"].get<std::string>().substr(13), sigRaw);
            json sig = json::parse(sigRaw);
            bool clean = true;
            std::vector<std::string> secrets;
            for (const auto& b : req["B"]) secrets.push_back(b);
            for (const auto& s : sig["sigs"]) secrets.push_back(s["c"]);
            for (const auto& l : links) {
                TokenLink t;
                std::string why;
                TokenLink::decode(l, t, why);
                secrets.push_back(b64(t.x));
                secrets.push_back(hex(t.x));
                secrets.push_back(b64(t.C));
                secrets.push_back(hex(t.C));
                Point Y = hashToCurve(t.x);
                secrets.push_back(b64(Y));
                secrets.push_back(hex(Y));
                secrets.push_back(mint::MintBook::sha256Hex(std::string(reinterpret_cast<const char*>(t.x.data()), 32)));   // the claim nullifier
            }
            for (const auto& s : sig["sigs"]) {
                Point c{};
                fromB64(s["c"].get<std::string>(), c);
                secrets.push_back(hex(c));
            }
            for (const auto& b : req["B"]) {
                Point c{};
                fromB64(b.get<std::string>(), c);
                secrets.push_back(hex(c));
            }
            for (const auto& s : secrets) clean = clean && stateAfterIssue.find(s) == std::string::npos;
            CHECK(clean, "PRIVACY: after issuing, the mint's state has no x, Y, B_, C_, C or nullifier");
            CHECK(stateAfterIssue.find(req.value("ref", std::string("?"))) == std::string::npos, "PRIVACY: the request's ref isn't kept either");
            json q0 = m.dumpState()["quotes"][0];
            std::string keys;
            for (auto it = q0.begin(); it != q0.end(); ++it) keys += it.key() + ",";
            CHECK(keys == "amount,createdMs,expiresMs,issuedMs,keyset,n,payTo,quoteId,state,tag,txHash,", "PRIVACY: an issue record is quote + payment only");
        }

        json v1 = claim(m, links[0], A1);
        CHECK(v1["ok"] == true && v1["scheme"] == "rln-mint-bdhke" && v1["identity"] == id, "a token is accepted");
        CHECK(claim(m, links[0], A1)["nullifier"] == v1["nullifier"], "the same claim again gets the same verdict");
        CHECK(claim(m, links[0], A2)["reason"] == "this token has already been claimed", "double spend: refused");
        {
            // PRIVACY: the claim record is SHA-256(x) and the claim's action; nothing issued matches it.
            const json st = m.dumpState();
            bool linked = false;
            for (const auto& qq : st["quotes"]) {
                const std::string s = qq.dump();
                linked = linked || s.find(v1["nullifier"].get<std::string>()) != std::string::npos;
            }
            CHECK(!linked && st["spent"][0]["nf"] == v1["nullifier"], "PRIVACY: the claim's nullifier matches no issue record");
        }
        CHECK(m.refund(links[1], "9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58")["error"] == "refunds for this keyset open when its claim period ends",
              "no refund during the claim period");
        TokenLink bad;
        std::string why;
        TokenLink::decode(links[1], bad, why);
        bad.C = hashToCurve(bad.x);
        CHECK(claim(m, bad.encode(), A2)["reason"] == "not a valid mint token", "a forged token is refused");
        CHECK(m.verify({{"auth_type", "mint-test"}, {"payload_hex", "abcd"}, {"action_hex", A1}})["reason"] == "not a mint token", "a short payload is refused");
        CHECK(m.verify({{"auth_type", "gift-x"}, {"payload_hex", ""}, {"action_hex", A1}}).contains("error"), "another auth type is an error");

        // swap: links[2] → a fresh token; the old one is then refused
        {
            json sp = w.swapPrepare(f["tokens"][2], json());
            CHECK(sp.value("ok", false), "a swap request");
            json sw = m.swap(sp["link"], sp["request"]);
            CHECK(sw.value("ok", false), "the mint swaps a valid token");
            json sf = w.finish(sw["signed"]);
            CHECK(sf.value("ok", false) && sf["tokens"].size() == 1, "the fresh token is kept");
            CHECK(w.exportLink(f["tokens"][2])["state"] == "swapped", "the old token is marked swapped in the wallet");
            CHECK(claim(m, links[2], A2)["reason"] == "this token was swapped for another", "the old token is refused after a swap");
            CHECK(m.swap(links[2], w.prepare(m.info(), id, 1)["request"])["error"] == "this token was swapped for another", "a swapped token can't be swapped again");
            const std::string fresh = w.exportLink(sf["tokens"][0])["link"];
            CHECK(fresh != links[2], "the fresh token is a different one");
            links[2] = fresh;

            // A bearer-link recipient cuts the giver out: imports the link and swaps it with the mint's info.
            TokenWallet r("", rnd, now);
            const json imp = r.importLink(fresh);
            CHECK(imp.value("ok", false) && r.list()[0].dump().find("unknown") != std::string::npos, "an imported token lists (its terms unknown)");
            CHECK(r.swapPrepare(imp["id"], json()).contains("error"), "an imported token can't be swapped without the mint's info");
            json info = m.info();
            info["keysets"][0]["price"] = 1;
            CHECK(r.swapPrepare(imp["id"], info).contains("error"), "nor with a keyset whose terms don't match its id");
            json rsp = r.swapPrepare(imp["id"], m.info());
            CHECK(rsp.value("ok", false), "the recipient's swap request");
            json rsw = m.swap(rsp["link"], rsp["request"]);
            CHECK(rsw.value("ok", false) && r.finish(rsw["signed"]).value("ok", false), "the recipient swaps it for a token the giver never saw");
            CHECK(r.list()[0]["state"] == "swapped" && r.list()[1]["state"] == "held" && r.list()[1].contains("price"), "the recipient's wallet: old swapped, new held");
            CHECK(claim(m, fresh, A2)["reason"] == "this token was swapped for another", "the giver's copy of the link is now refused");
            links[2] = r.exportLink("1")["link"];
        }

        // past the claim period
        clockMs += 10 * kMin;
        CHECK(claim(m, links[1], A2)["reason"] == "this token's claim period has ended", "no claim after the claim period");
        CHECK(m.quote(id, 1).contains("error"), "no sales after the claim period");
        CHECK(m.swap(links[1], "x").contains("error"), "no swap after the claim period");
        CHECK(m.refund(links[0], "9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58")["error"] == "this token has already been claimed", "a claimed token can't be refunded");
        CHECK(m.refund(links[1], "not an account").contains("error"), "a refund needs a payout account");
        json rf = m.refund(links[1], "Public/9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58");
        CHECK(rf.value("ok", false) && rf["refund"]["amount"] == "75000000" && rf["refund"]["payout"] == "9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58",
              "refund in the refund window: price minus the refund fee, owed");
        CHECK(m.refund(links[1], "9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58")["error"] == "this token was refunded", "no second refund");
        CHECK(claim(m, links[1], A2)["ok"] == false, "a refunded token can't be claimed");
        json st = m.status(75'000'000);
        CHECK(st["keysets"][0]["sold"] == 3 && st["keysets"][0]["claimed"] == 1 && st["keysets"][0]["refunded"] == 1 &&
                  st["keysets"][0]["swapped"] == 2 && st["keysets"][0]["outstanding"] == 1 && st["keysets"][0]["phase"] == "refunding",
              "accounting: sold 3, claimed 1, refunded 1, swapped 2, outstanding 1");
        CHECK(st["refundsOwed"].size() == 1 && st["owedTotal"] == "75000000" && st["keysets"][0]["marginPerClaim"] == 5'000'000, "owed refunds and margin");
        CHECK(m.markRefundPaid(rf["refund"]["id"], txh(9)).value("ok", false) && m.status(0)["refundsOwed"].empty(), "an owed refund marked paid");

        clockMs += 10 * kMin;
        CHECK(m.refund(links[2], "9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58")["error"] == "the refund period for this keyset has ended", "no refund after the refund period");
        CHECK(m.info()["keysets"].empty(), "a closed keyset is no longer offered");
        clockMs -= 20 * kMin;
    }

    // ---- the buyer's checks ----
    {
        MintBook m("", rnd, now);
        m.authType = "mint-test";
        m.setPayTo("Dif4y7UTXaUyLXNGZHnAtdHZ46nuri1BZ965RAfuEGe6");
        TokenWallet w("", rnd, now);
        const std::string id = m.createKeyset({{"price", 1000}, {"claimMinutes", 60}})["keyset"]["id"];
        json info = m.info();
        info["keysets"][0]["price"] = 999;
        CHECK(w.prepare(info, id, 1).contains("error"), "a keyset whose terms don't match its id is refused");
        info = m.info();
        info["keysets"][0]["K"] = hex(hashToCurve(Secret{}));
        CHECK(w.prepare(info, id, 1).contains("error"), "a keyset whose key doesn't match its id is refused");

        // A mint answering with a different key than published: the buyer refuses the tokens.
        json p = w.prepare(m.info(), id, 1);
        std::string raw;
        fromB64(p["request"].get<std::string>().substr(13), raw);
        json req = json::parse(raw);
        Point B_{}, C_{};
        fromB64(req["B"][0].get<std::string>(), B_);
        Scalar k2 = randomScalar();
        Point K{};
        fromHex(m.info()["keysets"][0]["K"].get<std::string>(), K);
        Dleq pr;
        sign(k2, K, B_, C_, pr);
        json forged = {{"mint", "mint-test"}, {"keyset", id}, {"ref", req["ref"]}, {"sigs", json::array({{{"c", b64(C_)}, {"e", b64(pr.e)}, {"s", b64(pr.s)}}})}};
        json f = w.finish("rlnmint-sig1." + b64(forged.dump()));
        CHECK(f.contains("error") && w.list().empty(), "a tagging mint (another key) is caught by the DLEQ proof; nothing kept");

        // Claimer-made: the claimer prepares, the giver (who pays) only carries blobs, never sees x.
        TokenWallet claimer("", rnd, now);
        json cp = claimer.prepare(m.info(), id, 1);
        json q = m.quote(id, 1)["quote"];
        json is = m.issue(q["quoteId"], txh(3), cp["request"], paid(q));
        CHECK(w.finish(is["signed"]).contains("error"), "the giver can't finish the claimer's request");
        json cf = claimer.finish(is["signed"]);
        CHECK(cf.value("ok", false), "the claimer finishes its own request");
        CHECK(claim(m, claimer.exportLink("0")["link"], A1)["ok"] == true, "the claimer's token is accepted");
        CHECK(cp["request"].get<std::string>().find(claimer.exportLink("0")["link"].get<std::string>().substr(40, 20)) == std::string::npos,
              "the request blob doesn't carry the token");
    }

    // ---- persistence ----
    {
        const std::string mp = dir + "/mint_test_state.json", wp = dir + "/mint_test_wallet.json";
        std::remove(mp.c_str());
        std::remove(wp.c_str());
        std::string link, id;
        {
            MintBook m(mp, rnd, now);
            m.authType = "mint-test";
            m.setPayTo("Dif4y7UTXaUyLXNGZHnAtdHZ46nuri1BZ965RAfuEGe6");
            TokenWallet w(wp, rnd, now);
            id = m.createKeyset({{"price", 1000}, {"claimMinutes", 60}})["keyset"]["id"];
            auto links = buy(m, w, id, 2, txh(5));
            CHECK(links.size() == 2, "bought 2 tokens (persisted)");
            CHECK(claim(m, links[0], A1)["ok"] == true, "claimed one");
        }
        struct stat sb{};
        CHECK(::stat(mp.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0600, "the mint state is mode 0600");
        CHECK(::stat(wp.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0600, "the token wallet is mode 0600");
        MintBook m(mp, rnd, now);
        m.authType = "mint-test";
        TokenWallet w(wp, rnd, now);
        CHECK(w.list().size() == 2, "the wallet survives a restart");
        CHECK(claim(m, w.exportLink("0")["link"], A2)["reason"] == "this token has already been claimed", "the spent set survives a restart");
        CHECK(claim(m, w.exportLink("1")["link"], A2)["ok"] == true, "an unspent token is claimable after a restart");
        CHECK(m.status(0)["keysets"][0]["sold"] == 2 && m.status(0)["keysets"][0]["claimed"] == 2, "counters survive a restart");
        json q3 = m.quote(id, 1)["quote"];
        CHECK(m.issue(q3["quoteId"], txh(5), w.prepare(m.info(), id, 1)["request"], paid(q3))["error"] == "this payment has already been used for tokens",
              "the used payment survives a restart");
        std::remove(mp.c_str());
        std::remove(wp.c_str());
    }

    // ---- the token link ----
    {
        TokenLink l;
        l.authType = "mint-k3j9x2ab";
        l.keysetId = "0123456789abcdef";
        randombytes_buf(l.x.data(), 32);
        Scalar k = randomScalar();
        publicKey(k, l.C);
        l.peer = "16Uiu2HAkx4HRjCAN4HCWZyqXn7ZxnDGhxQhcpDuBhANBhx3VXP88";
        l.addr = "/ip4/128.140.55.128/tcp/9113";
        const std::string s = l.encode();
        TokenLink d;
        std::string why;
        CHECK(TokenLink::decode("Here: " + s + ". Enjoy", d, why) && d.x == l.x && d.C == l.C && d.keysetId == l.keysetId && d.peer == l.peer && d.addr == l.addr,
              "a token link round-trips (inside a chat message)");
        std::printf("     token link: %zu characters (%zu without the address hint)\n", s.size(), TokenLink{l.authType, l.keysetId, "", "", "", "", l.x, l.C, 100}.encode().size());
        CHECK(d.payloadHex().size() == 144, "the auth payload is 72 bytes");
        std::string broken = s;
        broken.replace(broken.find("&c=") + 3, 4, "AAAA");
        CHECK(!TokenLink::decode(broken, d, why), "a damaged token link is refused");
        CHECK(!TokenLink::decode("logos-rln-gift:1?t=gift-x&k=00", d, why), "a gift link is not a token link");
    }

    // ---- reading a LEZ transfer (captured from the testnet, block 24123) ----
    {
        const std::string tx = readB64File(fixtures + "/transfer_tx.b64"), rev = readB64File(fixtures + "/reverted_tx.b64");
        const std::string block = readB64File(fixtures + "/block_24123.b64"), other = readB64File(fixtures + "/block_24115.b64");
        CHECK(!tx.empty() && !block.empty() && !rev.empty() && !other.empty(), "fixtures load");
        leztx::Id dif4{}, oovy{};
        CHECK(leztx::parseAccount("Dif4y7UTXaUyLXNGZHnAtdHZ46nuri1BZ965RAfuEGe6", dif4) &&
                  hex(dif4.data(), 32) == "bcf819b1db33aae1cab68482785eb4f8607ba155dda51b02a12bfdbad49258cb",
              "base58 account ids decode");
        CHECK(leztx::base58(dif4) == "Dif4y7UTXaUyLXNGZHnAtdHZ46nuri1BZ965RAfuEGe6", "and encode back");
        leztx::parseAccount("Public/9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58", oovy);
        auto t = leztx::readTransfer(tx);
        CHECK(t.ok && t.to == dif4 && t.from == oovy && t.amount == 12345, "a native transfer: from, to, amount");
        auto t2 = leztx::readTransfer(rev);
        CHECK(!t2.ok && t2.why == "not a native token transfer", "another program's call is not a transfer");
        CHECK(!leztx::readTransfer(tx.substr(0, tx.size() - 3)).ok && !leztx::readTransfer("").ok, "a truncated transaction is refused");
        auto in = leztx::readInclusion(block, tx);
        CHECK(in.found && in.parsed && in.success && in.status == 0, "the transfer is in its block with a success receipt");
        auto in2 = leztx::readInclusion(block, rev);
        CHECK(in2.found && in2.parsed && !in2.success, "a reverted transaction is seen as reverted");
        CHECK(leztx::txHash(tx) == "39463e82e4a2d2410dc04cfb7547bc7db2077091a2fe50152a06712867645d18", "the transaction hashes to its id");
        auto in3 = leztx::readInclusion(other, tx);
        CHECK(!in3.found, "a transaction is not found in another block");
    }

    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
