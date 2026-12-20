// Tests for the gift book and the gift link (no Qt, no Logos SDK). Run: test/run.sh
#include "gift_book.h"

#include <sodium.h>
#include <cstdio>
#include <cstdlib>
#include <string>

using gifter::GiftBook;
using gifter::GiftLink;
using gifter::json;

static int failures = 0;
#define CHECK(cond, what)                                                         \
    do {                                                                          \
        if (!(cond)) { std::fprintf(stderr, "FAIL %s (line %d)\n", what, __LINE__); failures++; } \
        else std::printf("ok   %s\n", what);                                      \
    } while (0)

static int64_t clockMs = 1'700'000'000'000;
static unsigned char counter = 1;
static void fakeRandom(unsigned char* p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = counter++; }

static json req(const std::string& code, const std::string& action) {
    return {{"auth_type", "gift-test"}, {"payload_hex", code}, {"domain", "rln-membership"}, {"action_hex", action}};
}

int main(int argc, char** argv) {
    if (sodium_init() < 0) return 2;
    const std::string dir = argc > 1 ? argv[1] : "/tmp";
    const std::string A1(64, 'a'), A2(64, 'b'), A3(64, 'c');

    {
        GiftBook b("", fakeRandom, [] { return clockMs; });
        json g = b.create("for Alice", 7, 1)["gift"];
        const std::string code = g["code"];
        CHECK(code.size() == 32, "a gift code is 16 bytes of hex");
        CHECK(g["state"] == "open", "a new gift is open");

        json v = b.verify(req(code, A1));
        CHECK(v["ok"] == true && v["scheme"] == "gift" && v["identity"] == "gift:" + g["id"].get<std::string>(), "a good code is accepted");
        const std::string n1 = v["nullifier"];
        CHECK(n1.size() == 64, "the verdict names a nullifier");
        CHECK(b.verify(req(code, A1))["nullifier"] == n1, "the same request again gets the same verdict");
        json v2 = b.verify(req(code, A2));
        CHECK(v2["ok"] == false && v2["reason"] == "this gift has already been claimed", "a one-use gift can't be claimed for another commitment");
        CHECK(b.list()[0]["state"] == "spent", "a claimed one-use gift is spent");
        CHECK(b.verify(req("0x" + code, A1))["ok"] == true, "a 0x prefix is accepted");
        std::string up = code;
        for (auto& c : up) c = (char)std::toupper((unsigned char)c);
        CHECK(b.verify(req(up, A1))["ok"] == true, "upper-case hex is accepted");
        CHECK(b.verify(req(std::string(32, '0'), A1))["reason"] == "unknown gift code", "an unknown code is refused");
        CHECK(b.verify(req("abcd", A1))["reason"] == "not a gift code", "a short payload is refused");
        CHECK(b.verify(req(code, "1234"))["ok"] == false, "a bad action is refused");
        CHECK(b.verify(json{{"auth_type", "peer-any"}, {"payload_hex", ""}, {"action_hex", A1}}).contains("error"), "another auth type is an error, not a refusal");
        CHECK(b.verify(json::array()).contains("error"), "a non-object request is an error");
    }
    {
        GiftBook b("", fakeRandom, [] { return clockMs; });
        json g = b.create("arcade night", 1, 2)["gift"];
        const std::string code = g["code"];
        json v1 = b.verify(req(code, A1)), v2 = b.verify(req(code, A2));
        CHECK(v1["ok"] == true && v2["ok"] == true, "a two-use gift takes two claims");
        CHECK(v1["nullifier"] != v2["nullifier"], "each use has its own nullifier");
        CHECK(b.verify(req(code, A3))["ok"] == false, "a third claim is refused");
        CHECK(b.counts()["claims"] == 2 && b.counts()["spent"] == 1, "counts add up");

        json e = b.create("expires", 1, 1)["gift"];
        clockMs += 86400000;
        CHECK(b.verify(req(e["code"], A1))["reason"] == "this gift has expired", "an expired gift is refused");
        clockMs -= 86400000;

        json r = b.create("revoke me", 3, 1)["gift"];
        CHECK(b.remove(r["id"]).contains("error"), "an open gift can't be removed before it is revoked");
        b.revoke(r["id"]);
        CHECK(b.verify(req(r["code"], A1))["reason"] == "this gift was revoked", "a revoked gift is refused");
        CHECK(b.remove(r["id"])["ok"] == true, "a revoked gift can be removed");

        json p = b.create("paused", 3, 1)["gift"];
        b.paused = true;
        CHECK(b.verify(req(p["code"], A1))["reason"] == "this gifter is paused", "a paused gifter refuses");
        b.paused = false;
        CHECK(b.verify(req(p["code"], A1))["ok"] == true, "unpaused, it accepts");

        CHECK(b.create("x", 0, 1).contains("error") && b.create("x", 1, 0).contains("error") && b.create("x", 400, 1).contains("error"), "bad limits are refused");
    }
    {
        const std::string path = dir + "/gift_book_test.json";
        std::remove(path.c_str());
        std::string code;
        {
            GiftBook b(path, fakeRandom, [] { return clockMs; });
            code = b.create("kept", 30, 1)["gift"]["code"];
        }
        GiftBook again(path, fakeRandom, [] { return clockMs; });
        CHECK(again.list().size() == 1 && again.list()[0]["label"] == "kept", "the book survives a restart");
        CHECK(again.verify(req(code, A1))["ok"] == true, "a kept gift can be claimed after a restart");
        GiftBook third(path, fakeRandom, [] { return clockMs; });
        CHECK(third.verify(req(code, A2))["ok"] == false, "a claim survives a restart");
        std::remove(path.c_str());
    }
    {
        GiftLink l{"logos:testnet:e72240617cdefc92c4f7ec302bbc0127e74ea426ec5680fcea4ba3058071c834",
                   "GZFUHLEcsGeQFXHeKJGGGWXU1meq385vXGYqnQttW26P", "gift-k3j9x2", "16Uiu2HAkx4HRjCAN4HCWZyqXn7ZxnDGhxQhcpDuBhANBhx3VXP88",
                   "/ip4/128.140.55.128/tcp/9101", std::string(32, 'f'), 100};
        const std::string s = l.encode();
        GiftLink d;
        std::string why;
        CHECK(GiftLink::decode(s, d, why) && d.registry == l.registry && d.config == l.config && d.authType == l.authType && d.peer == l.peer &&
                  d.addr == l.addr && d.code == l.code && d.rate == 100, "a link round-trips");
        CHECK(GiftLink::decode("Here you go: " + s + ". See you!", d, why) && d.code == l.code, "a link inside a chat message is found");
        CHECK(s.find("&r=") == std::string::npos && s.find("&rate=") == std::string::npos, "the default registry and rate are left out");
        std::printf("     link: %zu characters\n", s.size());
        GiftLink other_reg = l;
        other_reg.registry = "logos:local:00";
        other_reg.config = "Abc";
        other_reg.rate = 300;
        CHECK(GiftLink::decode(other_reg.encode(), d, why) && d.registry == "logos:local:00" && d.config == "Abc" && d.rate == 300,
              "another registry and rate travel in the link");
        CHECK(!GiftLink::decode("https://example.com", d, why), "a non-link is refused");
        GiftLink nohint = l;
        nohint.peer.clear();
        nohint.addr.clear();
        CHECK(GiftLink::decode(nohint.encode(), d, why) && d.peer.empty() && d.authType == "gift-k3j9x2", "a link without an address hint is fine");
        std::string other = s;
        other.replace(other.find("t=gift-") + 2, 5, "peer-");
        CHECK(!GiftLink::decode(other, d, why) && why == "the link names no gifter", "a link must name a gift-* auth type");
        std::string broken = s;
        broken.replace(broken.find("&k=") + 3, 4, "zzzz");
        CHECK(!GiftLink::decode(broken, d, why) && why == "the link's code is damaged", "a damaged code is refused");
    }
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
