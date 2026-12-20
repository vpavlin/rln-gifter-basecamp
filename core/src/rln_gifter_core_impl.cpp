#include "rln_gifter_core_impl.h"
#include "gift_book.h"
#include "http_post.h"
#include "lez_tx.h"
#include "mint_book.h"

#include "logos_lp_client.h"

#include <sodium.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using json = nlohmann::json;

namespace {

// The registry Delivery's logos.test preset uses (devnet-0.4-relay): its CAIP-10 id for rln_module,
// its config account for the allocator, and Delivery's RLN identifier (the scope its proofs use).
constexpr const char* kRegistryId = "logos:testnet:e72240617cdefc92c4f7ec302bbc0127e74ea426ec5680fcea4ba3058071c834";
constexpr const char* kRegistryConfig = "GZFUHLEcsGeQFXHeKJGGGWXU1meq385vXGYqnQttW26P";
constexpr const char* kDeliveryRlnId = "5e269b6a19fce081f5808b13442dcbc3522197638dd38df5a28bc4e55236b977";
constexpr const char* kSelf = "rln_gifter_core";

// The DHT the network's allocators advertise on (logos.test kad bootstrap; rln_module's allocator-networks.json).
const char* kFleetKad[] = {
    "/dns4/node-01.do-ams3.logos.test.status.im/tcp/30304/p2p/16Uiu2HAmPRGrrnz7MuSedbQhyPcSq3WhcEU8UoEL4i3F2P1n2zah",
    "/dns4/node-02.do-ams3.logos.test.status.im/tcp/30304/p2p/16Uiu2HAkx5NJcdztNbY9PXzkebJczz5hPLMzKxwEPUFT6Qzzxsxt",
    "/dns4/node-01.gc-us-central1-a.logos.test.status.im/tcp/30304/p2p/16Uiu2HAmPWyVUVYcMQkfUfUvUf1p41k1juvennoTBdRbYnoRUuPS",
    "/dns4/node-02.gc-us-central1-a.logos.test.status.im/tcp/30304/p2p/16Uiu2HAmNc1nzAbk5kDRXXUMYNDsJmrHampys3c85VxeCCGn7wLL",
    "/dns4/node-01.ac-cn-hongkong-c.logos.test.status.im/tcp/30304/p2p/16Uiu2HAmUPTW6pFsYi77gtaVEcSgnt9YGbFnWveGVoek2F1dXRe1",
    "/dns4/node-02.ac-cn-hongkong-c.logos.test.status.im/tcp/30304/p2p/16Uiu2HAm7fSsQ1Vhp9zyoGgJtiU4HfD8ciLtKiUV7C8W6asHucwq",
};

// What one membership costs the payer, roughly: price 10,000/unit × rate 100 = 1M, plus a ~73M
// transaction fee (LEZ v0.4 testnet, measured 2026-12-04). Shown as an estimate only.
constexpr long long kApproxCost = 75'000'000;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

json parseReply(const json& r) {
    if (r.is_string()) {
        json j = json::parse(r.get<std::string>(), nullptr, false);
        return j.is_discarded() ? r : j;
    }
    return r;
}

// libp2p_module answers {success, value, error}; other modules a bare value. The value either way.
json valueOf(const json& r) {
    json v = parseReply(r);
    if (v.is_object() && v.contains("success")) {
        if (!v.value("success", false)) return json();
        return parseReply(v.contains("value") ? v["value"] : json());
    }
    return v;
}

std::string errorText(const json& r, const logos::CallError& err, const std::string& who) {
    json v = parseReply(r);
    if (v.is_object()) {
        if (v.contains("error")) {
            const auto& e = v["error"];
            if (e.is_string()) return e.get<std::string>();
            if (e.is_object()) return e.value("message", e.dump());
            if (!e.is_null()) return e.dump();
        }
        if (v.contains("message") && v["message"].is_string()) return v["message"].get<std::string>();
    }
    if (!err.message.empty()) return who + ": " + err.message;
    if (v.is_null()) return who + " didn't answer";
    return v.dump().substr(0, 300);
}

json readJson(const std::string& path) {
    std::ifstream f(path);
    if (!f) return json::object();
    json j = json::parse(f, nullptr, false);
    return j.is_object() ? j : json::object();
}

void writeJson(const std::string& path, const json& j) {
    const std::string tmp = path + ".tmp";
    { std::ofstream f(tmp, std::ios::trunc); f << j.dump(1); }
    std::filesystem::permissions(tmp, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    std::rename(tmp.c_str(), path.c_str());
}

std::string randomBase32(size_t n) {
    static const char* a = "abcdefghijkmnpqrstuvwxyz23456789";   // no l, o, 0, 1
    std::string s;
    for (size_t i = 0; i < n; i++) s += a[randombytes_uniform(32)];
    return s;
}

// A gifter's refusal (from our GiftBook's reasons) as rln_module or the allocator passes it on, e.g.
// "allocation_failed: this gift has already been claimed; before that: discovery not joined: …".
// -> the gifter's reason alone, or "" when it isn't a refusal.
std::string refusalOf(const std::string& msg) {
    static const char* reasons[] = {"this gift has already been claimed", "this gift has expired", "this gift was revoked",
                                    "unknown gift code", "this gifter is paused", "not a gift code",
                                    "this token has already been claimed", "this token was refunded", "this token was swapped for another",
                                    "this token's claim period has ended", "not a valid mint token", "unknown token keyset",
                                    "this mint is paused", "not a mint token"};
    for (const char* r : reasons)
        if (msg.find(r) != std::string::npos) return r;
    return "";
}

// Make a refusal or failure readable: the gifter's reason, or the message without its prefixes.
std::string tidy(const std::string& msg) {
    const std::string r = refusalOf(msg);
    if (!r.empty()) return (r.find("token") != std::string::npos || r.find("mint") != std::string::npos ? "The mint refused: " : "The gifter refused: ") + r + ".";
    std::string s = msg;
    const size_t before = s.find("; before that:");
    if (before != std::string::npos) s = s.substr(0, before);
    return s;
}

}  // namespace

struct GifterState {
    std::recursive_mutex m;
    std::condition_variable_any cv;
    std::atomic<bool> stop{false};

