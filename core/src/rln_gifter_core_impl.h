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

    // ---- mint mode (prototype): sell memberships as blind-signed bearer tokens ----

    // A new keyset. optionsJson: {"price", "rate"?, "claimMinutes" | "claimUntilMs", "refundMinutes"?, "refundFee"?}.
    std::string mintCreateKeyset(const std::string& optionsJson);

    // What buyers need (paste it to them): mint auth type, payTo, keysets (id, K, terms), address hint.
    std::string mintInfo();

    // The LEZ account purchases are paid to ("" = the RLN wallet's account).
    std::string mintSetPayTo(const std::string& account);

    // A quote for n tokens: {quoteId, amount (pay exactly this), payTo, expiresMs}.
    std::string mintQuote(const std::string& keysetId, const std::string& n);

    // Check the payment on chain (LEZ sequencer) and sign the request's blinded points. -> {"signed"}.
    std::string mintIssue(const std::string& quoteId, const std::string& txHash, const std::string& request);

    // A held token (its link) for a fresh one in the same keyset; request from tokenSwapPrepare. -> {"signed"}.
    std::string mintSwap(const std::string& tokenLink, const std::string& request);

    // A token back, in its keyset's refund window: recorded as owed to payoutAccount (the operator pays it out).
    std::string mintRefund(const std::string& tokenLink, const std::string& payoutAccount);

    // The operator paid an owed refund (txHash of the payout).
    std::string mintRefundPaid(const std::string& refundId, const std::string& txHash);

    // Buyer side: blind n token secrets for a keyset of mintInfoJson. -> {"request"} for the mint (via whoever pays).
    std::string tokenPrepare(const std::string& mintInfoJson, const std::string& keysetId, const std::string& n);

    // Buyer side: the mint's answer. Checks every DLEQ proof against the published key, unblinds, keeps.
    std::string tokenFinish(const std::string& signedBlob);

    // Buyer side: held tokens (no secrets).
    std::string tokenList();

    // Buyer side: a token as a link (id or index), to give away or to claim with redeem.
    std::string tokenExport(const std::string& idOrIndex);

    // Keep a token link received from someone (to swap it, cutting the giver out).
    std::string tokenImport(const std::string& link);

    // A request to swap a held token for a fresh one: {"request", "link"} for mintSwap. mintInfoJson
    // ("" for a token bought here) gives the keyset's key for a token imported from a link.
    std::string tokenSwapPrepare(const std::string& idOrIndex, const std::string& mintInfoJson);

private:
    RlnGifterCorePrivate* d;
};
