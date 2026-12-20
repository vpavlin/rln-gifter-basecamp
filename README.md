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

## Reachability

The claimant's client dials your gifter directly. Behind a home router, forward a port and enter
your public address in **Give → Your gifter**. The claimant's client
(`membership_allocation_client_module`) doesn't turn on libp2p's circuit-relay client today, so a
relay can't stand in for the port forward yet.

## Build and test

```sh
core/test/run.sh                       # the gift book (no Qt, no Logos SDK)
(cd core && nix build .#lgx-portable)  # rln_gifter_core
(cd ui && nix build .#lgx-portable)    # rln_gifter
```

## License

MIT or Apache-2.0, at your option.