    std::string dir;
    json settings;                       // gifter.json: id, autostart, ownNode, port, publicAddr, rate, privKey
    std::unique_ptr<gifter::GiftBook> book;
    std::unique_ptr<mint::MintBook> mint;        // mint mode: this Basecamp sells tokens
    std::unique_ptr<mint::TokenWallet> tokens;   // tokens this Basecamp bought or received

    // What the view shows.
    json serving = {{"state", "stopped"}};
    json wallet = {{"state", "unknown"}};
    json redeem = {{"state", "idle"}};
    bool servingThread = false, walletBusy = false, redeemBusy = false, autostartTried = false;

    std::string authType() const { return "gift-" + settings.value("id", std::string()); }
    std::string mintAuthType() const { return "mint-" + settings.value("mintId", std::string()); }
    std::string settingsPath() const { return dir + "/gifter.json"; }
    void saveSettings() { if (!dir.empty()) writeJson(settingsPath(), settings); }

    // Sleep up to ms; false when the module is going away.
    bool nap(int ms) {
        std::unique_lock<std::recursive_mutex> l(m);
        cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return stop.load(); });
        return !stop;
    }
    void spawn(std::function<void()> f) { std::thread(std::move(f)).detach(); }
};

using State = std::shared_ptr<GifterState>;

struct RlnGifterCorePrivate {
    State s = std::make_shared<GifterState>();
};

RlnGifterCoreImpl::RlnGifterCoreImpl() : d(new RlnGifterCorePrivate) {
    if (sodium_init() < 0) std::abort();
}

// Background threads hold the state by shared_ptr and stop at their next nap; one inside a long
// call to another module finishes that call first. Nothing waits for them here.
RlnGifterCoreImpl::~RlnGifterCoreImpl() {
    d->s->stop = true;
    d->s->cv.notify_all();
    delete d;
}

// Opened on first use: the module's data directory is known once its context is ready.
static void open(const State& d, const std::string& dataDir) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    if (d->book) return;
    d->dir = dataDir.empty() ? std::string() : dataDir;
    if (!d->dir.empty()) std::filesystem::create_directories(d->dir);
    d->settings = d->dir.empty() ? json::object() : readJson(d->settingsPath());
    if (!d->settings.contains("id")) {
        d->settings["id"] = randomBase32(8);
        d->saveSettings();
    }
    if (!d->settings.contains("mintId")) {
        d->settings["mintId"] = randomBase32(8);
        d->saveSettings();
    }
    d->book = std::make_unique<gifter::GiftBook>(
        d->dir.empty() ? std::string() : d->dir + "/gifts.json",
        [](unsigned char* p, size_t n) { randombytes_buf(p, n); }, nowMs);
    d->book->authType = d->authType();
    auto rnd = [](unsigned char* p, size_t n) { randombytes_buf(p, n); };
    d->mint = std::make_unique<mint::MintBook>(d->dir.empty() ? std::string() : d->dir + "/mint.json", rnd, nowMs);
    d->mint->authType = d->mintAuthType();
    d->tokens = std::make_unique<mint::TokenWallet>(d->dir.empty() ? std::string() : d->dir + "/tokens.json", rnd, nowMs);
    std::fprintf(stderr, "[gifter] opened %s, auth type %s, %zu gift(s)\n", d->dir.c_str(), d->authType().c_str(), d->book->list().size());
}

static std::string linkFor(const State& d, const json& gift) {
    gifter::GiftLink l;
    l.registry = kRegistryId;
    l.config = kRegistryConfig;
    l.authType = d->authType();
    l.code = gift.value("code", std::string());
    l.rate = d->settings.value("rate", 100);
    const std::string addr = d->settings.value("publicAddr", d->serving.value("detectedAddr", std::string()));
    if (!addr.empty() && d->serving.contains("peerId")) { l.peer = d->serving["peerId"]; l.addr = addr; }
    return l.encode();
}

