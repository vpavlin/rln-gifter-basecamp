#!/bin/bash
# A canned rln_gifter_core for screenshots: "$CTL <session> call rln_gifter_core <method> …" -> logosctl-style JSON.
m="$4"
now=$(($(date +%s)*1000)); day=86400000
link='logos-rln-gift:1?t=gift-wv8h7d8k&k=deab44e770ff8c2a7ad5e12f12f2d008&p=16Uiu2HAm7pfiy7wk2PbN7EHa3DeCfxhw1w6b33n7UVSPRsiBXCsm&a=%2Fip4%2F203.0.113.5%2Ftcp%2F9111'
case "$m" in
status) r=$(python3 -c "import json; print(json.dumps(json.dumps({'serving':{'state':'serving','peerId':'16Uiu2HAm7pfiy7wk2PbN7EHa3DeCfxhw1w6b33n7UVSPRsiBXCsm','detectedAddr':'/ip4/203.0.113.5/tcp/9111','advertised':True,'advertisedToPeers':0},'wallet':{'state':'ready','account':'bcf819b1db33aae1cab68482785eb4f8607ba155dda51b02a12bfdbad49258cb','balance':'3827053630','affordable':51,'approxCost':'75000000'},'redeem':{'state':'${MOCK_REDEEM:-idle}','message':'The gifter refused: this gift has already been claimed.'},'counts':{'open':2,'spent':1,'expired':0,'revoked':1,'claims':1},'paused':False,'authType':'gift-wv8h7d8k','rate':100,'publicAddr':'/ip4/203.0.113.5/tcp/9111'})))");;
listGifts) r=$(python3 -c "import json; L='$link'; n=$now; d=$day; print(json.dumps(json.dumps([
 {'id':'a1','label':'Alice (chat DM)','state':'open','uses':1,'claimCount':0,'createdMs':n,'expiresMs':n+7*d,'link':L},
 {'id':'a2','label':'Arcade night, 5 seats','state':'open','uses':5,'claimCount':2,'createdMs':n-d,'expiresMs':n+d,'link':L},
 {'id':'a3','label':'Bob','state':'spent','uses':1,'claimCount':1,'createdMs':n-2*d,'expiresMs':n+5*d,'link':L},
 {'id':'a4','label':'Wrong address','state':'revoked','uses':1,'claimCount':0,'createdMs':n-3*d,'expiresMs':n+4*d,'link':L}])))");;
*) r='"{\"ok\":true}"';;
esac
echo "{\"method\":\"$m\",\"module\":\"rln_gifter_core\",\"result\":$r,\"status\":\"ok\"}"
