# RLN Gifter

Give RLN memberships from your own Basecamp.

Sending on Logos Messaging needs an RLN membership. With RLN Gifter you make a **gift link**, send it
to someone in a private message (a Logos Chat DM, or a QR code in person), and their Basecamp claims
a membership with it. Your Basecamp's RLN wallet pays for the registration.

It is a Basecamp app in two modules:

| Module | What |
|---|---|
| `core/` → `rln_gifter_core` | The gift book (codes, claims), the allocator on Basecamp's libp2p node, the wallet readout, and redeeming a link |
| `ui/` → `rln_gifter` | The view: **Give** (your gifter, the wallet, your gifts) and **Receive** (paste a link, claim) |

## How it works

- **Giving** runs the official RLN allocator, `membership_allocation_module`. It sits on
  `libp2p_module`'s node, the one Delivery already starts for peer discovery. Every registration is
  paid by `rln_lez_module`'s payer: the same Basecamp wallet that pays for your own membership.
- **Who may claim** is decided by this app. The allocator hands each claim to `rln_gifter_core`
  through an auth vector of its own, `gift-<gifter id>` (8 random characters, fixed per install).
  A claim must carry one of your gift codes: 16 random bytes, valid for 1–365 days and 1–1000
  claims. You can revoke a gift, or pause the gifter.
- **Finding the gifter.** The allocator advertises (registry, `gift-<id>`) on the network's service
  discovery, so the claimant finds your gifter by its name. A peer id can't be used: Delivery's
  libp2p node gets a new one at every start. A link also carries the address it was made at, as a
  hint.
- **Claiming** needs only what Basecamp already has for Delivery: `rln_module` registers a
  membership for its own identity, delegated to the gifter, with the code as the auth payload.

A gift link looks like this:

```
logos-rln-gift:1?t=gift-<id>&k=<code>[&rate=<n>][&r=<registry>&c=<registry config>][&p=<peer>&a=<multiaddr>]
```

## What a code proves, and what it doesn't

The code is a bearer secret. Whoever holds the link can claim, as many times as the gift allows.
Send it privately: in an end-to-end encrypted chat only the person you are talking to can read it,
which in practice ties the gift to their chat identity. Logos Chat can't sign with a chat identity
today, so a stronger rule ("only chat ID X") needs that first.

## Where it runs best

The gifter needs to be reachable and findable:

- **In Basecamp** it uses the libp2p node Delivery starts (a second node would break Delivery's
  discovery). That node listens on 127.0.0.1 only and gets a new peer id and port at every
  Basecamp start, so others can't reach it. Until that changes, start Basecamp with
  `LIBP2P_MODULE_CONFIG='{"addrs":["/ip4/0.0.0.0/tcp/9112"],"privKey":"08021220<64 hex>"}'`
  (a public listen address and a fixed key) and set the public address in the gifter.
- **Headless** (`startServing {"ownNode": true, "port": 9111, "publicAddr": "/ip4/…/tcp/9111"}`
  in a logosctl session) it runs its own node with a fixed key and port: links stay valid. This is
  the dependable way to run a gifter today (a VPS or a home server).

## Reachability

The claimant's client dials your gifter directly. Behind a home router, forward a port and enter
your public address under **Give a membership → Show technical details**. The claimant's client
(`membership_allocation_client_module`) doesn't turn on libp2p's circuit-relay client today, so a
relay can't stand in for the port forward yet.

## Tested

2026-12-20, logos.test / devnet-0.4-relay, official rln_module 0.20.3, rln_lez_module 6.3.2,
membership_allocation_module 0.1.3, membership_allocation_client_module 0.3.5, libp2p_module 1.1.2:

- A headless gifter on a VPS (own node, public address) and fresh recipient sessions on another machine.
- Two claims granted (registry leaves 172 and 173), active 80–180 s after the link was pasted.
- A second claim with a spent link: "The gifter refused: this gift has already been claimed." Nothing was registered.
- Reloading the core module while serving: it serves again on the same node and peer id.
- A link without an address: refused with "no allocator advertises …". The fleet's Kademlia port
  (30304) was closed on all six logos.test nodes during the test, so nobody could advertise or look
  up, including the network's own allocator.

Chat (chat_module 0.4.1, delivery_module 0.4.2), same day:

- A (membership + gifter) sent a DM with a gift link to B (no membership, empty wallet). B received it.
- B's reply before claiming didn't arrive, though Chat reported it as sent.
- B claimed the link from the DM: active in about a minute (leaf 175).
- After a restart B could send, in a NEW conversation (Chat 0.4.1 keeps earlier ones read-only).
  Messages then flowed both ways.

