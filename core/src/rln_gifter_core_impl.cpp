#include "rln_gifter_core_impl.h"
#include "gift_book.h"
#include "lez_tx.h"
#include "mint_book.h"

#include "logos_lp_client.h"

#include <sodium.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <sys/stat.h>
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
    json keeper = {{"state", "off"}};    // mint mode: its wallet, deposit accounts, payouts
    json buy = {{"mints", json::object()}, {"tokenOps", json::object()}};   // buying: mints asked, token swaps/refunds
    bool servingThread = false, walletBusy = false, redeemBusy = false, autostartTried = false;
    bool keeperThread = false, mintServerThread = false, ordersThread = false, ordersWake = false, lezBusy = false;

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

static void startMintThreads(const State& d);
static void wakeOrders(const State& d);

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
        startMintThreads(d);
        bool waiting = false;
        for (const auto& o : d->tokens->orders()) {
            const std::string st = o.value("state", std::string());
            waiting = waiting || st == "awaiting_payment";
            // A quote that was being asked for when Basecamp stopped: start over.
            if (st == "quoting") d->tokens->putOrder({{"ref", o["ref"]}, {"state", "failed"}, {"lastError", "interrupted before the mint answered; buy again"}});
        }
        if (waiting) wakeOrders(d);
    }
    json s = {{"serving", d->serving}, {"wallet", d->wallet}, {"redeem", d->redeem},
              {"counts", d->book->counts()}, {"paused", d->book->paused},
              {"authType", d->authType()}, {"registry", kRegistryId}, {"config", kRegistryConfig},
              {"rate", d->settings.value("rate", 100)}, {"ownNode", d->settings.value("ownNode", false)},
              {"publicAddr", d->settings.value("publicAddr", std::string())},
              {"mint", d->mint->status(kApproxCost)}, {"tokens", d->tokens->list().size()}};
    s["mint"]["enabled"] = d->settings.value("mintEnabled", false);
    s["mint"]["keeper"] = d->keeper;
    {
        mint::MintLink ml;
        ml.mint = d->mintAuthType();
        ml.peer = d->serving.value("peerId", std::string());
        ml.addr = d->settings.value("publicAddr", d->serving.value("detectedAddr", std::string()));
        if (!ml.peer.empty() && !ml.addr.empty()) s["mint"]["link"] = ml.encode();
    }
    s["buy"] = d->buy;
    s["buy"]["orders"] = d->tokens->orders();
    return s.dump();
}

// ---- mint mode ----------------------------------------------------------------------------------
// The mint answers buyers over its own libp2p protocol, on the node the allocator serves on. It is
// paid into deposit accounts of its own wallet in lez_core (one per order, see MintBook) and a
// keeper thread moves the money: activates deposit accounts, sweeps paid ones into the treasury,
// tops up the RLN payer that pays registrations, and pays refunds.

