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

## Build and test

```sh
core/test/run.sh                       # the gift book (no Qt, no Logos SDK)
(cd core && nix build .#lgx-portable)  # rln_gifter_core
(cd ui && nix build .#lgx-portable)    # rln_gifter
```

## License

MIT or Apache-2.0, at your option.