Full report with screenshots and the issues found:
https://data.vpavlin.xyz/reviews/rln-gifter-2026-12-20/

## Mint mode (prototype)

On branch `blind-mint`. Beside gift links, `rln_gifter_core` can run a **mint**: it sells
memberships as blind-signed bearer tokens. Someone pays the mint on LEZ and gets tokens; a token is
a link anyone can claim a membership with, once. The mint can't tell which purchase a claimed token
came from.

### How it works

It is Cashu-style ecash (blind Diffie-Hellman key exchange) on ristretto255, libsodium only
(`core/src/bdhke.*`):

- **Keysets.** A keyset is a mint key `k` (public `K = k·G`) and its terms: price, rate, claim-until,
  refund-until, refund fee. Its id is a hash of `K` and the terms, so a buyer can check that the key
  and terms they were shown are the published ones. Expiry is per keyset, never per token (a
  per-token date would mark each token). A new price, rate or period means a new keyset; old ones
  keep their windows.
- **Buying.** The buyer picks a secret `x` per token, computes `Y = hash_to_curve(x)` and sends a
  blinded `B_ = Y + r·G`. The mint returns `C_ = k·B_` and a DLEQ proof (Chaum-Pedersen,
  Fiat-Shamir) that it used the same `k` as the published `K`. The buyer checks the proof and
  unblinds `C = C_ − r·K`. The token is `(keyset, x, C)`. The proof stops a mint from signing one
  buyer with a key of their own to recognise their tokens later.
- **Claiming** uses the allocator as gift links do, under a second auth type, `mint-<id>`. The
  auth payload is the token. `verify_auth` checks the keyset exists and is in its claim period,
  `C == k·Y`, and `x` is unspent. The nullifier is `SHA-256(x)`, the identity is the keyset id, and
  the scheme is `rln-mint-bdhke`. The same claim asked again (the allocator retrying) gets the same
  verdict. `redeem(link)` takes token links too.