// ---- giving -------------------------------------------------------------------------------------

static void setServing(const State& d, const std::string& state, const std::string& error = "") {
    std::lock_guard<std::recursive_mutex> l(d->m);
    d->serving["state"] = state;
    if (error.empty()) d->serving.erase("error"); else d->serving["error"] = error;
    d->serving["sinceMs"] = nowMs();
    std::fprintf(stderr, "[gifter] serving: %s%s%s\n", state.c_str(), error.empty() ? "" : " - ", error.c_str());
}

// The best address to put in a link: the first non-loopback, non-private one the node listens on.
static std::string pickAddr(const json& addrs) {
    std::string any;
    if (!addrs.is_array()) return any;
    for (const auto& a : addrs) {
        if (!a.is_string()) continue;
        const std::string s = a;
        if (s.find("/ip4/127.") == 0 || s.find("/ip6/::1/") == 0 || s.find("/p2p-circuit") != std::string::npos) continue;
        if (any.empty()) any = s;
        if (s.find("/ip4/10.") != 0 && s.find("/ip4/192.168.") != 0 && s.find("/ip4/172.") != 0) return s;
    }
    return any;
}

static void serveLoop(State d) {
    logos::LpClient p2p("libp2p_module", kSelf);
    logos::LpClient alloc("membership_allocation_module", kSelf);
    json settings;
    { std::lock_guard<std::recursive_mutex> l(d->m); settings = d->settings; }
    logos::CallError err;

    // 1. A libp2p node. In Basecamp, Delivery brings libp2p_module's node up (its peer discovery
    //    runs there) and a second createNode or start would break it, so the gifter waits for that
    //    node and serves on it. Headless, with no Delivery, "ownNode" makes one with a fixed key.
    // A node that is already up (this module was reloaded, or something else made one) is used as it is:
    // a second createNode is refused, and a second start would crash libp2p_module.
    json existing = valueOf(p2p.invoke("getNodeInfo", json::array({"PeerId"}), &err, 10000));
    const bool nodeUp = existing.is_string() && !existing.get<std::string>().empty();
    if (settings.value("ownNode", false) && !nodeUp) {
        setServing(d, "starting", "");
        json cfg = {{"addrs", json::array({"/ip4/0.0.0.0/tcp/" + std::to_string(settings.value("port", 9111))})},
                    {"transport", "tcp"}, {"privKey", settings.value("privKey", std::string())},
                    {"mountKad", true}, {"mountServiceDiscovery", true}, {"bootstrapNodes", json::array()}};
        for (const char* p : kFleetKad) {
            const std::string s = p;
            const size_t at = s.find("/p2p/");
            cfg["bootstrapNodes"].push_back({{"peerId", s.substr(at + 5)}, {"addrs", json::array({s.substr(0, at)})}});
        }
        json r = p2p.invoke("createNode", json::array({cfg.dump()}), &err, 30000);
        if (!err.ok() || !parseReply(r).value("success", false)) {
            setServing(d, "failed", "libp2p_module createNode: " + errorText(r, err, "libp2p_module"));
            std::lock_guard<std::recursive_mutex> l(d->m); d->servingThread = false; return;
        }
        r = p2p.invoke("start", json::array(), &err, 30000);
        // libp2p reports its own 10 s deadline as a failure while the kad bootstrap carries on; the
        // peer id read below says whether the node is up.
    }
    std::string peerId;
    for (int i = 0; !d->stop; i++) {
        json r = p2p.invoke("getNodeInfo", json::array({"PeerId"}), &err, 10000);
        json v = valueOf(r);
        if (v.is_string() && !v.get<std::string>().empty()) { peerId = v; break; }
        setServing(d, "waiting", err.code == "object_unavailable"
                   ? "libp2p_module isn't loaded. Install it (it comes with Delivery) and restart Basecamp."
                   : "Waiting for the libp2p node Delivery starts (open an app that uses Logos Messaging, such as Chat).");
        if (!d->nap(i < 20 ? 3000 : 15000)) return;
    }
    if (d->stop) return;

    // 2. The allocator, on that node, answering claims through this module.
    auto serve = [&]() -> bool {
        json args = {{"config", kRegistryConfig}, {"maxRateLimit", settings.value("rate", 100)}, {"advertise", true},
                     {"consumedNullifiersPath", d->dir + "/nullifiers.json"},
                     {"authVerifiers", {{d->authType(), {{"module", kSelf}, {"config", json::object()}}},
                                        {d->mintAuthType(), {{"module", kSelf}, {"config", json::object()}}}}}};
        if (settings.contains("publicAddr") && settings["publicAddr"].is_string() && !settings["publicAddr"].get<std::string>().empty())
            args["advertiseAddrs"] = json::array({settings["publicAddr"]});
        json r = alloc.invoke("serve", json::array({args.dump()}), &err, 60000);
        json v = valueOf(r);
        std::lock_guard<std::recursive_mutex> l(d->m);
        if (!v.is_object() || !v.value("mounted", false)) {
            d->serving["state"] = "failed";
            d->serving["error"] = err.code == "object_unavailable"
                ? "membership_allocation_module isn't loaded. Install it and restart Basecamp."
                : "the allocator refused to start: " + errorText(r, err, "membership_allocation_module");
            return false;
        }
        d->serving["state"] = "serving";
        d->serving.erase("error");
        // "advertised" only says the record was placed; advertisedToPeers says how many DHT peers took
        // it (0 = nobody can find it yet; the allocator places it again once peers appear).
        d->serving["advertised"] = v.value("advertised", false);
        d->serving["advertisedToPeers"] = v.value("advertisedToPeers", 0);
        d->serving["advertisePending"] = v.value("advertisePending", false);
        if (v.contains("advertiseError")) d->serving["advertiseError"] = v["advertiseError"]; else d->serving.erase("advertiseError");
        d->serving["sinceMs"] = nowMs();
        return true;
    };
    setServing(d, "starting", "");
    if (!serve()) { std::lock_guard<std::recursive_mutex> l(d->m); d->servingThread = false; return; }
    {
        json addrs = valueOf(p2p.invoke("getNodeInfo", json::array({"Multiaddrs"}), &err, 10000));
        std::lock_guard<std::recursive_mutex> l(d->m);
        d->serving["peerId"] = peerId;
        d->serving["listen"] = addrs.is_array() ? addrs : json::array();
        d->serving["detectedAddr"] = pickAddr(addrs);
        d->serving["authType"] = d->authType();
        std::fprintf(stderr, "[gifter] serving as %s on %s (%s)\n", d->authType().c_str(), peerId.c_str(), d->serving["detectedAddr"].get<std::string>().c_str());
    }

    // 3. Keep it so: if the node is rebuilt (a new peer id), mount the allocator again.
    while (d->nap(60000)) {
        json v = valueOf(p2p.invoke("getNodeInfo", json::array({"PeerId"}), &err, 10000));
        if (!v.is_string() || v.get<std::string>().empty() || v.get<std::string>() == peerId) continue;
        std::fprintf(stderr, "[gifter] the libp2p node changed (%s -> %s); serving again\n", peerId.c_str(), v.get<std::string>().c_str());
        peerId = v;
        if (serve()) {
            json addrs = valueOf(p2p.invoke("getNodeInfo", json::array({"Multiaddrs"}), &err, 10000));
            std::lock_guard<std::recursive_mutex> l(d->m);
            d->serving["peerId"] = peerId;
            d->serving["listen"] = addrs.is_array() ? addrs : json::array();
            d->serving["detectedAddr"] = pickAddr(addrs);
        }
    }
}

