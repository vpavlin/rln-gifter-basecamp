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

    // Claim a membership with a gift link or a mint token link. Background; status().redeem follows it.
    std::string redeem(const std::string& link);

    // ---- mint mode: sell memberships as blind-signed bearer tokens ----
    // The mint answers buyers on its libp2p node (protocol /logos/rln-mint/1.0.0) and is paid into
    // a fresh LEZ deposit account per order, held in its own wallet in lez_core. See README "Mint mode".

    // A new keyset. optionsJson: {"price", "rate"?, "claimMinutes" | "claimUntilMs", "refundMinutes"?, "refundFee"?}.
    std::string mintCreateKeyset(const std::string& optionsJson);

    // Turn the mint on: opens (or creates) its wallet in lez_core, keeps deposit accounts ready, sweeps
    // payments, tops up the RLN payer, pays refunds, and answers buyers once the node serves.
    // optionsJson: {"poolSize"?: 2, "topUpBelow"?: units, "topUpTo"?: units, "reserve"?: units}.
    std::string mintStart(const std::string& optionsJson);

    // What buyers see: mint id, keysets (id, K, terms), address.
    std::string mintInfo();

    // The link buyers open: logos-rln-mint:1?m=…&p=…&a=…
    std::string mintLink();

    // An owed refund the operator paid by hand (txHash of the payout); the mint pays them itself otherwise.
    std::string mintRefundPaid(const std::string& refundId, const std::string& txHash);

    // ---- buying ----

    // Ask a mint (its link) for its keysets. Background; status().buy.mints[link] shows them.
    std::string mintOpen(const std::string& mintLink);

    // Buy n tokens of a keyset: blind them, get a quote (a deposit account and the amount), then
    // wait for the payment and collect the tokens. Background; status().buy.orders follows it.
    std::string buy(const std::string& mintLink, const std::string& keysetId, const std::string& n);

    // Pay an order from this Basecamp's LEZ wallet (lez_core, e.g. the LEZ App's): fromAccount is a
    // public account id (hex or base58). Background; the order shows "payTx" or "payError".
    std::string orderPay(const std::string& ref, const std::string& fromAccount);

    // Forget an order that was never paid (its blinding factors go too).
    std::string orderCancel(const std::string& ref);

    // The LEZ wallet's public accounts and balances (lez_core). Background; status().buy.lez shows them.
    std::string lezAccounts();

    // Held tokens (no secrets).
    std::string tokenList();

    // A token as a link (id or index), to give away or to claim with redeem.
    std::string tokenExport(const std::string& idOrIndex);
    // tokenExport that also records the link as handed out (shown as "Shared …" in the list).
    std::string tokenShare(const std::string& idOrIndex);

    // Keep a token link received from someone (to swap or refund it later).
    std::string tokenImport(const std::string& link);

    // Swap a held token for a fresh one at its mint (cuts out whoever else knows the old link). Background.
    std::string tokenSwap(const std::string& idOrIndex);

    // Hand a held token back in its keyset's refund window; the mint pays price − fee to payoutAccount. Background.
    std::string tokenRefund(const std::string& idOrIndex, const std::string& payoutAccount);

private:
    RlnGifterCorePrivate* d;
};
