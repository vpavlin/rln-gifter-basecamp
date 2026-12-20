#pragma once

#include <string>
#include "logos_module_context.h"

struct RlnGifterCorePrivate;

/**
 * RlnGifterCoreImpl - your own RLN membership gifter, run from Basecamp.
 *
 * Giving: it runs the official allocator (membership_allocation_module) on a libp2p node, paid by
 * Basecamp's RLN wallet (rln_lez_module's payer), and answers the allocator's auth question itself
 * (auth vector "gift-code"): a claim must carry one of your gift codes. You make a gift, send its
 * link to someone (a chat DM, a QR code), and their Basecamp claims a membership with it.
 *
 * Receiving: redeem(link) asks the gifter named in a link, through rln_module (the membership is
 * then the one Delivery uses).
 *
 * Module glue rules: every public method returns a JSON string, no default arguments, at most
 * 4 arguments, no trailing comments on declarations.
 */
class RlnGifterCoreImpl : public LogosModuleContext
{
public:
    RlnGifterCoreImpl();
    ~RlnGifterCoreImpl() override;

    // Everything the view shows: {"serving": {state, error?, peerId, listen, publicAddr, port, rate},
    // "wallet": {...}, "counts": {...}, "paused", "redeem": {...}, "registry", "config"}.
    std::string status();

    // Start giving. optionsJson: {"port"?: 9111, "publicAddr"?: "/ip4/1.2.3.4/tcp/9111", "rate"?: 100}.
    // Runs in the background; status().serving says how far it got. Remembered: Basecamp starts it again.
    std::string startServing(const std::string& optionsJson);

    // Refuse every claim (on = "1") or accept again ("0"). The allocator keeps running.
    std::string setPaused(const std::string& on);

    // The address put in links, when the one detected is not reachable by others ("" = detected).
    std::string setPublicAddr(const std::string& multiaddr);

    // A new gift: label (for you only), valid days 1..365, uses 1..1000. -> {"ok", "gift": {..., "link"}}.
    std::string createGift(const std::string& label, const std::string& validDays, const std::string& uses);

    // All gifts, newest first, each with its state and link.
    std::string listGifts();

    std::string revokeGift(const std::string& id);
    std::string removeGift(const std::string& id);

    // Read the wallet again (payer, balance, readiness). Background; status().wallet shows it.
    std::string refreshWallet();

    // The allocator's auth question (auth vector "gift-code"). requestJson: {"auth_type", "payload_hex",
    // "domain", "action_hex", "config"?} -> {"ok", "reason"?, "nullifier"?, "identity"?, "scheme"?} or {"error"}.
    std::string verify_auth(const std::string& requestJson);

    // Claim a membership with a gift link (someone else's gifter). Background; status().redeem follows it.
    std::string redeem(const std::string& link);

private:
    RlnGifterCorePrivate* d;
};