std::string RlnGifterCoreImpl::startServing(const std::string& optionsJson) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json o = json::parse(optionsJson.empty() ? "{}" : optionsJson, nullptr, false);
    if (!o.is_object()) return json{{"error", "options: expected a JSON object"}}.dump();
    std::lock_guard<std::recursive_mutex> l(d->m);
    if (o.contains("rate")) {
        if (!o["rate"].is_number_integer() || o["rate"].get<int64_t>() < 100 || o["rate"].get<int64_t>() > 600)
            return json{{"error", "rate: 100 to 600 messages per epoch (the registry's bounds)"}}.dump();
        d->settings["rate"] = o["rate"];
    }
    if (o.contains("ownNode")) d->settings["ownNode"] = o.value("ownNode", false);
    if (o.contains("port")) {
        if (!o["port"].is_number_integer() || o["port"].get<int64_t>() < 1024 || o["port"].get<int64_t>() > 65535)
            return json{{"error", "port: 1024 to 65535"}}.dump();
        d->settings["port"] = o["port"];
    }
    if (o.contains("publicAddr")) {
        if (!o["publicAddr"].is_string() || (!o["publicAddr"].get<std::string>().empty() && o["publicAddr"].get<std::string>()[0] != '/'))
            return json{{"error", "publicAddr: a multiaddr such as /ip4/203.0.113.5/tcp/9111"}}.dump();
        d->settings["publicAddr"] = o["publicAddr"];
    }
    if (d->settings.value("ownNode", false) && !d->settings.contains("privKey")) {
        // A fixed key, so the node's peer id stays the same across restarts.
        unsigned char k[32];
        randombytes_buf(k, sizeof k);
        d->settings["privKey"] = "08021220" + gifter::GiftBook::hex(k, sizeof k);
    }
    d->settings["autostart"] = true;
    d->saveSettings();
    if (d->servingThread) return d->serving.dump();
    d->servingThread = true;
    d->serving = {{"state", "starting"}, {"sinceMs", nowMs()}};
    d->spawn([d] { serveLoop(d); });
    return d->serving.dump();
}