namespace {

constexpr const char* kMintProto = "/logos/rln-mint/1.0.0";
constexpr int64_t kActivation = 1;            // what activates a deposit account (its baseline)
constexpr int64_t kSweepLeave = 10'000;       // left in a swept account for the sweep's own fee (~4.7k)

// The sequencer the mint's wallet uses: the setting, else the RLN wallet's config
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

std::string b64std(const std::string& bin) {
    std::string out(sodium_base64_encoded_len(bin.size(), sodium_base64_VARIANT_ORIGINAL), '\0');
    sodium_bin2base64(out.data(), out.size(), reinterpret_cast<const unsigned char*>(bin.data()), bin.size(), sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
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

// 16-byte little-endian hex, lez_core's amount encoding.
std::string le16(int64_t v) {
    unsigned char b[16] = {0};
    for (int i = 0; i < 8; i++) b[i] = (unsigned char)((uint64_t)v >> (8 * i));
    return gifter::GiftBook::hex(b, 16);
}

int64_t toUnits(const json& v) {
    try {
        if (v.is_number_integer()) return v.get<int64_t>();
        if (v.is_string() && !v.get<std::string>().empty()) return std::stoll(v.get<std::string>());
    } catch (...) {}
    return -1;
}

std::string hexOf(const std::string& account) {
    leztx::Id a{};
    if (!leztx::parseAccount(account, a)) {
        // already hex?
        if (account.size() == 64 && std::all_of(account.begin(), account.end(), [](unsigned char c) { return std::isxdigit(c); })) return account;
        return "";
    }
    return gifter::GiftBook::hex(a.data(), a.size());
}

std::string base58Of(const std::string& hex) {
    leztx::Id a{};
    if (hex.size() != 64) return "";
    for (size_t i = 0; i < 32; i++) a[i] = (unsigned char)std::stoi(hex.substr(2 * i, 2), nullptr, 16);
    return leztx::base58(a);
}

// lez_core: a call and its reply (lez_core answers bare values; transfers a JSON string).
struct Lez {
    logos::LpClient c{"lez_core", kSelf};
    logos::CallError err;
    json call(const char* method, json args, int timeoutMs = 60000) { err = {}; return parseReply(c.invoke(method, std::move(args), &err, timeoutMs)); }
    int64_t balance(const std::string& hex) {
        json b = call("get_balance", json::array({hex, true}), 30000);
        return err.ok() ? toUnits(b) : -1;
    }
    // A public transfer, simulated first: a transfer that would revert still pays its fee (~80M at
    // the ceiling), so it is never sent. -> {"ok", "tx"} or {"ok": false, "error"}.
    json transfer(const std::string& fromHex, const std::string& toHex, int64_t amount) {
        json dry = call("transfer_public", json::array({fromHex, toHex, le16(amount), "", true}), 60000);
        if (!err.ok()) return {{"ok", false}, {"error", "lez_core: " + err.message}};
        if (!dry.is_object() || !dry.value("success", false)) return {{"ok", false}, {"error", dry.is_object() ? dry.value("error", std::string("the simulation failed")) : "lez_core didn't answer"}};
        if (dry.contains("dry_run") && dry["dry_run"].is_object() && dry["dry_run"].contains("revert_reason") && !dry["dry_run"]["revert_reason"].is_null())
            return {{"ok", false}, {"error", "it would revert: " + dry["dry_run"]["revert_reason"].dump()}};
        json r = call("transfer_public", json::array({fromHex, toHex, le16(amount), "", false}), 120000);
        if (!err.ok()) return {{"ok", false}, {"error", "lez_core: " + err.message}};
        if (!r.is_object() || !r.value("success", false) || r.value("tx_hash", std::string()).empty())
            return {{"ok", false}, {"error", r.is_object() ? r.value("error", std::string("not sent")) : "lez_core didn't answer"}};
        return {{"ok", true}, {"tx", r["tx_hash"]}};
    }
};

// One request to a mint over libp2p. -> its JSON answer, or {"error"}.
json askMint(const mint::MintLink& link, const json& req, int timeoutMs = 30000) {
    logos::LpClient p2p("libp2p_module", kSelf);
    logos::CallError err;
    json args = {{"peerId", link.peer}, {"proto", kMintProto}, {"multiaddrs", json::array({link.addr})},
                 {"requestB64", b64std(req.dump())}, {"timeoutMs", timeoutMs}, {"maxSize", 1 << 20}};
    json r = parseReply(p2p.invoke("protocolRequest", json::array({args.dump()}), &err, timeoutMs + 15000));
    json v = valueOf(r);
    if (!v.is_object() || !v.contains("responseB64")) {
        const std::string e = errorText(r, err, "libp2p_module");
        return {{"error", err.code == "object_unavailable" ? "libp2p_module isn't loaded (it comes with Delivery)" : "can't reach the mint: " + e}, {"unreachable", true}};
    }
    std::string raw;
    if (!fromStdB64(v["responseB64"].get<std::string>(), raw)) return {{"error", "the mint's answer is damaged"}};
    json a = json::parse(raw, nullptr, false);
    return a.is_object() ? a : json{{"error", "the mint's answer is not JSON"}};
}

}  // namespace

// What the mint says to buyers about itself.
static json mintInfoOf(const State& d) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    json info = d->mint->info();
    const std::string addr = d->settings.value("publicAddr", d->serving.value("detectedAddr", std::string()));
    if (!addr.empty() && d->serving.contains("peerId")) { info["peer"] = d->serving["peerId"]; info["addr"] = addr; }
    info["rate"] = d->settings.value("rate", 100);
    const int64_t now = nowMs();
    for (auto& k : info["keysets"]) k["onSale"] = d->settings.value("mintEnabled", false) && !d->mint->paused && now < k.value("claimUntilMs", (int64_t)0);
    info["registry"] = kRegistryId;
    info["config"] = kRegistryConfig;
    return info;
}

static std::string mintLinkOf(const State& d) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    mint::MintLink ml;
    ml.mint = d->mintAuthType();
    ml.addr = d->settings.value("publicAddr", d->serving.value("detectedAddr", std::string()));
    ml.peer = d->serving.value("peerId", std::string());
    if (ml.peer.empty() || ml.addr.empty()) return "";
    return ml.encode();
}

// One buyer request to the mint.
static json handleMintRequest(const State& d, const json& req) {
    const std::string op = req.value("op", std::string());
    auto str = [&](const char* k) { return req.contains(k) && req[k].is_string() ? req[k].get<std::string>() : std::string(); };
    if (op == "info") return mintInfoOf(d);
    if (!d->settings.value("mintEnabled", false)) return {{"error", "this mint is not selling"}};
    if (op == "quote") {
        const int64_t n = req.contains("n") && req["n"].is_number_integer() ? req["n"].get<int64_t>() : 0;
        json r = d->mint->quote(str("keyset"), n, str("request"));
        d->cv.notify_all();   // the keeper readies the next deposit account
        return r;
    }
    if (op == "issue") {
        const std::string qid = str("quoteId");
        json c = d->mint->issueCheck(qid);
        if (!c.value("ok", false)) return c;
        int64_t bal = -1;
        if (c.value("state", std::string()) != "issued") {
            Lez lez;
            bal = lez.balance(hexOf(c.value("payTo", std::string())));
        }
        return d->mint->issue(qid, str("request"), bal);
    }
    if (op == "swap") return d->mint->swap(str("link"), str("request"));
    if (op == "refund") {
        json r = d->mint->refund(str("link"), str("payout"));
        d->cv.notify_all();   // the keeper pays it
        return r;
    }
    return {{"error", "unknown op " + op}};
}