- **What the mint keeps** (`mint.json`, mode 0600): keysets (with `k`), quotes, the payment tx hashes
  it has used, the spent set (`SHA-256(x)` + kind + the claim's action), owed refunds, and counters.
  From an issue it keeps the quote and the payment only. It keeps no blinded point, no signature,
  no request id. A spent record holds `SHA-256(x)`, a value the mint never saw when it issued.

### The flows

The purchase travels as pasted text for now (`rlnmint-req1.…` and `rlnmint-sig1.…` blobs). A
network protocol between buyer and mint is future work.

| Step | Who | Call |
|---|---|---|
| Publish | mint | `mintCreateKeyset {"price","rate","claimMinutes"\|"claimUntilMs","refundMinutes","refundFee"}`, then `mintInfo` (JSON to give buyers) |
| Blind | buyer | `tokenPrepare(mintInfo, keysetId, n)` → request blob (x and r stay in `tokens.json`) |
| Quote | mint | `mintQuote(keysetId, n)` → `{quoteId, amount, payTo}` |
| Pay | buyer | LEZ native transfer of **exactly** `amount` to `payTo`, from any account (e.g. `wallet auth-transfer send`) → tx hash |
| Issue | mint | `mintIssue(quoteId, txHash, request)` → answer blob |
| Unblind | buyer | `tokenFinish(answer)` → tokens; `tokenExport(i)` → `logos-rln-token:1?t=mint-…&s=<keyset>&x=…&c=…[&p=…&a=…]` |
| Claim | anyone | `redeem(link)` |
| Swap | holder | `tokenImport(link)`, `tokenSwapPrepare(id, mintInfo)` → `mintSwap(link, request)` → `tokenFinish` |
| Refund | holder | `mintRefund(link, payoutAccount)` in the refund window; the operator pays, then `mintRefundPaid(id, txHash)` |

- **Claimer-made tokens.** The claimer runs `tokenPrepare` and sends the request to whoever pays.
  The payer gets a quote, pays, has the mint issue, and passes the answer back. Only the claimer can
  finish it, and the payer never sees `x`.
- **Swap.** Whoever holds a token link can exchange it for a fresh token in the same keyset (free in
  the prototype). That cuts out the giver, who also knows the old link.
- **Checking a payment.** `mintIssue` reads the LEZ sequencer itself over JSON-RPC (`getTransaction`
  + `getBlock`, from `LEE_WALLET_HOME_DIR/wallet_config.json`, else `https://testnet.lez.logos.co/`).
  It checks that the transaction hashes to the given id, that it is a native transfer
  (`core/src/lez_tx.*`, the LEZ v0.4.1 borsh layout) to `payTo` of exactly the quote's amount, made
  no earlier than the quote, and that its block receipt says it executed. A reverted transfer is
  included and still pays its fee, so inclusion alone proves nothing. The mint also checks that the
  hash wasn't used before. The quote's amount is `n·price` plus a small random tag that is unique
  among open quotes. So a payment seen on chain can't be redeemed with someone else's quote. One
  quote is issued once.
- **Refunds** are accepted only in `[claimUntil, refundUntil)` and only for unspent tokens. The
  amount is the price minus the keyset's refund fee. `rln_lez_module` can only send registrations,
  so the mint records what it owes (`status().mint.refundsOwed`). The operator pays it with the LEZ
  wallet CLI and marks it paid.
- **Accounting** (`status().mint`): per keyset its price, phase, sold, claimed, refunded, swapped,
  outstanding (= sold − claimed − refunded; a swap spends one token and issues one), and margin per
  claim against the ~75M membership cost. It also shows owed refunds and their total.

### Tested

Unit tests (`core/test/mint_test.cpp`, ASan + UBSan, 103 checks):

- the BDHKE round trip;
- DLEQ verification, and refusal of a tampered proof;
- a mint signing with another key (caught by the proof against the published `K`);
- non-canonical, negative and identity points and non-canonical scalars, all refused;
- a keyset whose id doesn't match its key or terms;
- the claim, refund and expired windows; double spend; swap, including an imported link;
- payment matching (wrong account, wrong amount, older than the quote, reused tx, one issue per quote);
- persistence across a reload, with files at mode 0600;
- parsing a captured testnet transfer, a reverted transaction and their blocks.

A **privacy test** checks that after issuing, the mint's state holds no `x`, `Y`, `B_`, `C_`, `C`,
nullifier or request id. An issue record has only quote and payment fields, and no claim nullifier
appears in any issue record.

End to end on the LEZ testnet, 2026-12-20: a headless mint on a VPS (own node, `mint-7m9netsv`),
a buyer and fresh claimers with empty wallets on another machine, purchases paid with the LEZ v0.4.1
wallet CLI:

| Case | Result |
|---|---|
| (a) bearer token: bought (tx `3295388d…`, block 24146), link given, claimed | active, **leaf 176** |
| (b) claimer-made: claimer blinded, giver paid (tx `f07b2be1…`, block 24155) and had it issued; giver's `tokenFinish` refused | active, **leaf 177** |
| (c) the token from (a) claimed again | "The mint refused: this token has already been claimed." |
| (d) a token claimed after its keyset's claim period | "The mint refused: this token's claim period has ended." |
| (e) refund during the claim period / in the window / again / after the window | "refunds for this keyset open when its claim period ends" / owed 900000 (price 1M − fee 100k) / "this token was refunded" / "the refund period for this keyset has ended" |
| (e) operator payout | 1,800,000 paid with the wallet CLI (tx `9a6f5f7f…`), both refunds marked paid |
| (f) the recipient of a bearer link swapped it; the old link claimed | "The mint refused: this token was swapped for another." The fresh token was later refunded. |
| (g) the mint's `mint.json` against every x, C, B_, C_ and request id of the run (from all token wallets and blobs) | no match; no nullifier in any issue record |
| payment checks | another transfer (12,345) for a quote: "the payment is 12345, the quote asks for exactly 80036721"; the same tx again: "this payment has already been used for tokens" |

### Limits

- **Custodial trust.** Buyers trust the mint to issue after they pay and to honour tokens and refunds.
  The DLEQ proof only shows that the mint used its published key.
- **Purchase transport is paste-based.** The text blobs are passed by hand. There is no
  buyer↔mint protocol yet, and no way to fetch a lost answer again (the mint keeps no signatures
  on purpose).
- **Refunds are paid by hand.** The module can't send LEZ transfers.
- **Payment parsing is tied to LEZ v0.4.1's transaction layout.** A privacy-preserving
  transaction earlier in the same block hides a payment's receipt index. Such a payment is then
  accepted only if every transaction in its block succeeded. Bedrock finality isn't waited for
  (the status is reported).
- **The swap is free, and the spent set grows without bound** (one hash per token).
- **No view (UI) for mint mode yet.** It is driven with `logosctl call`. The existing view
  ignores the new status fields.

## Build and test

```sh
core/test/run.sh                       # the gift book and the mint (no Qt, no Logos SDK)
(cd core && nix build .#lgx-portable)  # rln_gifter_core
(cd ui && nix build .#lgx-portable)    # rln_gifter
```

## License

MIT or Apache-2.0, at your option.