std::string RlnGifterCoreImpl::setPaused(const std::string& on) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    std::lock_guard<std::recursive_mutex> l(d->m);
    d->book->setPaused(on == "1" || on == "true");
    return json{{"ok", true}, {"paused", d->book->paused}}.dump();
}

std::string RlnGifterCoreImpl::setPublicAddr(const std::string& multiaddr) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    if (!multiaddr.empty() && multiaddr[0] != '/') return json{{"error", "a multiaddr such as /ip4/203.0.113.5/tcp/9111"}}.dump();
    std::lock_guard<std::recursive_mutex> l(d->m);
    if (multiaddr.empty()) d->settings.erase("publicAddr"); else d->settings["publicAddr"] = multiaddr;
    d->saveSettings();
    return json{{"ok", true}, {"note", "Links made from now on carry it; the advertisement changes at the next start."}}.dump();
}

std::string RlnGifterCoreImpl::createGift(const std::string& label, const std::string& validDays, const std::string& uses) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    int64_t days = 0, n = 0;
    try { days = std::stoll(validDays); n = std::stoll(uses); } catch (...) {
        return json{{"error", "validDays and uses must be whole numbers"}}.dump();
    }
    std::lock_guard<std::recursive_mutex> l(d->m);
    json r = d->book->create(label, days, n);
    if (r.contains("gift")) r["gift"]["link"] = linkFor(d, r["gift"]);
    return r.dump();
}

std::string RlnGifterCoreImpl::listGifts() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    std::lock_guard<std::recursive_mutex> l(d->m);
    json all = d->book->list();
    for (auto& g : all) {
        g["link"] = linkFor(d, g);
        g["claimCount"] = g["claims"].size();
    }
    return all.dump();
}

std::string RlnGifterCoreImpl::revokeGift(const std::string& id) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->book->revoke(id).dump();
}

std::string RlnGifterCoreImpl::removeGift(const std::string& id) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->book->remove(id).dump();
}

std::string RlnGifterCoreImpl::verify_auth(const std::string& requestJson) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json req = json::parse(requestJson, nullptr, false);
    if (req.is_string()) req = json::parse(req.get<std::string>(), nullptr, false);
    if (req.is_object() && req.value("auth_type", std::string()) == d->mintAuthType()) return d->mint->verify(req).dump();
    return d->book->verify(req).dump();
}

// ---- the wallet that pays -----------------------------------------------------------------------

std::string RlnGifterCoreImpl::refreshWallet() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    std::lock_guard<std::recursive_mutex> l(d->m);
    if (d->walletBusy) return d->wallet.dump();
    d->walletBusy = true;
    d->spawn([d] {
        logos::LpClient lez("rln_lez_module", kSelf);
        logos::CallError err;
        json w = parseReply(lez.invoke("wallet_status", json::array(), &err, 20000));
        json out = {{"checkedMs", nowMs()}, {"approxCost", std::to_string(kApproxCost)}};
        if (!w.is_object()) {
            out["state"] = "unavailable";
            out["error"] = err.code == "object_unavailable"
                ? "rln_lez_module isn't loaded. It comes with Delivery's RLN support; restart Basecamp after installing."
                : errorText(w, err, "rln_lez_module");
        } else {
            out["status"] = w;
            out["state"] = w.value("ready", false) ? "ready" : w.value("state", std::string("syncing"));
            json b = parseReply(lez.invoke("get_native_balance", json::array({""}), &err, 20000));
            if (b.is_object() && b.contains("balance")) {
                out["account"] = b.value("account", std::string());
                out["balance"] = b["balance"];
                leztx::Id acct{};
                if (d->mint && d->mint->payTo().empty() && leztx::parseAccount(b.value("account", std::string()), acct)) {
                    d->mint->setPayTo(leztx::base58(acct));
                    std::fprintf(stderr, "[mint] purchases are paid to the RLN wallet's account %s\n", leztx::base58(acct).c_str());
                }
                try {
                    const long long bal = std::stoll(b["balance"].get<std::string>());
                    out["affordable"] = bal / kApproxCost;
                } catch (...) {}
            }
        }
        std::lock_guard<std::recursive_mutex> l2(d->m);
        d->wallet = out;
        d->walletBusy = false;
    });
    return d->wallet.dump();
}

// ---- receiving ----------------------------------------------------------------------------------