// Answers buyers on the node the allocator serves on; mounts again when the node changes.
static void mintServeLoop(State d) {
    logos::LpClient p2p("libp2p_module", kSelf);
    logos::CallError err;
    std::string mountedOn;
    std::atomic<int> inFlight{0};
    while (!d->stop) {
        std::string peer;
        { std::lock_guard<std::recursive_mutex> l(d->m); peer = d->serving.value("state", std::string()) == "serving" ? d->serving.value("peerId", std::string()) : ""; }
        if (peer.empty()) { if (!d->nap(3000)) break; continue; }
        if (peer != mountedOn) {
            json r = parseReply(p2p.invoke("mountProtocol", json::array({kMintProto}), &err, 30000));
            json full = parseReply(r);
            const bool already = errorText(r, err, "libp2p_module").find("already mounted") != std::string::npos;
            if (!already && (!err.ok() || (full.is_object() && full.contains("success") && !full.value("success", false)))) {
                std::fprintf(stderr, "[mint] mounting %s failed: %s\n", kMintProto, errorText(r, err, "libp2p_module").c_str());
                std::lock_guard<std::recursive_mutex> l(d->m);
                d->keeper["protocol"] = "failed: " + errorText(r, err, "libp2p_module");
                if (!d->nap(15000)) break;
                continue;
            }
            mountedOn = peer;
            std::fprintf(stderr, "[mint] answering buyers on %s (%s)\n", kMintProto, peer.c_str());
            std::lock_guard<std::recursive_mutex> l(d->m);
            d->keeper["protocol"] = "serving";
        }
        json a = valueOf(p2p.invoke("protocolAcceptStream", json::array({json{{"proto", kMintProto}, {"timeoutMs", 2000}}.dump()}), &err, 5000));
        if (!a.is_object() || !a.contains("streamId")) continue;   // idle, or the node is going away
        const json sid = a["streamId"];
        if (inFlight.load() >= 16) {
            p2p.invoke("streamReleaseJson", json::array({json{{"streamId", sid}}.dump()}), &err, 10000);
            continue;
        }
        inFlight++;
        std::thread([d, sid, &inFlight] {
            logos::LpClient c("libp2p_module", kSelf);
            logos::CallError e;
            json rd = valueOf(c.invoke("streamReadLpJson", json::array({json{{"streamId", sid}, {"maxSize", 65536}, {"timeoutMs", 20000}}.dump()}), &e, 30000));
            json answer;
            std::string raw;
            if (!rd.is_object() || !rd.contains("dataB64") || !fromStdB64(rd["dataB64"].get<std::string>(), raw)) answer = {{"error", "unreadable request"}};
            else {
                json req = json::parse(raw, nullptr, false);
                answer = req.is_object() ? handleMintRequest(d, req) : json{{"error", "the request is not JSON"}};
                std::fprintf(stderr, "[mint] %s -> %s\n", req.is_object() ? req.value("op", std::string("?")).c_str() : "?",
                             answer.contains("error") ? answer["error"].dump().c_str() : answer.value("state", std::string("ok")).c_str());
            }
            c.invoke("streamWriteLpJson", json::array({json{{"streamId", sid}, {"dataB64", b64std(answer.dump())}}.dump()}), &e, 30000);
            c.invoke("streamReleaseJson", json::array({json{{"streamId", sid}}.dump()}), &e, 10000);
            inFlight--;
        }).detach();
    }
    while (inFlight.load() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

static void setKeeper(const State& d, const char* k, const json& v) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    d->keeper[k] = v;
}

// The mint's wallet in lez_core: its own config and storage under the module's data directory.
static bool openMintWallet(const State& d, Lez& lez, std::string& why) {
    std::string dir, pw, seq;
    {
        std::lock_guard<std::recursive_mutex> l(d->m);
        dir = d->dir + "/mint-wallet";
        if (!d->settings.contains("mintWalletPassword")) {
            d->settings["mintWalletPassword"] = randomBase32(24);
            d->saveSettings();
        }
        pw = d->settings["mintWalletPassword"];
        seq = sequencerUrl(d->settings);
    }
    std::filesystem::create_directories(dir);
    const std::string cfg = dir + "/wallet_config.json", storage = dir + "/storage.json";
    if (!std::filesystem::exists(cfg))
        writeJson(cfg, {{"sequencer_addr", seq}, {"sequencer", {{"sequencer_addr", seq}}}, {"sequencers", json::array({{{"sequencer_addr", seq}}})},
                        {"gas_limit", 10000000}, {"seq_poll_timeout", "30s"}, {"seq_tx_poll_max_blocks", 15}, {"seq_poll_max_retries", 10},
                        {"seq_block_poll_max_amount", 100}, {"multi_sequencer_client_config", {{"calibration_limit", 3}, {"distribution_limit", 1}}}});
    if (std::filesystem::exists(storage)) {
        json r = lez.call("open", json::array({cfg, storage, pw, true}), 120000);
        if (!lez.err.ok()) { why = lez.err.code == "object_unavailable" ? "lez_core isn't loaded; install the LEZ Core module" : "lez_core: " + lez.err.message; return false; }
        if (toUnits(r) == 0) return true;
        // Already open (this module was reloaded; lez_core kept running): fine if it is ours.
        std::string treasury;
        { std::lock_guard<std::recursive_mutex> l(d->m); treasury = d->settings.value("mintTreasury", std::string()); }
        json list = lez.call("list_accounts", json::array(), 30000);
        if (!treasury.empty() && list.is_array())
            for (const auto& a : list)
                if (a.is_object() && a.value("account_id", std::string()) == treasury) return true;
        why = "lez_core couldn't open the mint's wallet (code " + r.dump() + "); another wallet may be open in it";
        return false;
    }
    json words = lez.call("create_new", json::array({cfg, storage, pw, true}), 120000);
    if (!lez.err.ok()) { why = lez.err.code == "object_unavailable" ? "lez_core isn't loaded; install the LEZ Core module" : "lez_core: " + lez.err.message; return false; }
    if (!words.is_string() || words.get<std::string>().empty()) { why = "lez_core couldn't create the mint's wallet"; return false; }
    {
        // The recovery phrase, for the operator only (0600, beside the wallet).
        const std::string p = dir + "/recovery-phrase.txt";
        std::FILE* f = std::fopen(p.c_str(), "w");
        if (f) { ::fchmod(fileno(f), 0600); std::fputs((words.get<std::string>() + "\n").c_str(), f); std::fclose(f); }
    }
    // lez_core keeps a new wallet in memory until save().
    lez.call("save", json::array(), 60000);
    std::fprintf(stderr, "[mint] created the mint's wallet in %s (recovery phrase in recovery-phrase.txt)\n", dir.c_str());
    return true;
}

static void keeperLoop(State d) {
    Lez lez;
    std::string why;
    while (!d->stop && !openMintWallet(d, lez, why)) {
        setKeeper(d, "state", "failed");
        setKeeper(d, "error", why);
        std::fprintf(stderr, "[mint] wallet: %s\n", why.c_str());
        if (!d->nap(30000)) return;
    }
    if (d->stop) return;
    std::string treasury;
    {
        std::lock_guard<std::recursive_mutex> l(d->m);
        treasury = d->settings.value("mintTreasury", std::string());
    }
    if (treasury.empty()) {
        json a = lez.call("create_account_public", json::array(), 60000);
        if (!a.is_string() || a.get<std::string>().size() != 64) {
            setKeeper(d, "state", "failed");
            setKeeper(d, "error", "lez_core couldn't make the treasury account");
            return;
        }
        treasury = a;
        lez.call("save", json::array(), 60000);
        std::lock_guard<std::recursive_mutex> l(d->m);
        d->settings["mintTreasury"] = treasury;
        d->saveSettings();
    }
    // The treasury's initial key: what someone funds a fresh account with (wallet --to-initial-key).
    json ik = lez.call("get_public_account_initial_key", json::array({treasury}), 30000);
    setKeeper(d, "treasury", {{"account", base58Of(treasury)}, {"hex", treasury}, {"initialKey", ik.is_string() && !ik.get<std::string>().empty() ? "00" + ik.get<std::string>() : ""}});
    setKeeper(d, "state", "running");
    setKeeper(d, "error", nullptr);
    std::fprintf(stderr, "[mint] keeper running; treasury %s\n", base58Of(treasury).c_str());

    while (!d->stop) {
        json opts;
        { std::lock_guard<std::recursive_mutex> l(d->m); opts = d->settings.value("mintOptions", json::object()); }
        const int64_t poolSize = opts.value("poolSize", (int64_t)2);
        const int64_t reserve = opts.value("reserve", (int64_t)1'000'000);
        const int64_t topUpBelow = opts.value("topUpBelow", (int64_t)2 * kApproxCost), topUpTo = opts.value("topUpTo", (int64_t)4 * kApproxCost);
        std::vector<std::string> notes;
        int64_t tBal = lez.balance(treasury);
        auto note = [&](const std::string& s) { notes.push_back(s); std::fprintf(stderr, "[mint] %s\n", s.c_str()); };

        // 1. Deposit accounts: activated ones become ready; an activation that didn't go out (or
        //    didn't land in 5 minutes) is sent again; keep poolSize ready or activating.
        // A LEZ account has one transaction pending at a time (the mempool refuses a second with
        // "nonce already pending"), so the treasury sends at most one per round (20 s).
        bool treasurySent = false;
        auto activate = [&](const std::string& account) {
            if (treasurySent) return false;
            if (tBal < 20'000) { note("the treasury needs funds to open payment accounts (about 5,000 units each)"); return false; }
            json t = lez.transfer(treasury, hexOf(account), kActivation);
            d->mint->patchDeposit(account, t.value("ok", false) ? json{{"triedMs", nowMs()}, {"activationTx", t["tx"]}, {"lastError", nullptr}}
                                                                : json{{"triedMs", nowMs()}, {"lastError", t.value("error", std::string())}});
            if (!t.value("ok", false)) { note("activating a deposit account failed: " + t.value("error", std::string())); return false; }
            tBal -= 10'000;
            treasurySent = true;
            std::fprintf(stderr, "[mint] deposit account %s activating (tx %s)\n", account.c_str(), t["tx"].get<std::string>().c_str());
            return true;
        };
        for (const auto& dep : d->mint->deposits("activating")) {
            const int64_t b = lez.balance(hexOf(dep["account"]));
            if (b >= kActivation) d->mint->depositActivated(dep["account"], b);
            else if (b >= 0 && nowMs() - dep.value("triedMs", (int64_t)0) >= 5 * 60000 && !activate(dep["account"])) break;
        }
        const int64_t have = (int64_t)d->mint->deposits("ready").size() + (int64_t)d->mint->deposits("activating").size();
        for (int64_t i = have; i < poolSize && !d->stop && tBal >= 20'000; i++) {
            json a = lez.call("create_account_public", json::array(), 60000);
            if (!a.is_string() || a.get<std::string>().size() != 64) { note("lez_core couldn't make a deposit account"); break; }
            // Saved before anything is sent to it: lez_core keeps new keys in memory until save().
            lez.call("save", json::array(), 60000);
            const std::string acct = base58Of(a);
            d->mint->addDeposit(acct);
            if (!activate(acct)) break;
        }

        // 2. Paid deposit accounts: sweep into the treasury.
        for (const auto& dep : d->mint->deposits("paid")) {
            const std::string h = hexOf(dep["account"]);
            const int64_t b = lez.balance(h);
            if (b < 0) continue;
            if (b <= 2 * kSweepLeave) { d->mint->markSwept(dep["account"], ""); continue; }
            json t = lez.transfer(h, treasury, b - kSweepLeave);
            if (t.value("ok", false)) d->mint->markSwept(dep["account"], t["tx"]);
            else note("sweeping " + dep["account"].get<std::string>() + " failed: " + t.value("error", std::string()));
        }

        // 3. Refunds: from the treasury to the holder's account.
        for (const auto& r : d->mint->refundsDue()) {
            if (treasurySent) break;
            const int64_t amt = toUnits(r["amount"]);
            if (amt <= 0) continue;
            if (tBal - amt < 10'000) { note("the treasury can't pay refund " + r.value("id", std::string()) + " yet"); continue; }
            d->mint->markRefundSending(r["id"], true);
            json t = lez.transfer(treasury, hexOf(r["payout"]), amt);
            if (t.value("ok", false)) { d->mint->markRefundPaid(r["id"], t["tx"]); tBal -= amt; treasurySent = true; std::fprintf(stderr, "[mint] refund %s paid (tx %s)\n", r["id"].get<std::string>().c_str(), t["tx"].get<std::string>().c_str()); }
            else d->mint->markRefundSending(r["id"], false, t.value("error", std::string()));
        }

        // 4. The RLN payer (rln_lez_module's account, which pays registrations): keep it topped up.
        {
            logos::LpClient rl("rln_lez_module", kSelf);
            logos::CallError e;
            json b = parseReply(rl.invoke("get_native_balance", json::array({""}), &e, 20000));
            if (b.is_object() && b.contains("balance")) {
                const int64_t pBal = toUnits(b["balance"]);
                const std::string pHex = hexOf(b.value("account", std::string()));
                setKeeper(d, "payer", {{"account", base58Of(pHex)}, {"balance", std::to_string(pBal)}});
                if (pBal >= 0 && !pHex.empty() && pBal < topUpBelow && !treasurySent) {
                    const int64_t send = std::min(topUpTo - pBal, tBal - reserve - 10'000);
                    if (send >= kApproxCost / 4) {
                        json t = lez.transfer(treasury, pHex, send);
                        if (t.value("ok", false)) { tBal -= send; std::fprintf(stderr, "[mint] topped up the RLN payer by %lld (tx %s)\n", (long long)send, t["tx"].get<std::string>().c_str()); }
                        else note("topping up the RLN payer failed: " + t.value("error", std::string()));
                    } else note("the RLN payer is low and the treasury can't top it up");
                }
            }
        }
        setKeeper(d, "treasury", {{"account", base58Of(treasury)}, {"hex", treasury}, {"balance", std::to_string(lez.balance(treasury))},
                                  {"initialKey", d->keeper.contains("treasury") ? d->keeper["treasury"].value("initialKey", std::string()) : ""}});
        setKeeper(d, "notes", notes);
        setKeeper(d, "lastRunMs", nowMs());
        if (!d->nap(20000)) break;
    }
}

static void startMintThreads(const State& d) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    if (!d->settings.value("mintEnabled", false)) return;
    if (!d->keeperThread) { d->keeperThread = true; d->spawn([d] { keeperLoop(d); }); }
    if (!d->mintServerThread) { d->mintServerThread = true; d->spawn([d] { mintServeLoop(d); }); }
}

std::string RlnGifterCoreImpl::mintCreateKeyset(const std::string& optionsJson) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json o = json::parse(optionsJson.empty() ? "{}" : optionsJson, nullptr, false);
    if (o.is_string()) o = json::parse(o.get<std::string>(), nullptr, false);
    return d->mint->createKeyset(o).dump();
}

std::string RlnGifterCoreImpl::mintStart(const std::string& optionsJson) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json o = json::parse(optionsJson.empty() ? "{}" : optionsJson, nullptr, false);
    if (o.is_string()) o = json::parse(o.get<std::string>(), nullptr, false);
    if (!o.is_object()) return json{{"error", "options: expected a JSON object"}}.dump();
    for (const char* k : {"poolSize", "topUpBelow", "topUpTo", "reserve"})
        if (o.contains(k) && (!o[k].is_number_integer() || o[k].get<int64_t>() < 0)) return json{{"error", std::string(k) + ": a whole number"}}.dump();
    if (o.contains("poolSize") && o["poolSize"].get<int64_t>() > 20) return json{{"error", "poolSize: 0 to 20"}}.dump();
    {
        std::lock_guard<std::recursive_mutex> l(d->m);
        json cur = d->settings.value("mintOptions", json::object());
        for (auto it = o.begin(); it != o.end(); ++it) cur[it.key()] = it.value();
        d->settings["mintOptions"] = cur;
        d->settings["mintEnabled"] = true;
        d->saveSettings();
    }
    startMintThreads(d);
    std::lock_guard<std::recursive_mutex> l(d->m);
    return json{{"ok", true}, {"keeper", d->keeper},
                {"note", d->servingThread ? "Buyers are answered on the node the allocator serves on." : "Start serving (startServing) so buyers and claims can reach the mint."}}.dump();
}

std::string RlnGifterCoreImpl::mintInfo() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return mintInfoOf(d).dump();
}

