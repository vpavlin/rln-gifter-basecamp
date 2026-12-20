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
#   MOCK_BUY      none (default) | mint (a mint opened) | quoting | awaiting | paid | failed — the Buy tab
#   MOCK_LEZ      1 (default) = a LEZ wallet is open | 0
#   MOCK_TOKENS   some (default) | none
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

mlink = 'logos-rln-mint:1?m=mint-7m9netsv&p=16Uiu2HAkw7fikbaDnD3wAua6Sk2d5UaZwPLbhYRHHR2KHDftkRZb&a=%2Fip4%2F128.140.55.128%2Ftcp%2F9113'
def buy():
    b = E('MOCK_BUY', 'none')
    out = {'mints': {}, 'tokenOps': {}, 'orders': []}
    if b != 'none':
        out['mints'][mlink] = {'state': 'ready', 'checkedMs': now, 'info': {'mint': 'mint-7m9netsv', 'keysets': [
            {'id': '5828ac20bf88ca80', 'price': 80000000, 'rate': 100, 'claimUntilMs': now + 30 * day, 'refundUntilMs': now + 37 * day, 'refundFee': 5000000, 'onSale': True},
            {'id': '2e1c52c07437df5a', 'price': 82000000, 'rate': 100, 'claimUntilMs': now + 90 * day, 'refundUntilMs': now + 120 * day, 'refundFee': 2000000, 'onSale': True}]}}
    q = {'quoteId': '620dff478950efbb', 'keyset': '5828ac20bf88ca80', 'n': 3, 'amount': '240000000', 'payTo': '13Xga1Gh5xqxWbG3JfLEh6Xk35eNhJBQvWtGWEomEteA', 'expiresMs': now + day}
    o = {'ref': 'c0efc43f288fef1d', 'mintLink': mlink, 'keyset': '5828ac20bf88ca80', 'n': 3, 'createdMs': now}
    if b == 'quoting': out['orders'] = [dict(o, ref='new-zucf58', state='quoting')]
    elif b == 'awaiting': out['orders'] = [dict(o, state='awaiting_payment', quote=q)]
    elif b == 'paid': out['orders'] = [dict(o, state='awaiting_payment', quote=q, payTx='28766c53fb4886217e4d59eb71bac88b76e71605b039dae30f433fed022869b3', received='0')]
    elif b == 'failed': out['orders'] = [dict(o, state='failed', lastError="can't reach the mint: protocolRequest: dial failed")]
    if E('MOCK_LEZ', '1') == '1':
        out['lez'] = {'checkedMs': now, 'accounts': [{'account': '3aJKBytdfQ3xu9qrDj63wwri3iRMKwDN6wMDAh238UiH', 'balance': '91995304'}, {'account': 'H3SfuDZYVhv5TGdDQuYyE9JKUY64h4rhtziHTY6PLS2M', 'balance': '0'}]}
    else: out['lez'] = {'checkedMs': now, 'accounts': [], 'error': 'No LEZ wallet is open. Open the LEZ App and unlock your wallet.'}
    return out
tokens = [] if E('MOCK_TOKENS') == 'none' else [
    {'index': 0, 'id': '42f1a5773f43', 'mint': 'mint-7m9netsv', 'state': 'held', 'phase': 'claimable', 'claimUntilMs': now + 30 * day, 'refundUntilMs': now + 37 * day, 'price': 80000000, 'refundFee': 5000000},
    {'index': 1, 'id': '61a49b29692a', 'mint': 'mint-7m9netsv', 'state': 'held', 'phase': 'claimable', 'claimUntilMs': now + 30 * day, 'refundUntilMs': now + 37 * day, 'price': 80000000, 'refundFee': 5000000, 'op': {'op': 'swap', 'state': 'working'}},
    {'index': 2, 'id': 'a45dcaf37e61', 'mint': 'mint-7m9netsv', 'state': 'held', 'phase': 'refundable', 'claimUntilMs': now - day, 'refundUntilMs': now + 6 * day, 'price': 3000000, 'refundFee': 1000000},
    {'index': 3, 'id': '1433d2bf1464', 'mint': 'mint-7m9netsv', 'state': 'refunded', 'phase': 'refundable', 'claimUntilMs': now - day, 'refundUntilMs': now + 6 * day, 'price': 3000000, 'refundFee': 1000000, 'op': {'op': 'refund', 'state': 'done', 'refund': {'payout': '9oVY1CP9jYjtwcQ39sEiSuDjzLYWbggAy1yYXgUeKV58'}}}]

if m == 'status': r = status(); r['buy'] = buy()
elif m == 'tokenList': r = tokens
elif m == 'mintOpen': r = {'ok': True, 'key': mlink}
elif m in ('tokenExport', 'tokenShare'): r = {'ok': True, 'link': 'logos-rln-token:1?t=mint-7m9netsv&s=5828ac20bf88ca80&x=Yb3B&c=ihcf'}
elif m == 'listGifts': r = gifts
elif m == 'createGift':
    r = {'ok': True, 'gift': {'id': 'new1', 'label': (sys.argv[2][4:] if sys.argv[2].startswith('str:') else sys.argv[2]), 'state': 'open', 'uses': 1, 'claimCount': 0, 'createdMs': now, 'expiresMs': now + 7 * day, 'link': link}}
else: r = {'ok': True}
print(json.dumps({'method': m, 'module': 'rln_gifter_core', 'result': json.dumps(r), 'status': 'ok'}))
PY