std::string RlnGifterCoreImpl::redeem(const std::string& linkText) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    // A gift link or a mint token link: both name an auth type and carry its payload.
    struct Claim { std::string authType, code, registry, peer, addr; int64_t rate = 100; };
    Claim link;
    std::string why;
    gifter::GiftLink gl;
    mint::TokenLink tl;
    if (linkText.find("logos-rln-token:1?") != std::string::npos) {
        if (!mint::TokenLink::decode(linkText, tl, why)) return json{{"error", why}}.dump();
        link = {tl.authType, tl.payloadHex(), tl.registry.empty() ? std::string(kRegistryId) : tl.registry, tl.peer, tl.addr, tl.rate};
    } else {
        if (!gifter::GiftLink::decode(linkText, gl, why)) return json{{"error", why}}.dump();
        link = {gl.authType, gl.code, gl.registry, gl.peer, gl.addr, gl.rate};
    }
    std::lock_guard<std::recursive_mutex> l(d->m);
    if (d->redeemBusy) return json{{"error", "a claim is already running"}, {"redeem", d->redeem}}.dump();
    if (link.authType == d->authType()) return json{{"error", "this is one of your own gifts; send it to someone else"}}.dump();
    if (link.authType == d->mintAuthType()) return json{{"error", "this token is from your own mint; send it to someone else"}}.dump();
    d->redeemBusy = true;
    d->redeem = {{"state", "asking"}, {"stage", "keystore"}, {"startedMs", nowMs()}, {"gifter", link.authType}};
    d->spawn([d, link] {
        auto finish = [&](const std::string& state, const std::string& message, json extra = json::object()) {
            std::lock_guard<std::recursive_mutex> l2(d->m);
            extra["state"] = state;
            extra["message"] = message;
            extra["doneMs"] = nowMs();
            extra["gifter"] = link.authType;
            d->redeem = extra;
            d->redeemBusy = false;
            std::fprintf(stderr, "[gifter] redeem: %s - %s\n", state.c_str(), message.c_str());
        };
        auto stage = [&](const std::string& s) { std::lock_guard<std::recursive_mutex> l2(d->m); d->redeem["stage"] = s; };
        logos::LpClient rln("rln_module", kSelf);
        logos::CallError err;
        // A fresh keystore unlocks itself; one with a user password must be unlocked by its owner first.
        rln.invoke("unlock_keystore_auto", json::array(), &err, 30000);
        json all = parseReply(rln.invoke("get_memberships", json::array({link.registry}), &err, 30000));
        if (!all.is_object()) {
            finish("failed", err.code == "object_unavailable"
                ? "rln_module isn't loaded. It comes with Delivery; restart Basecamp after installing."
                : "rln_module didn't answer: " + errorText(all, err, "rln_module"));
            return;
        }
        bool pending = false;
        for (const auto& m : all.value("memberships", json::array())) {
            const std::string st = m.value("state", std::string());
            if (st == "active" || st == "grace_period") {
                finish("granted", "This Basecamp already has an RLN membership; the gift wasn't needed. It is still unused, so pass it on.", {{"membership", m}});
                return;
            }
            if (st == "pending") pending = true;
        }
        if (!pending) {
            stage("gifter");
            json opts = json::array({
                {{"key", "delegated"}, {"value", "true"}},
                {{"key", "discover"}, {"value", "true"}},
                {{"key", "auth_type"}, {"value", link.authType}},
                {{"key", "auth_payload"}, {"value", link.code}},
                {{"key", "rate_limit"}, {"value", std::to_string(link.rate)}},
            });
            if (!link.peer.empty()) {
                opts.push_back({{"key", "allocator_peer_id"}, {"value", link.peer}});
                opts.push_back({{"key", "allocator_multiaddr"}, {"value", link.addr}});
            }
            json r = parseReply(rln.invoke("register_membership", json::array({link.registry, kDeliveryRlnId, opts.dump()}), &err, 400000));
            const bool unanswered = !r.is_object() && err.code == "timeout";
            if (!unanswered && (!r.is_object() || r.contains("error"))) {
                const std::string msg = errorText(r, err, "rln_module");
                json extra = r.is_object() ? r : json::object();
                extra["detail"] = msg;
                finish(refusalOf(msg).empty() ? "failed" : "refused", tidy(msg), extra);
                return;
            }
        }
        // The registration shows on chain some minutes after the gifter sent it.
        stage("chain");
        for (int i = 0; i < 300; i++) {
            json st = parseReply(rln.invoke("get_membership_state", json::array({link.registry, kDeliveryRlnId}), &err, 30000));
            const std::string state = st.is_object() ? st.value("state", std::string()) : "";
            if (state == "active" || state == "grace_period") {
                finish("granted", "You have an RLN membership. Apps can send once Delivery restarts (restart Basecamp).", {{"membership", st}});
                return;
            }
            if (state == "failed") {
                const std::string fr = st.value("failed_reason", std::string("the registration failed"));
                if ((fr.find("may still land") != std::string::npos || fr.find("not on chain") != std::string::npos) && i < 299) {
                    if (!d->nap(3000)) return;
                    continue;
                }
                st["detail"] = fr;
                finish(refusalOf(fr).empty() ? "failed" : "refused", tidy(fr), st);
                return;
            }
            if (!d->nap(3000)) return;
        }
        finish("failed", "The membership did not become active within 15 minutes. It may still land; check again later.");
    });
    return d->redeem.dump();
}