std::string RlnGifterCoreImpl::mintLink() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    const std::string l = mintLinkOf(d);
    if (l.empty()) return json{{"error", "the mint has no address yet: start serving and wait until it serves"}}.dump();
    return json{{"ok", true}, {"link", l}}.dump();
}

std::string RlnGifterCoreImpl::mintRefundPaid(const std::string& refundId, const std::string& txHash) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->mint->markRefundPaid(refundId, txHash).dump();
}

// ---- buying -------------------------------------------------------------------------------------

static void setBuy(const State& d, const std::string& path, const json& v) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    d->buy[json::json_pointer(path)] = v;
}

// Fetch a mint's info (cached for the view). -> the info or {"error"}.
static json fetchMintInfo(const State& d, const mint::MintLink& ml, const std::string& linkText) {
    json info = askMint(ml, {{"op", "info"}});
    if (!info.contains("error") && info.value("mint", std::string()) != ml.mint) info = {{"error", "the peer answering is another mint (" + info.value("mint", std::string("?")) + ")"}};
    if (!info.contains("error")) {
        // Where claims go: the link's address, which reached it.
        info["peer"] = ml.peer;
        info["addr"] = ml.addr;
    }
    std::lock_guard<std::recursive_mutex> l(d->m);
    d->buy["mints"][linkText] = {{"state", info.contains("error") ? "failed" : "ready"}, {"checkedMs", nowMs()}, {"info", info}};
    return info;
}

