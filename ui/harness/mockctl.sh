#!/bin/bash
# A canned rln_gifter_core for screenshots: "$CTL <session> call rln_gifter_core <method> …" -> logosctl-style JSON.
# States, by environment:
#   MOCK_SERVING  serving (default) | stopped | starting | waiting | failed
#   MOCK_REACHED  1 = discovery reached peers (default 0)
#   MOCK_PAUSED   1 = paused
#   MOCK_WALLET   ready (default) | empty | syncing | unavailable | unknown
#   MOCK_GIFTS    some (default) | none
#   MOCK_REDEEM   idle (default) | asking | granted | already | refused | failed
#   MOCK_STAGE    keystore | gifter | chain (default) — the stage while asking
exec python3 - "$4" "${5:-}" <<'PY'
import json, os, sys, time
m = sys.argv[1]
E = os.environ.get
now = int(time.time() * 1000); day = 86400000
link = 'logos-rln-gift:1?t=gift-wv8h7d8k&k=deab44e770ff8c2a7ad5e12f12f2d008&p=16Uiu2HAm7pfiy7wk2PbN7EHa3DeCfxhw1w6b33n7UVSPRsiBXCsm&a=%2Fip4%2F203.0.113.5%2Ftcp%2F9111'
peer = '16Uiu2HAm7pfiy7wk2PbN7EHa3DeCfxhw1w6b33n7UVSPRsiBXCsm'
gifts = [] if E('MOCK_GIFTS') == 'none' else [
    {'id': 'a1', 'label': 'Alice', 'state': 'open', 'uses': 1, 'claimCount': 0, 'createdMs': now, 'expiresMs': now + 7 * day, 'link': link},
    {'id': 'a2', 'label': 'Arcade night', 'state': 'open', 'uses': 5, 'claimCount': 2, 'createdMs': now - day, 'expiresMs': now + day, 'link': link},
    {'id': 'a3', 'label': 'Bob', 'state': 'spent', 'uses': 1, 'claimCount': 1, 'createdMs': now - 2 * day, 'expiresMs': now + 5 * day, 'link': link},
    {'id': 'a5', 'label': '', 'state': 'expired', 'uses': 1, 'claimCount': 0, 'createdMs': now - 9 * day, 'expiresMs': now - 2 * day, 'link': link},
    {'id': 'a4', 'label': 'Wrong address', 'state': 'revoked', 'uses': 1, 'claimCount': 0, 'createdMs': now - 3 * day, 'expiresMs': now + 4 * day, 'link': link}]

def status():
    sv = E('MOCK_SERVING', 'serving')
    serving = {'state': sv}
    if sv == 'serving':
        n = 7 if E('MOCK_REACHED') == '1' else 0
        serving.update({'peerId': peer, 'detectedAddr': '/ip4/203.0.113.5/tcp/9111', 'advertised': True, 'advertisedToPeers': n})
    elif sv == 'waiting':
        serving['error'] = 'Waiting for the libp2p node Delivery starts (open an app that uses Logos Messaging, such as Chat).'
    elif sv == 'failed':
        serving['error'] = 'the allocator refused to start: membership_allocation_module: serve: timeout'
    w = E('MOCK_WALLET', 'ready')
    acct = 'bcf819b1db33aae1cab68482785eb4f8607ba155dda51b02a12bfdbad49258cb'
    wallet = {'state': 'ready', 'account': acct, 'balance': '3827053630', 'affordable': 51, 'approxCost': '75000000'}
    if w == 'empty': wallet.update({'balance': '1200000', 'affordable': 0})
    elif w == 'syncing': wallet = {'state': 'syncing', 'approxCost': '75000000'}
    elif w == 'unknown': wallet = {'state': 'unknown'}
    elif w == 'unavailable': wallet = {'state': 'unavailable', 'approxCost': '75000000', 'error': "rln_lez_module isn't loaded. It comes with Delivery's RLN support; restart Basecamp after installing."}
    r = E('MOCK_REDEEM', 'idle')
    redeem = {'state': r}
    if r == 'asking': redeem.update({'stage': E('MOCK_STAGE', 'chain'), 'startedMs': now - 40000})
    elif r == 'granted': redeem.update({'doneMs': now, 'message': 'You have an RLN membership. Apps can send once Delivery restarts (restart Basecamp).'})
    elif r == 'already': redeem.update({'state': 'granted', 'doneMs': now, 'message': "This Basecamp already has an RLN membership; the gift wasn't needed. It is still unused, so pass it on."})
    elif r == 'refused': redeem.update({'doneMs': now, 'message': 'The gifter refused: this gift has already been claimed.'})
    elif r == 'failed': redeem.update({'doneMs': now, 'message': "rln_module didn't answer: timeout", 'detail': 'register_membership: dial backoff (16Uiu2HAm…)'})
    open_ = sum(1 for g in gifts if g['state'] == 'open')
    return {'serving': serving, 'wallet': wallet, 'redeem': redeem,
            'counts': {'open': open_, 'spent': 1 if gifts else 0, 'expired': 1 if gifts else 0, 'revoked': 1 if gifts else 0, 'claims': 3 if gifts else 0},
            'paused': E('MOCK_PAUSED') == '1', 'authType': 'gift-wv8h7d8k', 'rate': 100,
            'publicAddr': '' if sv != 'serving' else '/ip4/203.0.113.5/tcp/9111', 'registry': 'rln-devnet', 'ownNode': False}

if m == 'status': r = status()
elif m == 'listGifts': r = gifts
elif m == 'createGift':
    r = {'ok': True, 'gift': {'id': 'new1', 'label': (sys.argv[2][4:] if sys.argv[2].startswith('str:') else sys.argv[2]), 'state': 'open', 'uses': 1, 'claimCount': 0, 'createdMs': now, 'expiresMs': now + 7 * day, 'link': link}}
else: r = {'ok': True}
print(json.dumps({'method': m, 'module': 'rln_gifter_core', 'result': json.dumps(r), 'status': 'ok'}))
PY