// ---- status -------------------------------------------------------------------------------------

std::string RlnGifterCoreImpl::status() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    std::lock_guard<std::recursive_mutex> l(d->m);
    // Serving was on when Basecamp last ran: start again (deferred to the first status call, after
    // the module's context is ready; calls to other modules from inside onContextReady are refused).
    if (!d->autostartTried) {
        d->autostartTried = true;
        if (d->settings.value("autostart", false) && !d->servingThread) {
            d->servingThread = true;
            d->serving = {{"state", "starting"}, {"sinceMs", nowMs()}};
            d->spawn([d] { serveLoop(d); });
        }
    }
    json s = {{"serving", d->serving}, {"wallet", d->wallet}, {"redeem", d->redeem},
              {"counts", d->book->counts()}, {"paused", d->book->paused},
              {"authType", d->authType()}, {"registry", kRegistryId}, {"config", kRegistryConfig},
              {"rate", d->settings.value("rate", 100)}, {"ownNode", d->settings.value("ownNode", false)},
              {"publicAddr", d->settings.value("publicAddr", std::string())},
              {"mint", d->mint->status(kApproxCost)}, {"tokens", d->tokens->list().size()}};
    return s.dump();
}

// ---- mint mode (prototype) ----------------------------------------------------------------------
// Purchases travel as pasted text blobs for now (see README "Mint mode"). The mint checks a payment
// by reading the LEZ sequencer itself (getTransaction + getBlock), not through rln_lez_module, which
// can only send registrations.

namespace {

// The sequencer to read payments from: the mint's setting, else the RLN wallet's config
// (LEE_WALLET_HOME_DIR/wallet_config.json, the file rln_lez_module reads), else the public testnet.
std::string sequencerUrl(const json& settings) {
    if (settings.contains("sequencer") && settings["sequencer"].is_string() && !settings["sequencer"].get<std::string>().empty())
        return settings["sequencer"];
    const char* home = std::getenv("LEE_WALLET_HOME_DIR");
    if (home && *home) {
        json c = readJson(std::string(home) + "/wallet_config.json");
        for (const char* ptr : {"/sequencer/sequencer_addr", "/sequencers/0/sequencer_addr", "/sequencer_addr"}) {
            const json::json_pointer jp(ptr);
            if (c.contains(jp) && c[jp].is_string() && !c[jp].get<std::string>().empty()) return c[jp];
        }
    }
    return "https://testnet.lez.logos.co/";
}

json rpc(const std::string& url, const std::string& method, const json& params, std::string& error) {
    std::string reply;
    const json body = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
    if (!httppost::post(url, body.dump(), reply, error)) return json();
    json r = json::parse(reply, nullptr, false);
    if (!r.is_object()) { error = "the sequencer's reply is not JSON"; return json(); }
    if (r.contains("error")) { error = "RPC error " + r["error"].dump(); return json(); }
    return r.contains("result") ? r["result"] : json();
}

bool fromStdB64(const std::string& s, std::string& out) {
    out.assign(s.size(), '\0');
    size_t got = 0;
    if (sodium_base642bin(reinterpret_cast<unsigned char*>(out.data()), out.size(), s.data(), s.size(), nullptr, &got, nullptr,
                          sodium_base64_VARIANT_ORIGINAL) != 0)
        return false;
    out.resize(got);
    return true;
}

// What the chain says about a payment: {"ok", "to", "amount", "from", "block", "blockTimeMs", "bedrock"} or {"ok": false, "reason"}.
json readPayment(const std::string& url, const std::string& txHash) {
    std::string err;
    json r = rpc(url, "getTransaction", json::array({txHash}), err);
    if (!err.empty()) return {{"ok", false}, {"reason", "can't read the chain (" + url + "): " + err}};
    if (r.is_null()) return {{"ok", false}, {"reason", "the payment is not on chain yet; try again in a minute"}};
    if (!r.is_array() || r.size() != 2 || !r[0].is_string() || !r[1].is_number_unsigned())
        return {{"ok", false}, {"reason", "unexpected getTransaction reply"}};
    std::string tx, block;
    if (!fromStdB64(r[0], tx)) return {{"ok", false}, {"reason", "the transaction is not base64"}};
    if (leztx::txHash(tx) != txHash) return {{"ok", false}, {"reason", "the sequencer returned another transaction than asked for"}};
    const leztx::Transfer t = leztx::readTransfer(tx);
    if (!t.ok) return {{"ok", false}, {"reason", t.why}};
    const uint64_t height = r[1].get<uint64_t>();
    json b = rpc(url, "getBlock", json::array({height}), err);
    if (!err.empty() || !b.is_string() || !fromStdB64(b.get<std::string>(), block))
        return {{"ok", false}, {"reason", "can't read block " + std::to_string(height) + (err.empty() ? "" : ": " + err)}};
    const leztx::Inclusion in = leztx::readInclusion(block, tx);
    if (!in.found || !in.success) return {{"ok", false}, {"reason", in.why.empty() ? "the payment didn't execute" : in.why}};
    static const char* status[] = {"pending", "safe", "finalized"};
    return {{"ok", true}, {"to", leztx::base58(t.to)}, {"from", leztx::base58(t.from)}, {"amount", std::to_string(t.amount)},
            {"block", height}, {"blockTimeMs", in.timestampMs}, {"bedrock", in.status >= 0 && in.status < 3 ? status[in.status] : "?"}};
}

}  // namespace