std::string RlnGifterCoreImpl::mintOpen(const std::string& linkText) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    mint::MintLink ml;
    std::string why;
    if (!mint::MintLink::decode(linkText, ml, why)) return json{{"error", why}}.dump();
    const std::string key = ml.encode();
    {
        std::lock_guard<std::recursive_mutex> l(d->m);
        if (ml.mint == d->mintAuthType()) return json{{"error", "this is your own mint"}}.dump();
        d->buy["mints"][key] = {{"state", "asking"}, {"sinceMs", nowMs()}};
    }
    d->spawn([d, ml, key] { fetchMintInfo(d, ml, key); });
    return json{{"ok", true}, {"key", key}}.dump();
}

static json keysetOf(const json& info, const std::string& id) {
    if (info.contains("keysets") && info["keysets"].is_array())
        for (const auto& k : info["keysets"]) if (k.is_object() && k.value("id", std::string()) == id) return k;
    return json();
}

// One pass over the open orders: ask the mint whether each is paid; collect tokens.
static void pollOrders(const State& d) {
    for (const auto& o : d->tokens->orders(true)) {
        const std::string st = o.value("state", std::string());
        if (st != "awaiting_payment") continue;
        mint::MintLink ml;
        std::string why;
        if (!mint::MintLink::decode(o.value("mintLink", std::string()), ml, why)) continue;
        const std::string ref = o["ref"];
        json r = askMint(ml, {{"op", "issue"}, {"quoteId", o["quote"].value("quoteId", std::string())}, {"request", o.value("request", std::string())}});
        if (r.contains("error")) {
            const bool permanent = !r.value("unreachable", false);
            d->tokens->putOrder({{"ref", ref}, {"lastError", r["error"]}, {"checkedMs", nowMs()}});
            if (permanent && (r["error"].get<std::string>().rfind("no quote", 0) == 0 || r["error"].get<std::string>().find("isn't the request") != std::string::npos))
                d->tokens->putOrder({{"ref", ref}, {"state", "failed"}});
            continue;
        }
        if (r.value("state", std::string()) == "waiting") {
            d->tokens->putOrder({{"ref", ref}, {"received", r.value("received", std::string("0"))}, {"checkedMs", nowMs()}, {"lastError", nullptr}});
            continue;
        }
        if (r.value("state", std::string()) == "issued" && r.contains("signed")) {
            json f = d->tokens->finish(r["signed"]);
            if (f.value("ok", false)) {
                d->tokens->putOrder({{"ref", ref}, {"state", "done"}, {"tokens", f["tokens"]}, {"doneMs", nowMs()}, {"lastError", nullptr}, {"request", nullptr}});
                std::fprintf(stderr, "[gifter] order %s: %zu token(s) received\n", ref.c_str(), f["tokens"].size());
            } else {
                d->tokens->putOrder({{"ref", ref}, {"state", "failed"}, {"lastError", f.value("error", std::string("the mint's answer didn't check out"))}});
            }
        }
    }
}

