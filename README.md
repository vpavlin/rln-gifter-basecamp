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
memberships as blind-signed bearer tokens. Someone pays the mint in LEZ and gets tokens; a token is
a link anyone can claim a membership with, once. The mint can't tell which purchase a claimed token
came from.

The whole flow runs with what exists today. It needs no memo field, no paste step and no new module
method: `libp2p_module` carries the buyer↔mint protocol, and `lez_core` (the LEZ App's wallet module)
holds the mint's accounts and pays for the buyer.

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
- **Paying: one deposit account per order.** LEZ transfers carry no memo, so the mint can't tell
  whose payment is whose on a shared account. Instead every quote gets its own fresh LEZ public
  account, created in the mint's `lez_core` wallet. A fresh account must be *admitted* before an
  ordinary transfer from someone else can land in it, so the mint first sends it 1 unit from its
  treasury. The balance after that is the baseline. The order is paid once the balance reaches
  baseline + `n·price`. Nothing has to be matched by amount, tag or tx hash.
- **Claiming** uses the allocator as gift links do, under a second auth type, `mint-<id>`. The
  auth payload is the token. `verify_auth` checks the keyset exists and is in its claim period,
  `C == k·Y`, and `x` is unspent. The nullifier is `SHA-256(x)`, the identity is the keyset id, and
  the scheme is `rln-mint-bdhke`. `redeem(link)` takes token links too.
- **What the mint keeps** (`mint.json`, mode 0600): keysets (with `k`); quotes (keyset, n, amount,
  deposit, baseline, state and `SHA-256` of the blinded request, so that a lost answer can be
  re-signed for the same request and no other); deposit accounts; the spent set (`SHA-256(x)` + kind
  + the claim's action); refunds; counters. It keeps no blinded point, no signature, no `x`. A spent
  record holds `SHA-256(x)`, a value the mint never saw when it issued.

### The protocol

`/logos/rln-mint/1.0.0` on `libp2p_module` (`mountProtocol` + `protocolAcceptStream` on the mint,
`protocolRequest` on the buyer), one length-prefixed JSON request and answer per stream:

| op | request | answer |
|---|---|---|
| `info` | – | mint id, keysets (id, `K`, terms, on sale or not), peer, address |
| `quote` | `keyset, n, request` (the blinded points) | `quoteId, amount, payTo` (the order's deposit account), or `retry` while no deposit is ready |
| `issue` | `quoteId, request` | `waiting` (with what has arrived) until paid, then the signed points + DLEQ proofs; asked again, the same request is signed again |
| `swap` | `link, request` | a fresh token in the same keyset for the old one |
| `refund` | `link, payout` | the refund is recorded; the mint pays it |

A mint is shared as a link, `logos-rln-mint:1?m=mint-<id>&p=<peer id>&a=<multiaddr>`.

### Running a mint

| Call | What it does |
|---|---|
| `mintCreateKeyset {"price","rate","claimMinutes"\|"claimUntilMs","refundMinutes","refundFee"}` | publish a keyset |
| `mintStart {"poolSize"?:2,"topUpBelow"?,"topUpTo"?,"reserve"?}` | open (or create) the mint's wallet in `lez_core` and start the keeper; the protocol is served once the node serves (`serve`) |
| `mintLink`, `mintInfo` | what to give buyers |
| `status().mint` | accounting, the keeper, deposits, open quotes, refunds |

The mint's wallet lives in `<data>/mint-wallet/` (`wallet_config.json`, `storage.json`, and the
recovery phrase in `recovery-phrase.txt`, mode 0600) under a random password kept in `gifter.json`.
Its first account is the treasury. A **keeper** thread runs every 20 s and sends at most one
treasury transaction per round (the LEZ mempool takes one pending transaction per account):

- keeps `poolSize` deposit accounts created and activated, so a quote is answered at once;
- sweeps paid deposits into the treasury (leaving 10k for fees);
- pays due refunds (an entry is marked "sending" before the transfer, so it is never paid twice;
  a failed one is retried with its error shown);
- tops up the `rln_lez_module` payer, which pays for memberships, when it falls below `topUpBelow`
  (default 150M), up to `topUpTo` (default 300M), keeping `reserve` (1M) in the treasury.

Every transfer is dry-run first. A transfer to a non-admitted account shows up only as
`dry_run.revert_reason`, and sent anyway it would cost ~80M in fees, so the keeper refuses it.

### Buying

| Call | What it does |
|---|---|
| `mintOpen(link)` | fetch the mint's keysets (`status().buy.mints`) |
| `buy(link, keysetId, n)` | blind `n` tokens, get a quote; the order waits for payment (`status().buy.orders`) |
| `orderPay(ref, fromAccount)` | pay it from this Basecamp's LEZ wallet (`lez_core`, unlocked in the LEZ App) |
| – | or pay `amount` to `payTo` from any LEZ wallet; the order polls `issue` every 15 s and collects the tokens |
| `tokenList`, `tokenShare(id)`, `tokenExport(id)` | the links; `tokenShare` also records when one was handed out |
| `tokenSwap(id)`, `tokenRefund(id, payout)` | a fresh link for an old one; hand an unused one back in its refund window |
| `redeem(link)` | claim a membership with a token link (anyone) |

The view has a third tab, **Buy memberships**: open a mint link, pick an amount, pay from the LEZ
wallet with one button (or copy the amount and account), then copy links, use one yourself, get a
fresh link or hand one back. The Claim tab takes token links as well as gift links.

- **Swap.** Whoever holds a token link can exchange it for a fresh token in the same keyset (free in
  the prototype). That cuts out the giver, who also knows the old link.
- **Refunds** are accepted only in `[claimUntil, refundUntil)` and only for unspent tokens. The
  amount is the price minus the keyset's refund fee, paid by the keeper.
- **Accounting** (`status().mint`): per keyset its price, phase, sold, claimed, refunded, swapped,
  outstanding, and margin per claim against the ~75M membership cost; deposits by state; open
  quotes; refunds owed and paid.

### Tested

Unit tests (`core/test/mint_test.cpp`, ASan + UBSan, 150+ checks):

- the BDHKE round trip; DLEQ verification and refusal of a tampered proof; a mint signing with
  another key (caught by the proof against the published `K`);
- non-canonical, negative and identity points and non-canonical scalars, all refused; a keyset whose
  id doesn't match its key or terms;
- the claim, refund and expired windows; double spend; swap, including an imported link;
- deposits: no quote without a ready deposit (`retry`), one deposit per quote, waiting / one unit
  short / paid, another request refused for a quote, the same request re-signed after a sweep;
- refunds due, "sending" never due again, a failed payout due again with its error;
- persistence across a reload, files at mode 0600; a shared link keeps its first share time.

A **privacy test** checks that the mint's state holds no `x`, `Y`, `B_`, `C_`, `C`, nullifier or
request, and that no claim nullifier appears in any issue record.

End to end on the LEZ testnet, 2026-12-20: a headless mint on a VPS (`logosctl`, own node,
`mint-7m9netsv`, `lez_core` 0.8.1), a buyer on another machine with its LEZ wallet in `lez_core`, and
a claimer with an empty wallet:

| Case | Result |
|---|---|
| buyer: `mintOpen` over libp2p | the mint's two keysets |
| buy 1 × 80M: quote → fresh deposit `13Xga1…`, `orderPay` from `lez_core` (tx `28766c53…`) | tokens collected ~2 min later |
| the link given to the claimer, `redeem` | active, **leaf 178** |
| buy 2 × 3M in a short keyset; swap one | fresh link; the old one, imported elsewhere and swapped again: "this token was swapped for another" |
| refund during the claim period | "refunds for this keyset open when its claim period ends" |
| two refunds in the window | paid by the keeper on its own (txs `5b7fee46…`, `af813cc4…`, the second after a "nonce already pending" retry); buyer +2M each |
| the same refund again | "this token was refunded" |
| sweeps | both paid deposits swept into the treasury |
| privacy check (`test/e2e/privacy_check2.py`): `mint.json` against every x, C, B_, ref of the run | no match (22 values); no nullifier in any issue record |

The previous round (paste-based purchase, payment proven by tx hash, refunds paid by hand) claimed
leaves 176 and 177 and a claimer-made token; that path was replaced by this one.

### Limits

- **Custodial trust.** Buyers trust the mint to issue after they pay and to honour tokens and refunds.
  The DLEQ proof only shows that the mint used its published key.
- **Two transfers per order before the money moves.** Activating a deposit costs the mint 1 unit
  plus a fee, and sweeping costs another fee (~4.7k each). A pool of ready deposits hides the
  activation wait.
- **One pending transaction per account** limits the treasury to one transfer per block, so sweeps,
  refunds and top-ups queue behind each other.
- **The mint's wallet is a hot wallet** on the mint's machine (its recovery phrase is on disk at
  0600).
- **The buyer can't tell a shared link was used.** The mint knows, but asking it would tie the
  buyer to the token, so the list only says when a link was copied.
- **Each request dials the mint anew** (~30 s for a quote round trip on the testnet).
- **The swap is free, and the spent set grows without bound** (one hash per token).
- Claimer-made tokens (a claimer blinds, someone else pays) were dropped from the API: over the
  network they would tie the claimer's peer id to the order. A bearer link plus a swap gives the
  same result.

## Build and test

```sh
core/test/run.sh                       # the gift book and the mint (no Qt, no Logos SDK)
(cd core && nix build .#lgx-portable)  # rln_gifter_core
(cd ui && nix build .#lgx-portable)    # rln_gifter
```

## License

MIT or Apache-2.0, at your option.