std::string RlnGifterCoreImpl::mintCreateKeyset(const std::string& optionsJson) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json o = json::parse(optionsJson.empty() ? "{}" : optionsJson, nullptr, false);
    if (o.is_string()) o = json::parse(o.get<std::string>(), nullptr, false);
    return d->mint->createKeyset(o).dump();
}

std::string RlnGifterCoreImpl::mintInfo() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    std::lock_guard<std::recursive_mutex> l(d->m);
    json info = d->mint->info();
    // Where to claim: the allocator's address, as in gift links.
    const std::string addr = d->settings.value("publicAddr", d->serving.value("detectedAddr", std::string()));
    if (!addr.empty() && d->serving.contains("peerId")) { info["peer"] = d->serving["peerId"]; info["addr"] = addr; }
    info["rate"] = d->settings.value("rate", 100);
    return info.dump();
}

std::string RlnGifterCoreImpl::mintSetPayTo(const std::string& account) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    leztx::Id acct{};
    if (account.empty()) {
        d->mint->setPayTo("");
        refreshWallet();
        return json{{"ok", true}, {"note", "The RLN wallet's account is used (read in the background)."}}.dump();
    }
    if (!leztx::parseAccount(account, acct)) return json{{"error", "a LEZ account id (base58, optionally Public/…)"}}.dump();
    d->mint->setPayTo(leztx::base58(acct));
    return json{{"ok", true}, {"payTo", leztx::base58(acct)}}.dump();
}

std::string RlnGifterCoreImpl::mintQuote(const std::string& keysetId, const std::string& n) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    int64_t count = 0;
    try { count = std::stoll(n); } catch (...) { return json{{"error", "n: a whole number"}}.dump(); }
    return d->mint->quote(keysetId, count).dump();
}

std::string RlnGifterCoreImpl::mintIssue(const std::string& quoteId, const std::string& txHash, const std::string& request) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json c = d->mint->issueCheck(quoteId, txHash, request);
    if (!c.value("ok", false)) return c.dump();
    std::string url;
    { std::lock_guard<std::recursive_mutex> l(d->m); url = sequencerUrl(d->settings); }
    // A blocking read of two JSON-RPC calls (≤ 15 s each), outside the state lock.
    json pay = readPayment(url, c["txHash"]);
    std::fprintf(stderr, "[mint] payment %s: %s\n", c["txHash"].get<std::string>().c_str(), pay.dump().c_str());
    json r = d->mint->issue(quoteId, txHash, request, pay);
    if (r.value("ok", false)) r["payment"] = pay;
    return r.dump();
}

std::string RlnGifterCoreImpl::mintSwap(const std::string& tokenLink, const std::string& request) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->mint->swap(tokenLink, request).dump();
}

std::string RlnGifterCoreImpl::mintRefund(const std::string& tokenLink, const std::string& payoutAccount) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->mint->refund(tokenLink, payoutAccount).dump();
}

std::string RlnGifterCoreImpl::mintRefundPaid(const std::string& refundId, const std::string& txHash) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->mint->markRefundPaid(refundId, txHash).dump();
}

std::string RlnGifterCoreImpl::tokenPrepare(const std::string& mintInfoJson, const std::string& keysetId, const std::string& n) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json info = json::parse(mintInfoJson, nullptr, false);
    if (info.is_string()) info = json::parse(info.get<std::string>(), nullptr, false);
    int64_t count = 0;
    try { count = std::stoll(n); } catch (...) { return json{{"error", "n: a whole number"}}.dump(); }
    return d->tokens->prepare(info, keysetId, count).dump();
}

std::string RlnGifterCoreImpl::tokenFinish(const std::string& signedBlob) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->finish(signedBlob).dump();
}

std::string RlnGifterCoreImpl::tokenList() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->list().dump();
}

std::string RlnGifterCoreImpl::tokenExport(const std::string& idOrIndex) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->exportLink(idOrIndex).dump();
}

std::string RlnGifterCoreImpl::tokenImport(const std::string& link) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->importLink(link).dump();
}

std::string RlnGifterCoreImpl::tokenSwapPrepare(const std::string& idOrIndex, const std::string& mintInfoJson) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json info = json::parse(mintInfoJson.empty() ? "null" : mintInfoJson, nullptr, false);
    if (info.is_string()) info = json::parse(info.get<std::string>(), nullptr, false);
    return d->tokens->swapPrepare(idOrIndex, info).dump();
}