static void ordersLoop(State d) {
    while (!d->stop) {
        pollOrders(d);
        bool any = false;
        for (const auto& o : d->tokens->orders()) any = any || o.value("state", std::string()) == "awaiting_payment";
        // Quick while something is open, idle otherwise (buy() wakes it).
        std::unique_lock<std::recursive_mutex> l(d->m);
        d->cv.wait_for(l, std::chrono::milliseconds(any ? 15000 : 120000), [&] { return d->stop.load() || d->ordersWake; });
        d->ordersWake = false;
    }
}

static void wakeOrders(const State& d) {
    std::lock_guard<std::recursive_mutex> l(d->m);
    d->ordersWake = true;
    if (!d->ordersThread) { d->ordersThread = true; d->spawn([d] { ordersLoop(d); }); }
    d->cv.notify_all();
}

std::string RlnGifterCoreImpl::buy(const std::string& linkText, const std::string& keysetId, const std::string& n) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    mint::MintLink ml;
    std::string why;
    if (!mint::MintLink::decode(linkText, ml, why)) return json{{"error", why}}.dump();
    int64_t count = 0;
    try { count = std::stoll(n); } catch (...) { return json{{"error", "n: a whole number"}}.dump(); }
    if (count < 1 || count > 100) return json{{"error", "n: 1 to 100 tokens"}}.dump();
    const std::string key = ml.encode();
    const std::string tmpRef = "new-" + randomBase32(6);
    d->tokens->putOrder({{"ref", tmpRef}, {"mintLink", key}, {"keyset", keysetId}, {"n", count}, {"state", "quoting"}});
    d->spawn([d, ml, key, keysetId, count, tmpRef] {
        auto fail = [&](const std::string& e) { d->tokens->putOrder({{"ref", tmpRef}, {"state", "failed"}, {"lastError", e}}); };
        json info = fetchMintInfo(d, ml, key);
        if (info.contains("error")) return fail(info["error"]);
        json p = d->tokens->prepare(info, keysetId, count);
        if (!p.value("ok", false)) return fail(p.value("error", std::string("couldn't prepare the tokens")));
        const std::string ref = p["ref"];
        json q;
        for (int i = 0; i < 12 && !d->stop; i++) {   // a mint readying a deposit account answers "retry"
            q = askMint(ml, {{"op", "quote"}, {"keyset", keysetId}, {"n", count}, {"request", p["request"]}});
            if (!q.value("retry", false)) break;
            d->tokens->putOrder({{"ref", tmpRef}, {"lastError", q.value("error", std::string())}});
            if (!d->nap(15000)) return;
        }
        if (!q.value("ok", false)) { d->tokens->dropOrder(ref); return fail(q.value("error", std::string("the mint gave no quote"))); }
        d->tokens->dropOrder(tmpRef);
        d->tokens->putOrder({{"ref", ref}, {"mintLink", key}, {"mint", ml.mint}, {"keyset", keysetId}, {"n", count}, {"request", p["request"]},
                             {"quote", q["quote"]}, {"terms", keysetOf(info, keysetId)}, {"state", "awaiting_payment"}});
        std::fprintf(stderr, "[gifter] order %s: pay %s to %s\n", ref.c_str(), q["quote"]["amount"].get<std::string>().c_str(), q["quote"]["payTo"].get<std::string>().c_str());
        wakeOrders(d);
    });
    return json{{"ok", true}, {"ref", tmpRef}, {"note", "Asking the mint for a quote; status().buy.orders follows it."}}.dump();
}

std::string RlnGifterCoreImpl::orderPay(const std::string& ref, const std::string& fromAccount) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json o = d->tokens->order(ref);
    if (o.is_null()) return json{{"error", "no order " + ref}}.dump();
    if (o.value("state", std::string()) != "awaiting_payment") return json{{"error", "this order is " + o.value("state", std::string())}}.dump();
    if (o.contains("payTx")) return json{{"error", "this order was already paid from here (tx " + o["payTx"].get<std::string>() + ")"}}.dump();
    const std::string from = hexOf(fromAccount), to = hexOf(o["quote"].value("payTo", std::string()));
    const int64_t amount = toUnits(o["quote"]["amount"]);
    if (from.empty()) return json{{"error", "fromAccount: a LEZ public account id"}}.dump();
    if (to.empty() || amount <= 0) return json{{"error", "the order's quote is damaged"}}.dump();
    d->tokens->putOrder({{"ref", ref}, {"paying", true}, {"payError", nullptr}});
    d->spawn([d, ref, from, to, amount] {
        Lez lez;
        json t = lez.transfer(from, to, amount);
        if (t.value("ok", false)) d->tokens->putOrder({{"ref", ref}, {"paying", false}, {"payTx", t["tx"]}, {"paidFrom", base58Of(from)}});
        else d->tokens->putOrder({{"ref", ref}, {"paying", false}, {"payError", t.value("error", std::string())}});
        wakeOrders(d);
    });
    return json{{"ok", true}}.dump();
}

std::string RlnGifterCoreImpl::orderCancel(const std::string& ref) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json o = d->tokens->order(ref);
    if (o.is_null()) return json{{"error", "no order " + ref}}.dump();
    if (o.contains("payTx") && o.value("state", std::string()) != "done") return json{{"error", "this order was paid; wait for its tokens"}}.dump();
    return d->tokens->dropOrder(ref).dump();
}

std::string RlnGifterCoreImpl::lezAccounts() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    {
        std::lock_guard<std::recursive_mutex> l(d->m);
        if (d->lezBusy) return d->buy.value("lez", json::object()).dump();
        d->lezBusy = true;
    }
    d->spawn([d] {
        Lez lez;
        json list = lez.call("list_accounts", json::array(), 30000);
        json out = {{"checkedMs", nowMs()}, {"accounts", json::array()}};
        if (!lez.err.ok()) out["error"] = lez.err.code == "object_unavailable" ? "The LEZ wallet (lez_core) isn't installed." : "lez_core: " + lez.err.message;
        else if (!list.is_array() || list.empty()) out["error"] = "No LEZ wallet is open. Open the LEZ App and unlock your wallet.";
        else
            for (const auto& a : list) {
                if (!a.is_object() || !a.value("is_public", false)) continue;
                const std::string h = a.value("account_id", std::string());
                out["accounts"].push_back({{"hex", h}, {"account", base58Of(h)}, {"balance", std::to_string(lez.balance(h))}});
            }
        std::lock_guard<std::recursive_mutex> l(d->m);
        d->buy["lez"] = out;
        d->lezBusy = false;
    });
    std::lock_guard<std::recursive_mutex> l(d->m);
    return d->buy.value("lez", json::object()).dump();
}

std::string RlnGifterCoreImpl::tokenList() {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json out = d->tokens->list();
    std::lock_guard<std::recursive_mutex> l(d->m);
    for (auto& t : out)
        if (d->buy.contains("tokenOps") && d->buy["tokenOps"].contains(t.value("id", std::string()))) t["op"] = d->buy["tokenOps"][t.value("id", std::string())];
    return out.dump();
}

std::string RlnGifterCoreImpl::tokenExport(const std::string& idOrIndex) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->exportLink(idOrIndex).dump();
}

std::string RlnGifterCoreImpl::tokenShare(const std::string& idOrIndex) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->shareLink(idOrIndex).dump();
}

std::string RlnGifterCoreImpl::tokenImport(const std::string& link) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    return d->tokens->importLink(link).dump();
}

// The mint a held token is from, as a link.
static bool tokenMint(const State& d, const std::string& idOrIndex, json& t, mint::MintLink& ml, std::string& why) {
    t = d->tokens->tokenInfo(idOrIndex);
    if (!t.value("ok", false)) { why = t.value("error", std::string("no such token")); return false; }
    ml.mint = t.value("mint", std::string());
    ml.peer = t.value("peer", std::string());
    ml.addr = t.value("addr", std::string());
    if (ml.peer.empty() || ml.addr.empty()) { why = "this token's link has no mint address"; return false; }
    return true;
}

std::string RlnGifterCoreImpl::tokenSwap(const std::string& idOrIndex) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json t;
    mint::MintLink ml;
    std::string why;
    if (!tokenMint(d, idOrIndex, t, ml, why)) return json{{"error", why}}.dump();
    if (t.value("state", std::string()) != "held") return json{{"error", "this token is " + t.value("state", std::string())}}.dump();
    const std::string id = t["id"];
    setBuy(d, "/tokenOps/" + id, {{"op", "swap"}, {"state", "working"}, {"sinceMs", nowMs()}});
    d->spawn([d, ml, id] {
        auto done = [&](const std::string& st, const std::string& msg) { setBuy(d, "/tokenOps/" + id, {{"op", "swap"}, {"state", st}, {"message", msg}, {"doneMs", nowMs()}}); };
        json info = fetchMintInfo(d, ml, ml.encode());
        if (info.contains("error")) return done("failed", info["error"]);
        json p = d->tokens->swapPrepare(id, info);
        if (!p.value("ok", false)) return done("failed", p.value("error", std::string()));
        json r = askMint(ml, {{"op", "swap"}, {"link", p["link"]}, {"request", p["request"]}});
        if (!r.value("ok", false)) return done("failed", r.value("error", std::string("the mint refused")));
        json f = d->tokens->finish(r["signed"]);
        if (!f.value("ok", false)) return done("failed", f.value("error", std::string()));
        done("done", "Swapped: the old link is void; the new token is " + f["tokens"][0].get<std::string>() + ".");
    });
    return json{{"ok", true}}.dump();
}

std::string RlnGifterCoreImpl::tokenRefund(const std::string& idOrIndex, const std::string& payoutAccount) {
    State d = this->d->s;
    open(d, instancePersistencePath());
    json t;
    mint::MintLink ml;
    std::string why;
    if (!tokenMint(d, idOrIndex, t, ml, why)) return json{{"error", why}}.dump();
    if (t.value("state", std::string()) != "held") return json{{"error", "this token is " + t.value("state", std::string())}}.dump();
    leztx::Id acct{};
    if (!leztx::parseAccount(payoutAccount, acct) && hexOf(payoutAccount).empty()) return json{{"error", "payoutAccount: a LEZ public account id"}}.dump();
    const std::string payout = leztx::parseAccount(payoutAccount, acct) ? leztx::base58(acct) : base58Of(hexOf(payoutAccount));
    const std::string id = t["id"], link = t["link"];
    setBuy(d, "/tokenOps/" + id, {{"op", "refund"}, {"state", "working"}, {"sinceMs", nowMs()}});
    d->spawn([d, ml, id, link, payout] {
        json r = askMint(ml, {{"op", "refund"}, {"link", link}, {"payout", payout}});
        if (r.value("ok", false)) {
            d->tokens->setState(id, "refunded");
            setBuy(d, "/tokenOps/" + id, {{"op", "refund"}, {"state", "done"}, {"refund", r["refund"]}, {"message", r.value("note", std::string())}, {"doneMs", nowMs()}});
        } else
            setBuy(d, "/tokenOps/" + id, {{"op", "refund"}, {"state", "failed"}, {"message", r.value("error", std::string("the mint refused"))}, {"doneMs", nowMs()}});
    });
    return json{{"ok", true}}.dump();
}
