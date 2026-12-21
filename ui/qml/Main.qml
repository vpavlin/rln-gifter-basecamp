// RLN Gifter: give someone the membership they need to send messages on Logos, or claim one you
// were given.
//
// A thin view over rln_gifter_core. Every call goes through callVia (logos.callModuleAsync; never
// a blocking call in a view). It polls status() every 3 s while shown and the gift list after each
// change (and every 15 s), and redraws only what changed.
//
// Words: the main surface talks about memberships, gifts and messages. Everything technical (the
// gifter's name, peer id, discovery, the address in links, raw wallet numbers, raw errors) sits
// behind a "Details" disclosure, still there for whoever needs it.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Logos.Theme
import Logos.Controls

Item {
    id: root
    width: 1000
    height: 760

    // ── design tokens, with fallbacks for an older bundled design system
    function tok(v, fb) { return (v === undefined || v === null) ? fb : v }
    readonly property var pal: (typeof Theme !== "undefined" && Theme.palette) ? Theme.palette : ({})
    readonly property var sp: (typeof Theme !== "undefined" && Theme.spacing) ? Theme.spacing : ({})
    readonly property var ty: (typeof Theme !== "undefined" && Theme.typography) ? Theme.typography : ({})
    readonly property color cBg: tok(pal.background, "#171717")
    readonly property color cCard: tok(pal.backgroundSecondary, "#262626")
    readonly property color cInset: tok(pal.backgroundInset, "#141414")
    readonly property color cText: tok(pal.text, "#ffffff")
    readonly property color cSub: tok(pal.textSecondary, "#a4a4a4")
    readonly property color cFaint: tok(pal.textTertiary, "#969696")
    readonly property color cLine: tok(pal.borderHairline, "#33808080")
    readonly property color cBorder: tok(pal.border, "#434343")
    readonly property color cAccent: tok(pal.primary, "#ED7B58")
    readonly property color cOnAccent: tok(pal.primaryForeground, "#ffffff")
    readonly property color cOk: tok(pal.success, "#49F563")
    readonly property color cWarn: tok(pal.warning, "#FEBC2E")
    readonly property color cBad: tok(pal.error, "#FB3748")
    readonly property color cInfo: tok(pal.info, "#4A90E2")
    readonly property int gapXS: tok(sp.tiny, 4)
    readonly property int gapS: tok(sp.small, 8)
    readonly property int gap: tok(sp.medium, 12)
    readonly property int gapL: tok(sp.large, 16)
    readonly property int gapXL: tok(sp.xlarge, 20)
    readonly property int gapXXL: tok(sp.xxlarge, 40)
    readonly property int radius: tok(sp.radiusLarge, 8)
    readonly property int fTitle: tok(ty.panelTitleText, 24)
    readonly property int fLead: tok(ty.subtitleText, 16)
    readonly property int fBody: tok(ty.primaryText, 14)
    readonly property int fSmall: tok(ty.secondaryText, 12)
    readonly property int contentMax: 760

    // ── core bridge
    readonly property string coreName: "rln_gifter_core"
    function _deliver(cb, raw) { if (cb) { try { cb(raw === undefined || raw === null ? "" : raw) } catch (e) { console.warn("gifter view: " + e) } } }
    // With its module backend (Basecamp 0.4) the view reaches only that backend, which
    // passes the call on; without one (the harness, an older host) it calls the core itself.
    property int _callSerial: 0
    property var _pending: ({})
    function callVia(method, args, cb) {
        if (root.backend) {
            var id = ++root._callSerial
            root._pending[id] = cb
            root.backend.callCore(id, method, JSON.stringify((args || []).map(function (a) { return String(a) })))
            return
        }
        if (typeof logos === "undefined" || logos === null || typeof logos.callModuleAsync !== "function") { Qt.callLater(function () { root._deliver(cb, "") }); return }
        try { logos.callModuleAsync(root.coreName, method, args || [], function (res) { root._deliver(cb, res) }, 30000) }
        catch (e) { Qt.callLater(function () { root._deliver(cb, "") }) }
    }
    function parse(raw) {
        var v = raw
        for (var i = 0; i < 3 && typeof v === "string"; i++) {
            var s = v.trim(); if (s === "") return null
            try { v = JSON.parse(s) } catch (e) { return null }
        }
        return (v && typeof v === "object") ? v : null
    }

    // ── state
    property var st: null              // status()
    property string stKey: ""          // status() as text: redraw only when it changes
    property var gifts: []             // listGifts()
    property string giftsKey: ""       // the list as text: redraw only when it changes
    property var made: null            // the gift being shared (just made, or "Share" on a gift)
    property string note: ""           // a one-line result of the last action on Give
    property bool noteBad: false
    property string receiveError: ""   // redeem() refused the link before it started
    property real seenDoneMs: -1       // the claim result the user has closed
    property bool coreMissing: false
    property bool statusInFlight: false
    property bool making: false
    property bool showGiveDetails: false
    property bool showClaimDetails: false

    readonly property var serving: st && st.serving ? st.serving : ({ state: "stopped" })
    readonly property var wallet: st && st.wallet ? st.wallet : ({ state: "unknown" })
    readonly property var redeemSt: st && st.redeem ? st.redeem : ({ state: "idle" })
    readonly property var counts: st && st.counts ? st.counts : ({})
    readonly property bool paused: !!(st && st.paused)
    readonly property bool isServing: serving.state === "serving"
    readonly property bool running: ["starting", "waiting", "serving"].indexOf(serving.state) >= 0
    readonly property bool walletReady: wallet.state === "ready"
    readonly property int affordable: wallet.affordable || 0
    readonly property bool walletEmpty: walletReady && affordable <= 0
    readonly property bool findable: !!serving.advertised && (serving.advertisedToPeers || 0) > 0
    // First run: a short checklist until giving is on and there is a first gift.
    readonly property bool setupDone: isServing && gifts.length > 0

    // Claim (Receive) state, as the view shows it.
    readonly property string claimState: redeemSt.state || "idle"
    readonly property bool claimBusy: claimState === "asking"
    readonly property bool claimResult: ["granted", "refused", "failed"].indexOf(claimState) >= 0 && (redeemSt.doneMs || 0) !== seenDoneMs
    readonly property bool alreadyMember: claimState === "granted" && String(redeemSt.message || "").indexOf("already") >= 0

    function say(text, bad) { root.note = text; root.noteBad = !!bad }

    // ── buying (mint mode)
    property string mintKey: ""        // the mint link opened (as the core normalised it)
    property string buyError: ""
    property bool buying: false
    property var tokens: []            // tokenList()
    property string tokensKey: ""
    property string copiedToken: ""
    property string refundFor: ""      // the token whose hand-back row is open
    readonly property var buySt: st && st.buy ? st.buy : ({})
    readonly property var mintSt: (buySt.mints && mintKey !== "" && buySt.mints[mintKey]) ? buySt.mints[mintKey] : ({ state: mintKey === "" ? "none" : "asking" })
    readonly property var mintInfo: mintSt.info || ({})
    readonly property var offers: (mintInfo.keysets || []).filter(function (k) { return k.onSale !== false && k.claimUntilMs > Date.now() })
    readonly property var openOrders: (buySt.orders || []).filter(function (o) { return o.state !== "done" })
    readonly property var lezAccts: buySt.lez && buySt.lez.accounts ? buySt.lez.accounts : []
    readonly property var liveTokens: tokens.filter(function (t) { return t.state === "held" && t.phase !== "expired" })
    readonly property var shownTokens: tokens.filter(function (t) { return t.state !== "swapped" }).reverse()
    readonly property bool onBuyTab: tabs.currentIndex === 2

    function isClaimLink(t) { return t.indexOf("logos-rln-gift:") >= 0 || t.indexOf("logos-rln-token:") >= 0 || t.indexOf(root.claimIntentPrefix) >= 0 }

    // ---- the rln.gift.claim intent ----
    // A link is shared as a Basecamp intent link, so Chat (and anything else that
    // shows basecamp:// links) can open it here: Basecamp asks the person which app
    // should claim it, switches to this view and hands over {link}. The bare
    // logos-rln-gift:/logos-rln-token: link is still accepted everywhere.
    readonly property string claimIntentPrefix: "basecamp://intent/rln.gift.claim?p="
    function claimIntentLink(link) {
        var b = Qt.btoa(JSON.stringify({ link: link }))
        return root.claimIntentPrefix + b.replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "")
    }
    // The bare link inside a claim intent link (or the text as it is).
    function unwrapClaimLink(t) {
        var m = /basecamp:\/\/intent\/rln\.gift\.claim\?p=([A-Za-z0-9_-]+)/.exec(String(t || ""))
        if (!m) return t
        var b = m[1].replace(/-/g, "+").replace(/_/g, "/")
        while (b.length % 4) b += "="
        try {
            var v = JSON.parse(Qt.atob(b))
            if (v && typeof v.link === "string" && (v.link.indexOf("logos-rln-gift:") >= 0 || v.link.indexOf("logos-rln-token:") >= 0)) return v.link
        } catch (e) {}
        return t
    }
    function onClaimIntent(requestId, params) {
        var link = params && typeof params.link === "string" ? root.unwrapClaimLink(params.link) : ""
        if (link.indexOf("logos-rln-gift:") < 0 && link.indexOf("logos-rln-token:") < 0) {
            logos.respond(requestId, false, {}, "bad_request")
            return
        }
        root.claimFrom(link)
        // A hand-off: the claim takes minutes and shows here, so the request is
        // answered once it has started rather than when it ends.
        logos.respond(requestId, true, { started: true }, "")
    }
    function claimFrom(link) {
        tabs.currentIndex = 1
        linkArea.text = link
        root.claim()
    }
    // Another app's screen asks through the QML path and lands in onIntentRequested.
    // A basecamp:// link goes through intents_module, which delivers only to an app's
    // backend: the backend answers it and leaves the gift link in pendingClaim.
    Connections {
        target: typeof logos !== "undefined" ? logos : null
        ignoreUnknownSignals: true
        function onIntentRequested(requestId, intent, params, requesterName) {
            if (intent === "rln.gift.claim") root.onClaimIntent(requestId, params)
        }
    }
    readonly property var backend: typeof logos !== "undefined" && logos && typeof logos.module === "function" ? logos.module("rln_gifter") : null
    function takeBackendClaim() {
        var link = root.backend ? String(root.backend.pendingClaim || "") : ""
        if (!link) return
        var serial = root.backend.claimSerial
        root.claimFrom(link)
        root.backend.takePendingClaim(serial)
    }
    Connections {
        target: root.backend
        ignoreUnknownSignals: true
        function onPendingClaimChanged() { root.takeBackendClaim() }
        function onCoreReplied(id, result) {
            var cb = root._pending[id]
            delete root._pending[id]
            root._deliver(cb, result)
        }
        function onClaimSerialChanged() { root.takeBackendClaim() }
    }
    function linksWord(n) { return n === 1 ? qsTr("1 membership link") : qsTr("%1 membership links").arg(n) }
    function shortAcct(a) { a = String(a || ""); return a.length > 14 ? a.slice(0, 6) + "…" + a.slice(-6) : a }
    function dayTime(ms) { return ms ? new Date(ms).toLocaleString(Qt.locale(), "d MMM, HH:mm") : "" }
    function richestAcct(amount) {
        var best = -1, bestBal = -1
        for (var i = 0; i < root.lezAccts.length; i++) { var b = Number(root.lezAccts[i].balance || 0); if (b > bestBal) { bestBal = b; best = i } }
        return best
    }
    function lezNote() {
        var e = buySt.lez && buySt.lez.error ? String(buySt.lez.error) : ""
        if (e.indexOf("isn't installed") >= 0) return qsTr("Pay with any LEZ wallet. To pay from Basecamp instead, install the LEZ App.")
        return qsTr("Pay with any LEZ wallet. To pay from Basecamp instead, open the LEZ App and unlock your wallet; it shows up here.")
    }
    function mintErrorText(e) {
        e = String(e || "")
        if (e.indexOf("can't reach") >= 0) return qsTr("Couldn't reach the mint. It may be offline; try again later.")
        if (e.indexOf("libp2p_module") >= 0) return qsTr("Logos Messaging isn't running here. Open an app that uses it, such as Chat, and try again.")
        return root.cap(e)
    }
    function orderErrorText(e) {
        e = String(e || "")
        if (e.indexOf("interrupted") >= 0) return qsTr("Basecamp closed before the mint answered. Nothing was paid; buy again.")
        if (e.indexOf("can't reach") >= 0) return qsTr("Couldn't reach the mint. Nothing was paid; try again later.")
        return root.cap(e) + "."
    }
    function tokenTitle(t) {
        if (t.state === "refunded") return qsTr("Handed back")
        if (t.state === "spent" || t.state === "used") return qsTr("Used")
        if (t.phase === "claimable" && t.sharedMs) return qsTr("Membership link, shared")
        if (t.phase === "claimable") return qsTr("Membership link, ready to give")
        if (t.phase === "refundable") return qsTr("Unused, can be handed back")
        if (t.phase === "expired") return qsTr("Expired")
        return qsTr("Membership link")
    }
    function tokenWhen(t) {
        if (t.state === "refunded") return ""
        if (t.phase === "claimable" && t.sharedMs) return qsTr("Copied %1. Works until %2, unless it's already been used.").arg(root.dayTime(t.sharedMs)).arg(root.dayTime(t.claimUntilMs))
        if (t.phase === "claimable") return qsTr("Works until %1").arg(root.dayTime(t.claimUntilMs))
        if (t.phase === "refundable") return qsTr("Hand it back by %1 for %2 units").arg(root.dayTime(t.refundUntilMs)).arg(root.units(String((t.price || 0) - (t.refundFee || 0))))
        if (String(t.phase).indexOf("unknown") === 0) return qsTr("Received from someone. Get a fresh link to see its terms.")
        return ""
    }
    function tokenOpText(op) {
        if (!op) return ""
        if (op.state === "working") return op.op === "swap" ? qsTr("Getting a fresh link…") : qsTr("Handing it back…")
        if (op.state === "failed") return root.cap(op.message || qsTr("That didn't work."))
        if (op.op === "refund") return qsTr("The mint is paying the refund to %1.").arg(op.refund ? root.shortAcct(op.refund.payout) : qsTr("your account"))
        return root.cap(op.message || "")
    }

    function refreshTokens() {
        callVia("tokenList", [], function (raw) {
            var v = parse(raw)
            if (!v || !v.length && v.length !== 0) return
            var key = JSON.stringify(v)
            if (key !== root.tokensKey) { root.tokensKey = key; root.tokens = v }
        })
    }
    function openMint(text) {
        root.buyError = ""
        callVia("mintOpen", [text.trim()], function (raw) {
            var r = parse(raw)
            if (r && r.ok) { root.mintKey = r.key; statusSoon.restart() }
            else root.buyError = r && r.error ? root.cap(r.error) : qsTr("RLN Gifter didn't answer.")
        })
    }
    function buyFrom(keysetId, n) {
        root.buying = true; root.buyError = ""
        callVia("buy", [root.mintKey, keysetId, String(n)], function (raw) {
            root.buying = false
            var r = parse(raw)
            if (!r || !r.ok) root.buyError = r && r.error ? root.cap(r.error) : qsTr("RLN Gifter didn't answer.")
            callVia("lezAccounts", [], function () {})
            statusSoon.restart()
            buyScroll.ScrollBar.vertical.position = 0
        })
    }
    function payOrder(ref, account) { callVia("orderPay", [ref, account], function () { statusSoon.restart() }) }
    function cancelOrder(ref) { callVia("orderCancel", [ref], function () { statusSoon.restart() }) }
    function copyToken(id) {
        callVia("tokenShare", [id], function (raw) {
            var r = parse(raw)
            if (r && r.link) { root.copy(root.claimIntentLink(r.link)); root.copiedToken = id; copiedTokenTimer.restart(); root.refreshTokens() }
        })
    }
    function useToken(id) {
        callVia("tokenExport", [id], function (raw) {
            var r = parse(raw)
            if (!r || !r.link) return
            linkArea.text = r.link
            tabs.currentIndex = 1
            root.claim()
        })
    }
    function swapToken(id) { callVia("tokenSwap", [id], function () { tokensSoon.restart() }) }
    function refundToken(id, account) { root.refundFor = ""; callVia("tokenRefund", [id, account], function () { tokensSoon.restart() }) }

    function refresh() {
        if (root.statusInFlight) return
        root.statusInFlight = true
        callVia("status", [], function (raw) {
            root.statusInFlight = false
            var s = parse(raw)
            root.coreMissing = (s === null)
            if (!s) return
            var key = JSON.stringify(s)
            if (key !== root.stKey) { root.stKey = key; root.st = s }
        })
    }
    function refreshGifts() {
        callVia("listGifts", [], function (raw) {
            var g = parse(raw)
            if (!Array.isArray(g)) return
            var key = JSON.stringify(g)
            if (key !== root.giftsKey) { root.giftsKey = key; root.gifts = g }
        })
    }
    function refreshWallet() { callVia("refreshWallet", [], function () { statusSoon.restart() }) }

    // ── actions
    function startGiving() {
        callVia("startServing", ["{}"], function (raw) {
            var r = root.parse(raw)
            if (r && r.error) root.say(r.error, true)
            statusSoon.restart()
        })
    }
    function setAccepting(on) {
        callVia("setPaused", [on ? "0" : "1"], function () { statusSoon.restart() })
    }
    readonly property var validDays: [1, 7, 30, 90]
    property int validIdx: 1
    property bool forGroup: false
    function makeGift() {
        if (root.making) return
        root.making = true
        var uses = root.forGroup ? String(groupSize.value) : "1"
        callVia("createGift", [labelField.text.trim(), String(root.validDays[root.validIdx]), uses], function (raw) {
            root.making = false
            var r = root.parse(raw)
            if (!r || r.error) { root.say(r ? r.error : qsTr("RLN Gifter didn't answer. Try again in a moment."), true); return }
            root.note = ""
            root.made = r.gift
            labelField.text = ""
            root.refreshGifts()
        })
    }
    function shareGift(g) { root.made = g; giveScroll.ScrollBar.vertical.position = 0 }
    function cancelGift(g) {
        callVia("revokeGift", [g.id], function (raw) {
            var r = root.parse(raw)
            if (r && r.error) root.say(r.error, true)
            if (root.made && root.made.id === g.id) root.made = null
            root.refreshGifts()
        })
    }
    function removeGift(g) {
        callVia("removeGift", [g.id], function (raw) {
            var r = root.parse(raw)
            if (r && r.error) root.say(r.error, true)
            if (root.made && root.made.id === g.id) root.made = null
            root.refreshGifts()
        })
    }
    function saveAddress(addr) {
        callVia("setPublicAddr", [addr], function (raw) {
            var r = root.parse(raw)
            root.say(r && r.error ? r.error : qsTr("Address saved. New gift links use it; restart Basecamp so others can find it too."), !!(r && r.error))
            root.refreshGifts()
        })
    }
    function claim() {
        root.receiveError = ""
        root.showClaimDetails = false
        callVia("redeem", [root.unwrapClaimLink(linkArea.text)], function (raw) {
            var r = root.parse(raw)
            if (r && r.error) root.receiveError = root.claimErrorText(r.error)
            statusSoon.restart()
        })
    }

    // Clipboard, the way LogosCopyButton does it.
    TextEdit { id: clip; visible: false; width: 0; height: 0 }
    property bool justCopied: false
    Timer { id: copiedTimer; interval: 1500; onTriggered: root.justCopied = false }
    function copy(text) { clip.text = text; clip.selectAll(); clip.copy(); clip.text = ""; root.justCopied = true; copiedTimer.restart() }

    Timer { id: poll; interval: 3000; repeat: true; running: root.visible; triggeredOnStart: true; onTriggered: root.refresh() }
    Timer { interval: 15000; repeat: true; running: root.visible; triggeredOnStart: true; onTriggered: root.refreshGifts() }
    Timer { interval: 60000; repeat: true; running: root.visible; triggeredOnStart: true; onTriggered: root.refreshWallet() }
    Timer { id: statusSoon; interval: 1500; onTriggered: root.refresh() }
    Timer { interval: 5000; repeat: true; running: root.visible && root.onBuyTab; triggeredOnStart: true; onTriggered: root.refreshTokens() }
    Timer { interval: 30000; repeat: true; running: root.visible && root.onBuyTab; triggeredOnStart: true; onTriggered: root.callVia("lezAccounts", [], function () {}) }
    Timer { id: tokensSoon; interval: 1500; onTriggered: root.refreshTokens() }
    Timer { id: copiedTokenTimer; interval: 1500; onTriggered: root.copiedToken = "" }

    // ── words
    function cap(s) { s = String(s || ""); return s.length ? s.charAt(0).toUpperCase() + s.slice(1) : s }
    function units(s) {
        // Native LEZ units, with thousands separators (1 LEZ = 1,000,000,000 units).
        var t = String(s || "0"), out = ""
        for (var i = 0; i < t.length; i++) { if (i > 0 && (t.length - i) % 3 === 0) out += ","; out += t[i] }
        return out
    }
    function day(ms) { return ms ? new Date(ms).toLocaleDateString(Qt.locale(), "d MMM") : "" }
    function daysLeft(ms) {
        var d = Math.ceil((ms - Date.now()) / 86400000)
        return d <= 0 ? qsTr("Expires today") : d === 1 ? qsTr("Expires tomorrow") : qsTr("Expires in %1 days").arg(d)
    }
    function giftsWord(n) { return n <= 0 ? qsTr("no more gifts") : n === 1 ? qsTr("1 gift") : qsTr("about %1 gifts").arg(n) }

    // Giving, in one title and one sentence.
    function givingTitle() {
        if (root.isServing) return root.paused ? qsTr("Giving is paused") : qsTr("You're giving memberships")
        switch (serving.state) {
        case "starting": return qsTr("Getting ready…")
        case "waiting": return qsTr("Waiting for Logos Messaging")
        case "failed": return qsTr("Giving couldn't start")
        }
        return qsTr("Giving is off")
    }
    function givingText() {
        var err = String(serving.error || "")
        if (root.isServing) return root.paused
            ? qsTr("Nobody can claim a gift until you turn claims back on. Your links stay valid.")
            : qsTr("Anyone you send a gift link to can claim a membership while Basecamp is open here.")
        switch (serving.state) {
        case "starting": return qsTr("This takes a few seconds.")
        case "waiting": return err.indexOf("isn't loaded") >= 0
            ? qsTr("Logos Messaging (Delivery) isn't installed. Install it, then restart Basecamp.")
            : qsTr("Open an app that uses Logos Messaging, such as Chat. Giving starts by itself once it's up.")
        case "failed": return err.indexOf("isn't loaded") >= 0
            ? qsTr("A part it needs (the membership allocator) is missing. Install it, then restart Basecamp.")
            : qsTr("Try again. If it keeps happening, restart Basecamp. The technical details at the bottom say what went wrong.")
        }
        return qsTr("Turn it on so the people you send gifts to can claim them. It stays on, even after Basecamp restarts.")
    }
    function walletText() {
        if (wallet.state === "unknown") return qsTr("Checking your wallet…")
        if (wallet.state === "unavailable") return qsTr("Your wallet isn't available. It comes with Logos Messaging's spam protection (RLN): install that, then restart Basecamp.")
        if (!root.walletReady) return qsTr("Your wallet is getting ready. The first time takes a few minutes.")
        if (root.walletEmpty) return qsTr("Your wallet is empty. Each gift is paid from it, so add testnet funds by sending them to this address:")
        return qsTr("Enough for %1. Every gift is paid from Basecamp's wallet, the same one that pays for your own membership.").arg(root.giftsWord(root.affordable))
    }

    // A gift's state, as a person would say it.
    function giftStatus(g) {
        switch (g.state) {
        case "open":
            if (g.uses > 1) return qsTr("%1 of %2 claimed").arg(g.claimCount || 0).arg(g.uses)
            return g.label ? qsTr("Waiting for %1").arg(g.label) : qsTr("Waiting to be claimed")
        case "spent": return g.uses > 1 ? qsTr("All %1 claimed").arg(g.uses) : qsTr("Claimed")
        case "expired": return (g.claimCount || 0) > 0 ? qsTr("Expired, %1 of %2 claimed").arg(g.claimCount).arg(g.uses) : qsTr("Expired")
        case "revoked": return qsTr("Cancelled")
        }
        return root.cap(g.state)
    }
    function giftColour(g) {
        return g.state === "open" ? root.cAccent : g.state === "spent" ? root.cOk : root.cFaint
    }
    function giftWhen(g) {
        if (g.state === "open") return qsTr("Made %1 · %2").arg(root.day(g.createdMs)).arg(root.daysLeft(g.expiresMs))
        return qsTr("Made %1").arg(root.day(g.createdMs))
    }

    // Claiming, in plain words.
    function claimErrorText(e) {
        e = String(e || "")
        if (e.indexOf("own gifts") >= 0) return qsTr("This is one of your own gifts. Send it to someone else; they claim it on their Basecamp.")
        if (e.indexOf("already running") >= 0) return qsTr("A claim is already on its way. Wait for it to finish.")
        return qsTr("That link doesn't work: %1. Check you copied all of it.").arg(e)
    }
    function refusalText() {
        var m = String(redeemSt.message || "").replace(/^The gifter refused:\s*/i, "")
        return root.cap(m || qsTr("The person who sent it said no."))
    }
    function failureText() {
        var m = String(redeemSt.message || "")
        if (m.indexOf("within 15 minutes") >= 0) return qsTr("It's taking longer than usual. It may still go through: come back later and look again.")
        if (m.indexOf("isn't loaded") >= 0) return qsTr("Logos Messaging isn't fully installed on this Basecamp. Install it, restart Basecamp, then try again.")
        return qsTr("Check that you're online and try again. If it keeps failing, the person who sent the gift may have closed Basecamp: ask them to open it, or to send you a new link.")
    }

    // ── small building blocks
    component Card: Rectangle {
        default property alias content: inner.data
        property alias spacing: inner.spacing
        Layout.fillWidth: true
        implicitHeight: inner.implicitHeight + root.gapXL * 2
        radius: root.radius
        color: root.cCard
        border.color: root.cLine
        border.width: 1
        ColumnLayout {
            id: inner
            anchors.fill: parent
            anchors.margins: root.gapXL
            spacing: root.gap
        }
    }
    component Heading: LogosText {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        font.pixelSize: root.fLead
        font.weight: Font.DemiBold
        color: root.cText
    }
    component Para: LogosText {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: root.cSub
        font.pixelSize: root.fBody
        lineHeight: 1.15
    }
    component Small: LogosText {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: root.cFaint
        font.pixelSize: root.fSmall
    }
    // "Show details" / "Hide details"
    component Toggle: LogosLink {
        property bool open: false
        property string what: qsTr("details")
        text: open ? qsTr("Hide %1").arg(what) : qsTr("Show %1").arg(what)
        underline: false
        linkColor: root.cSub
    }
    // A numbered step of the first-run checklist.
    component Step: RowLayout {
        id: step
        property int num: 1
        property bool done: false
        property bool current: false
        property string title: ""
        property string body: ""
        default property alias extra: stepCol.data
        Layout.fillWidth: true
        spacing: root.gap
        Rectangle {
            Layout.alignment: Qt.AlignTop
            implicitWidth: 28; implicitHeight: 28; radius: 14
            color: step.done ? Qt.rgba(root.cOk.r, root.cOk.g, root.cOk.b, 0.18) : step.current ? root.cAccent : "transparent"
            border.width: step.done || step.current ? 0 : 1
            border.color: root.cBorder
            LogosText {
                anchors.centerIn: parent
                text: step.done ? "✓" : String(step.num)
                font.pixelSize: root.fBody
                font.weight: Font.DemiBold
                color: step.done ? root.cOk : step.current ? root.cOnAccent : root.cFaint
            }
        }
        ColumnLayout {
            id: stepCol
            Layout.fillWidth: true
            spacing: root.gapXS
            LogosText {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                text: step.title
                font.pixelSize: root.fBody; font.weight: Font.DemiBold
                font.strikeout: false
                color: step.done ? root.cSub : root.cText
            }
            Para { visible: step.body !== "" && !step.done; text: step.body }
        }
    }
    // A label and a value in the details lists.
    component Fact: RowLayout {
        property string label: ""
        default property alias value: factValue.data
        Layout.fillWidth: true
        spacing: root.gap
        LogosText { Layout.preferredWidth: 150; Layout.alignment: Qt.AlignTop; text: parent.label; color: root.cFaint; font.pixelSize: root.fSmall; wrapMode: Text.WordWrap }
        ColumnLayout { id: factValue; Layout.fillWidth: true; spacing: root.gapXS }
    }

    Rectangle { anchors.fill: parent; color: root.cBg }

    ColumnLayout {
        id: page
        anchors.fill: parent
        anchors.topMargin: root.gapXL
        spacing: root.gapL

        // ── header
        ColumnLayout {
            Layout.alignment: Qt.AlignHCenter
            Layout.fillWidth: true
            Layout.maximumWidth: root.contentMax
            Layout.leftMargin: root.gapXL; Layout.rightMargin: root.gapXL
            spacing: root.gapXS
            LogosText { text: qsTr("RLN Gifter"); font.pixelSize: root.fTitle; font.weight: Font.DemiBold; color: root.cText }
            Para { text: qsTr("To send messages on Logos (in Chat and other apps) you need a membership. Give one to a friend with a gift link, or claim the one you were sent.") }
        }

        LogosTabBar {
            id: tabs
            Layout.alignment: Qt.AlignHCenter
            Layout.fillWidth: true
            Layout.maximumWidth: root.contentMax
            Layout.leftMargin: root.gapXL; Layout.rightMargin: root.gapXL
            LogosTabButton { text: qsTr("Give a membership") }
            LogosTabButton { text: qsTr("Claim a gift") }
            LogosTabButton { text: qsTr("Buy memberships") }
        }

        LogosStateView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.coreMissing
            kind: LogosStateView.Error
            title: qsTr("RLN Gifter isn't fully installed")
            message: qsTr("Its background part (RLN Gifter Core) isn't running. Install it from the package manager, then restart Basecamp.")
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !root.coreMissing
            currentIndex: tabs.currentIndex

            // ════════════════ Give
            ScrollView {
                id: giveScroll
                clip: true
                contentWidth: availableWidth

                ColumnLayout {
                    x: Math.max(root.gapXL, (giveScroll.availableWidth - width) / 2)
                    width: Math.min(giveScroll.availableWidth - root.gapXL * 2, root.contentMax)
                    spacing: root.gapL

                    LogosNotice {
                        Layout.fillWidth: true
                        shown: root.note !== ""
                        severity: root.noteBad ? LogosNotice.Error : LogosNotice.Success
                        message: root.cap(root.note)
                        closable: true
                        onDismissed: root.note = ""
                    }

                    // ── first run: three steps
                    Card {
                        visible: !root.setupDone
                        spacing: root.gapL
                        Heading { text: qsTr("Start giving in three steps") }

                        Step {
                            num: 1
                            done: root.isServing
                            current: !root.isServing
                            title: root.isServing ? qsTr("Giving is on") : qsTr("Turn on giving")
                            body: root.serving.state === "stopped" ? qsTr("So the people you send gifts to can claim them. It stays on, even after Basecamp restarts.") : ""
                            LogosNotice {
                                Layout.fillWidth: true
                                visible: root.running && !root.isServing || root.serving.state === "failed"
                                severity: root.serving.state === "failed" ? LogosNotice.Error : LogosNotice.Info
                                title: root.givingTitle()
                                message: root.givingText()
                            }
                            LogosButton {
                                visible: !root.running
                                variant: LogosButton.Variant.Primary
                                text: root.serving.state === "failed" ? qsTr("Try again") : qsTr("Turn on giving")
                                        font.pixelSize: root.fBody
                                onClicked: root.startGiving()
                            }
                        }
                        Step {
                            num: 2
                            done: root.walletReady && !root.walletEmpty
                            current: root.isServing && !done
                            title: done ? qsTr("Your wallet can pay for %1").arg(root.giftsWord(root.affordable)) : qsTr("Add funds to your wallet")
                            body: done ? "" : root.walletText()
                            LogosCopyableText {
                                Layout.fillWidth: true
                                visible: root.walletEmpty && !!root.wallet.account
                                text: root.wallet.account || ""
                                textItem.font.pixelSize: root.fSmall
                            }
                            LogosButton {
                                visible: !parent.parent.done && root.wallet.state !== "unknown"
                                compact: true
                                text: qsTr("Check again")
                                onClicked: root.refreshWallet()
                            }
                        }
                        Step {
                            num: 3
                            done: root.gifts.length > 0
                            current: root.isServing && !done
                            title: done ? qsTr("You made your first gift") : qsTr("Make your first gift")
                            body: qsTr("Below: say who it's for, then send them the link.")
                        }
                    }

                    // ── giving, once set up
                    Card {
                        visible: root.setupDone
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: root.gap
                            Rectangle {
                                Layout.alignment: Qt.AlignTop
                                Layout.topMargin: 6
                                implicitWidth: 10; implicitHeight: 10; radius: 5
                                color: root.paused ? root.cWarn : root.cOk
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: root.gapXS
                                Heading { text: root.givingTitle() }
                                Para { text: root.givingText() }
                            }
                            LogosSwitch {
                                Layout.alignment: Qt.AlignTop
                                text: qsTr("Accept claims")
                                checked: !root.paused
                                onToggled: { root.setAccepting(checked); checked = Qt.binding(function () { return !root.paused }) }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: root.gap
                            LogosStatCard {
                                Layout.fillWidth: true; Layout.preferredWidth: 1
                                minimumHeight: 0
                                label: qsTr("You can still give")
                                value: !root.walletReady ? "…" : root.walletEmpty ? qsTr("None") : root.giftsWord(root.affordable)
                                caption: root.walletEmpty ? qsTr("Wallet is empty") : qsTr("paid from your wallet")
                                severity: root.walletEmpty ? LogosStatCard.Warning : LogosStatCard.None
                            }
                            LogosStatCard {
                                Layout.fillWidth: true; Layout.preferredWidth: 1
                                minimumHeight: 0
                                label: qsTr("Waiting to be claimed")
                                value: String(root.counts.open || 0)
                                caption: (root.counts.open || 0) === 1 ? qsTr("gift link") : qsTr("gift links")
                            }
                            LogosStatCard {
                                Layout.fillWidth: true; Layout.preferredWidth: 1
                                minimumHeight: 0
                                label: qsTr("Memberships given")
                                value: String(root.counts.claims || 0)
                                caption: qsTr("so far")
                            }
                        }
                        // Wallet problems, once set up.
                        LogosNotice {
                            Layout.fillWidth: true
                            visible: !root.walletReady && root.wallet.state !== "unknown" || root.walletEmpty
                            severity: root.wallet.state === "unavailable" ? LogosNotice.Error : LogosNotice.Warning
                            title: root.walletEmpty ? qsTr("Add funds to keep giving") : ""
                            message: root.walletText() + (root.walletEmpty && root.wallet.account ? "\n" + root.wallet.account : "")
                            actions: [
                                LogosButton { compact: true; visible: root.walletEmpty && !!root.wallet.account; text: qsTr("Copy address"); onClicked: root.copy(root.wallet.account) },
                                LogosButton { compact: true; text: qsTr("Check again"); onClicked: root.refreshWallet() }
                            ]
                        }
                    }

                    // ── make a gift, or share the one just made
                    Card {
                        visible: root.made === null
                        spacing: root.gapL
                        Heading { text: qsTr("Make a gift") }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: root.gapS
                            LogosText { text: qsTr("Who is it for?"); color: root.cText; font.pixelSize: root.fBody }
                            LogosTextField {
                                id: labelField
                                Layout.fillWidth: true
                                placeholderText: qsTr("A name, like Bob from Chat. Only you see it.")
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: root.gapS
                            LogosText { text: qsTr("How many people can use it?"); color: root.cText; font.pixelSize: root.fBody }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: root.gap
                                LogosSegmentedControl {
                                    Layout.preferredWidth: 280
                                    Accessible.name: qsTr("How many people can use it")
                                    model: [qsTr("One person"), qsTr("A group")]
                                    currentIndex: root.forGroup ? 1 : 0
                                    onActivated: function (i) { root.forGroup = i === 1 }
                                }
                                LogosSpinBox {
                                    id: groupSize
                                    visible: root.forGroup
                                    from: 2; to: 1000; value: 5
                                    editable: true
                                }
                                LogosText { visible: root.forGroup; text: qsTr("people"); color: root.cSub; font.pixelSize: root.fBody }
                                Item { Layout.fillWidth: true }
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: root.gapS
                            LogosText { text: qsTr("How long can they claim it?"); color: root.cText; font.pixelSize: root.fBody }
                            LogosSegmentedControl {
                                Layout.preferredWidth: 440
                                Accessible.name: qsTr("How long the link works")
                                model: [qsTr("A day"), qsTr("A week"), qsTr("A month"), qsTr("3 months")]
                                currentIndex: root.validIdx
                                onActivated: function (i) { root.validIdx = i }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: root.gap
                            LogosButton {
                                variant: LogosButton.Variant.Primary
                                enabled: !root.making
                                text: root.making ? qsTr("Making…") : qsTr("Create gift link")
                                        font.pixelSize: root.fBody
                                onClicked: root.makeGift()
                            }
                            Small {
                                color: root.cWarn
                                visible: !root.isServing || root.walletEmpty
                                text: !root.isServing ? qsTr("Turn on giving first, or they can't claim it yet.")
                                                      : qsTr("Your wallet is empty, so a claim would fail. Add funds first.")
                            }
                        }
                    }

                    Card {
                        visible: root.made !== null
                        spacing: root.gapL
                        Heading {
                            text: root.made && root.made.label ? qsTr("Your gift for %1 is ready").arg(root.made.label) : qsTr("Your gift link is ready")
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: root.gapXL
                            LogosQrCode {
                                Layout.alignment: Qt.AlignTop
                                text: root.made ? root.made.link : ""
                                size: 176
                                Accessible.name: qsTr("The gift link as a QR code")
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignTop
                                spacing: root.gap
                                Para {
                                    color: root.cText
                                    text: root.made && root.made.label
                                        ? qsTr("Send this link to %1 in a private chat, or let them scan the code. They open RLN Gifter, choose Claim a gift, and paste it.").arg(root.made.label)
                                        : qsTr("Send this link in a private chat, or let them scan the code. They open RLN Gifter, choose Claim a gift, and paste it.")
                                }
                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: linkText.implicitHeight + root.gap * 2
                                    radius: root.radius
                                    color: root.cInset
                                    border.color: root.cLine
                                    LogosText {
                                        id: linkText
                                        anchors.fill: parent
                                        anchors.margins: root.gap
                                        text: root.made ? root.made.link : ""
                                        color: root.cSub
                                        font.pixelSize: root.fSmall
                                        wrapMode: Text.WrapAnywhere
                                        maximumLineCount: 2
                                        elide: Text.ElideRight
                                    }
                                }
                                RowLayout {
                                    spacing: root.gap
                                    LogosButton {
                                        variant: LogosButton.Variant.Primary
                                        text: root.justCopied ? qsTr("Copied ✓") : qsTr("Copy link")
                                        font.pixelSize: root.fBody
                                        onClicked: root.copy(root.claimIntentLink(root.made.link))
                                    }
                                    LogosButton { text: qsTr("Done"); font.pixelSize: root.fBody; onClicked: root.made = null }
                                }
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: root.gapXS
                            Small {
                                text: {
                                    if (!root.made) return ""
                                    var who = root.made.uses > 1 ? qsTr("Up to %1 people can use it").arg(root.made.uses) : qsTr("One person can use it")
                                    return qsTr("%1, until %2. Anyone who has the link can claim with it, so only send it to them.").arg(who).arg(root.day(root.made.expiresMs))
                                }
                            }
                            Small {
                                text: root.findable
                                    ? qsTr("Keep Basecamp open here until they've claimed it.")
                                    : qsTr("Keep Basecamp open here until they've claimed it. If you restart Basecamp first, this link stops working: send a new one.")
                            }
                        }
                    }

                    // ── the gifts
                    Card {
                        spacing: 0
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.bottomMargin: root.gapS
                            Heading { text: qsTr("Your gifts"); Layout.fillWidth: false }
                            LogosText { visible: root.gifts.length > 0; text: String(root.gifts.length); color: root.cFaint; font.pixelSize: root.fLead }
                            Item { Layout.fillWidth: true }
                        }
                        Para {
                            visible: root.gifts.length === 0
                            text: qsTr("No gifts yet. The gifts you make show up here, so you can see who has claimed theirs.")
                        }
                        Repeater {
                            model: root.gifts
                            delegate: Item {
                                id: giftRow
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                implicitHeight: rowL.implicitHeight + root.gap * 2
                                Rectangle { visible: giftRow.index > 0; anchors.top: parent.top; width: parent.width; height: 1; color: root.cLine }
                                RowLayout {
                                    id: rowL
                                    anchors.left: parent.left; anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: root.gap
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2
                                        LogosText {
                                            Layout.fillWidth: true; elide: Text.ElideRight
                                            text: giftRow.modelData.label || qsTr("A gift with no name")
                                            color: giftRow.modelData.state === "open" ? root.cText : root.cSub
                                            font.pixelSize: root.fBody
                                        }
                                        Small { text: root.giftWhen(giftRow.modelData) }
                                    }
                                    Rectangle {
                                        implicitWidth: 8; implicitHeight: 8; radius: 4
                                        color: root.giftColour(giftRow.modelData)
                                    }
                                    LogosText {
                                        text: root.giftStatus(giftRow.modelData)
                                        color: giftRow.modelData.state === "open" ? root.cText : root.cSub
                                        font.pixelSize: root.fBody
                                    }
                                    LogosButton {
                                        compact: true; visible: giftRow.modelData.state === "open"; text: qsTr("Share")
                                        onClicked: root.shareGift(giftRow.modelData)
                                    }
                                    LogosButton {
                                        compact: true
                                        text: giftRow.modelData.state === "open" ? qsTr("Cancel") : qsTr("Remove")
                                        onClicked: {
                                            if (giftRow.modelData.state === "open") { cancelDlg.gift = giftRow.modelData; cancelDlg.open() }
                                            else root.removeGift(giftRow.modelData)
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // ── details, for whoever needs them
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.bottomMargin: root.gapXXL
                        spacing: root.gap
                        Toggle {
                            what: qsTr("technical details")
                            open: root.showGiveDetails
                            onActivated: root.showGiveDetails = !root.showGiveDetails
                        }
                        Card {
                            visible: root.showGiveDetails
                            spacing: root.gap
                            Heading { text: qsTr("Your gifter") }
                            Fact {
                                label: qsTr("State")
                                LogosText { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cText; font.pixelSize: root.fSmall
                                    text: root.serving.state + (root.paused ? qsTr(" (paused)") : "") + (root.serving.error ? ": " + root.serving.error : "") }
                            }
                            Fact {
                                label: qsTr("Gifter name")
                                LogosCopyableText { Layout.fillWidth: true; text: root.st ? (root.st.authType || "") : ""; textItem.font.pixelSize: root.fSmall }
                            }
                            Fact {
                                label: qsTr("Each gift allows")
                                LogosText { color: root.cText; font.pixelSize: root.fSmall; text: qsTr("%1 messages per 10 minutes").arg(root.st ? root.st.rate : 100) }
                            }
                            Fact {
                                visible: !!root.serving.peerId
                                label: qsTr("Peer ID")
                                LogosCopyableText { Layout.fillWidth: true; text: root.serving.peerId || ""; textItem.font.pixelSize: root.fSmall }
                            }
                            Fact {
                                visible: root.isServing
                                label: qsTr("Findable by name")
                                LogosText {
                                    Layout.fillWidth: true; wrapMode: Text.WordWrap; font.pixelSize: root.fSmall
                                    color: root.findable ? root.cText : root.cWarn
                                    text: root.findable ? qsTr("Yes: advertised to %1 peers. Links keep working after a restart.").arg(root.serving.advertisedToPeers)
                                        : root.serving.advertiseError ? qsTr("No (%1). Claims use the address in the link.").arg(root.serving.advertiseError)
                                        : qsTr("Not yet: no discovery peers reached. Claims use the address in the link, which changes when Basecamp restarts.")
                                }
                            }
                            Fact {
                                visible: root.isServing
                                label: qsTr("Address in links")
                                Small { text: qsTr("Others connect straight to this computer. Behind a home router, forward a port and enter your public address (for example /ip4/203.0.113.5/tcp/9111). Leave empty to use the detected one.") }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: root.gapS
                                    LogosTextField {
                                        id: addrField
                                        Layout.fillWidth: true
                                        placeholderText: root.serving.detectedAddr ? qsTr("Detected: %1").arg(root.serving.detectedAddr) : qsTr("/ip4/…/tcp/…")
                                        text: root.st ? (root.st.publicAddr || "") : ""
                                    }
                                    LogosButton { compact: true; text: qsTr("Save"); onClicked: root.saveAddress(addrField.text.trim()) }
                                }
                            }
                            Heading { text: qsTr("Wallet"); Layout.topMargin: root.gapS }
                            Fact {
                                label: qsTr("State")
                                LogosText { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cText; font.pixelSize: root.fSmall
                                    text: root.wallet.state + (root.wallet.error ? ": " + root.wallet.error : "") }
                            }
                            Fact {
                                visible: !!root.wallet.account
                                label: qsTr("Account")
                                LogosCopyableText { Layout.fillWidth: true; text: root.wallet.account || ""; textItem.font.pixelSize: root.fSmall }
                            }
                            Fact {
                                visible: root.wallet.balance !== undefined
                                label: qsTr("Balance")
                                LogosText { color: root.cText; font.pixelSize: root.fSmall; text: qsTr("%1 LEZ testnet units").arg(root.units(root.wallet.balance)) }
                            }
                            Fact {
                                visible: !!root.wallet.approxCost
                                label: qsTr("Cost per gift")
                                LogosText { color: root.cText; font.pixelSize: root.fSmall; text: qsTr("about %1 units, mostly the transaction fee").arg(root.units(root.wallet.approxCost)) }
                            }
                            LogosButton { compact: true; text: qsTr("Check wallet again"); onClicked: root.refreshWallet() }
                        }
                    }
                }
            }

            // ════════════════ Claim a gift
            ScrollView {
                id: claimScroll
                clip: true
                contentWidth: availableWidth

                ColumnLayout {
                    x: Math.max(root.gapXL, (claimScroll.availableWidth - width) / 2)
                    width: Math.min(claimScroll.availableWidth - root.gapXL * 2, root.contentMax)
                    spacing: root.gapL

                    // In progress
                    Card {
                        visible: root.claimBusy
                        spacing: root.gapL
                        Heading { text: qsTr("Claiming your membership…") }
                        LogosStageLane {
                            Layout.fillWidth: true
                            busy: true
                            pulseDuration: 0
                            currentIndex: root.redeemSt.stage === "chain" ? 2 : root.redeemSt.stage === "gifter" ? 1 : 0
                            stages: [
                                LogosStage { label: qsTr("Getting ready") },
                                LogosStage { label: qsTr("Asking the giver") },
                                LogosStage { label: qsTr("Confirming") }
                            ]
                        }
                        Para {
                            color: root.cText
                            text: root.redeemSt.stage === "chain"
                                ? qsTr("They said yes. Now the network confirms your membership, which usually takes a few minutes.")
                                : root.redeemSt.stage === "gifter"
                                ? qsTr("Contacting the person who sent the gift. Their Basecamp needs to be open.")
                                : qsTr("Getting your Basecamp ready to claim.")
                        }
                        Small { text: qsTr("You can close this window; it carries on by itself.") }
                    }

                    // Done
                    Card {
                        visible: root.claimResult && root.claimState === "granted"
                        spacing: root.gap
                        Rectangle {
                            Layout.alignment: Qt.AlignHCenter
                            implicitWidth: 56; implicitHeight: 56; radius: 28
                            color: Qt.rgba(root.cOk.r, root.cOk.g, root.cOk.b, 0.16)
                            LogosText { anchors.centerIn: parent; text: "✓"; color: root.cOk; font.pixelSize: 28; font.weight: Font.DemiBold }
                        }
                        LogosText {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            font.pixelSize: root.fTitle; font.weight: Font.DemiBold
                            color: root.cText
                            text: root.alreadyMember ? qsTr("You already have a membership") : qsTr("You can now send messages")
                        }
                        Para {
                            horizontalAlignment: Text.AlignHCenter
                            text: root.alreadyMember
                                ? qsTr("You could already send messages, so this gift wasn't used. Pass the link on to someone who needs it.")
                                : qsTr("Chat and your other apps use it right away: go back and reply. If a message still doesn't go out, restart Basecamp.")
                        }
                        LogosButton {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.topMargin: root.gapS
                            text: qsTr("Done")
                            font.pixelSize: root.fBody
                            onClicked: { root.seenDoneMs = root.redeemSt.doneMs || 0; linkArea.text = "" }
                        }
                    }

                    // Refused, or failed: say why, then let them paste again
                    LogosNotice {
                        Layout.fillWidth: true
                        visible: root.claimResult && root.claimState === "refused"
                        severity: LogosNotice.Warning
                        title: qsTr("This gift can't be used")
                        message: root.refusalText() + "\n" + qsTr("Ask the person who sent it for a new link.")
                    }
                    LogosNotice {
                        Layout.fillWidth: true
                        visible: root.claimResult && root.claimState === "failed"
                        severity: LogosNotice.Error
                        title: qsTr("Couldn't claim the gift")
                        message: root.failureText()
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: root.claimResult && root.claimState !== "granted" && !!(root.redeemSt.message || root.redeemSt.detail)
                        spacing: root.gapS
                        Toggle { open: root.showClaimDetails; onActivated: root.showClaimDetails = !root.showClaimDetails }
                        Small {
                            visible: root.showClaimDetails
                            text: [root.redeemSt.message, root.redeemSt.detail, root.redeemSt.gifter ? qsTr("Gifter: %1").arg(root.redeemSt.gifter) : ""]
                                  .filter(function (s) { return !!s }).join("\n")
                        }
                    }

                    // Paste
                    Card {
                        visible: !root.claimBusy && !(root.claimResult && root.claimState === "granted")
                        spacing: root.gap
                        Heading { text: qsTr("Got a gift link?") }
                        Para {
                            text: qsTr("Someone gave you a membership so you can send messages. Paste the link they sent you; pasting the whole message is fine too. It's free for you: they pay for it.")
                        }
                        LogosTextArea {
                            id: linkArea
                            Layout.fillWidth: true
                            Layout.preferredHeight: 96
                            placeholderText: qsTr("Paste the gift link here (it starts with logos-rln-gift: or logos-rln-token:)")
                            wrapMode: TextEdit.WrapAnywhere
                            onTextChanged: root.receiveError = ""
                        }
                        Small {
                            readonly property bool looksWrong: linkArea.text.trim() !== "" && !root.isClaimLink(linkArea.text)
                            visible: looksWrong
                            color: root.cWarn
                            text: qsTr("That doesn't look like a gift link. A gift link starts with logos-rln-gift: or logos-rln-token:")
                        }
                        LogosNotice {
                            Layout.fillWidth: true
                            shown: root.receiveError !== ""
                            severity: LogosNotice.Error
                            message: root.receiveError
                        }
                        LogosButton {
                            Layout.topMargin: root.gapXS
                            variant: LogosButton.Variant.Primary
                            enabled: root.isClaimLink(linkArea.text)
                            text: root.claimResult && root.claimState === "failed" ? qsTr("Try again") : qsTr("Claim my membership")
                                        font.pixelSize: root.fBody
                            onClicked: root.claim()
                        }
                    }
                }
            }

            // ════════════════ Buy memberships (from a mint)
            ScrollView {
                id: buyScroll
                clip: true
                contentWidth: availableWidth

                ColumnLayout {
                    x: Math.max(root.gapXL, (buyScroll.availableWidth - width) / 2)
                    width: Math.min(buyScroll.availableWidth - root.gapXL * 2, root.contentMax)
                    spacing: root.gapL

                    // ── orders on their way
                    Repeater {
                        model: root.openOrders
                        delegate: Card {
                            id: orderCard
                            required property var modelData
                            readonly property var o: modelData
                            readonly property var q: o.quote || ({})
                            readonly property bool waitingPay: o.state === "awaiting_payment"
                            spacing: root.gap

                            Heading {
                                text: o.state === "quoting" ? qsTr("Getting a price from the mint…")
                                    : o.state === "failed" ? qsTr("This purchase didn't go through")
                                    : o.payTx ? qsTr("Payment sent, waiting for your links")
                                    : qsTr("Pay %1 units for %2").arg(root.units(q.amount)).arg(root.linksWord(o.n))
                            }
                            Para {
                                visible: orderCard.waitingPay && !o.payTx
                                text: qsTr("Send exactly this amount to the payment account below. It belongs to this purchase only. Your links appear here by themselves once the mint sees the payment, usually within two minutes.")
                            }
                            Para {
                                visible: orderCard.waitingPay && !!o.payTx
                                text: (o.received && o.received !== "0")
                                    ? qsTr("The mint has received %1 of %2 units so far.").arg(root.units(o.received)).arg(root.units(q.amount))
                                    : qsTr("The network is confirming your payment. This usually takes a minute or two; you can close this window.")
                            }
                            Para { visible: o.state === "quoting"; text: qsTr("This takes a few seconds. The mint has to be online.") }

                            Fact {
                                visible: orderCard.waitingPay
                                label: qsTr("Amount")
                                LogosCopyableText { Layout.fillWidth: true; text: q.amount || ""; textItem.font.pixelSize: root.fBody }
                            }
                            Fact {
                                visible: orderCard.waitingPay
                                label: qsTr("Pay to")
                                LogosCopyableText { Layout.fillWidth: true; text: q.payTo || ""; textItem.font.pixelSize: root.fSmall }
                            }

                            // Paying from this Basecamp's LEZ wallet
                            RowLayout {
                                Layout.fillWidth: true
                                visible: orderCard.waitingPay && !o.payTx && root.lezAccts.length > 0
                                spacing: root.gap
                                LogosComboBox {
                                    id: fromAcct
                                    Layout.fillWidth: true
                                    Accessible.name: qsTr("Pay from")
                                    model: root.lezAccts.map(function (a) { return root.shortAcct(a.account) + "  ·  " + root.units(a.balance) + " " + qsTr("units") })
                                    currentIndex: root.richestAcct(q.amount)
                                }
                                LogosButton {
                                    variant: LogosButton.Variant.Primary
                                    enabled: !o.paying && fromAcct.currentIndex >= 0
                                    text: o.paying ? qsTr("Paying…") : qsTr("Pay from my LEZ wallet")
                                    font.pixelSize: root.fBody
                                    onClicked: root.payOrder(o.ref, root.lezAccts[fromAcct.currentIndex].account)
                                }
                            }
                            Small {
                                visible: orderCard.waitingPay && !o.payTx && root.lezAccts.length === 0
                                text: root.lezNote()
                            }
                            LogosNotice {
                                Layout.fillWidth: true
                                shown: orderCard.waitingPay && !!o.payError
                                severity: LogosNotice.Error
                                message: qsTr("The payment wasn't sent: %1").arg(o.payError || "")
                            }
                            LogosNotice {
                                Layout.fillWidth: true
                                shown: o.state === "failed"
                                severity: LogosNotice.Warning
                                message: root.orderErrorText(o.lastError)
                            }
                            RowLayout {
                                spacing: root.gap
                                visible: o.state === "failed" || (orderCard.waitingPay && !o.payTx)
                                LogosButton {
                                    text: o.state === "failed" ? qsTr("Remove") : qsTr("Cancel purchase")
                                    font.pixelSize: root.fBody
                                    onClicked: root.cancelOrder(o.ref)
                                }
                                Small { visible: orderCard.waitingPay; Layout.fillWidth: true; text: qsTr("Only cancel if you haven't paid: a payment made after cancelling can't be collected.") }
                            }
                        }
                    }

                    // ── buy
                    Card {
                        spacing: root.gap
                        Heading { text: qsTr("Buy memberships to give away") }
                        Para {
                            text: qsTr("A mint sells memberships as links. You pay once, in LEZ, and get one link per membership. Give a link to anyone: it gets them a membership, with nothing for them to pay. The mint can't tell which link came from which purchase, so nobody can trace a membership back to you.")
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: root.gap
                            LogosTextField {
                                id: mintField
                                Layout.fillWidth: true
                                placeholderText: qsTr("Paste a mint link (it starts with logos-rln-mint:)")
                                Connections { target: mintField.textInput; function onAccepted() { if (mintField.text.indexOf("logos-rln-mint:") >= 0) root.openMint(mintField.text) } }
                            }
                            LogosButton {
                                text: qsTr("Open")
                                font.pixelSize: root.fBody
                                enabled: mintField.text.indexOf("logos-rln-mint:") >= 0
                                onClicked: root.openMint(mintField.text)
                            }
                        }
                        Small { visible: root.mintSt.state === "asking"; text: qsTr("Asking the mint what it sells…") }
                        LogosNotice {
                            Layout.fillWidth: true
                            shown: root.mintSt.state === "failed" || root.buyError !== ""
                            severity: LogosNotice.Error
                            message: root.buyError !== "" ? root.buyError : root.mintErrorText(root.mintInfo.error)
                        }
                        Small {
                            visible: root.mintSt.state === "ready" && root.offers.length === 0
                            text: qsTr("This mint has nothing on sale right now.")
                        }
                        Repeater {
                            model: root.offers
                            delegate: Rectangle {
                                id: offer
                                required property var modelData
                                readonly property var k: modelData
                                Layout.fillWidth: true
                                implicitHeight: offerRow.implicitHeight + root.gap * 2
                                radius: root.radius
                                color: root.cInset
                                border.color: root.cLine
                                RowLayout {
                                    id: offerRow
                                    anchors.fill: parent
                                    anchors.margins: root.gap
                                    spacing: root.gap
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: root.gapXS
                                        LogosText {
                                            Layout.fillWidth: true; wrapMode: Text.WordWrap
                                            text: qsTr("%1 units per membership").arg(root.units(offer.k.price))
                                            color: root.cText; font.pixelSize: root.fBody; font.weight: Font.DemiBold
                                        }
                                        Small {
                                            text: qsTr("Links work until %1. Unused ones can be handed back until %2 for %3 units each.")
                                                .arg(root.dayTime(offer.k.claimUntilMs)).arg(root.dayTime(offer.k.refundUntilMs))
                                                .arg(root.units(String((offer.k.price || 0) - (offer.k.refundFee || 0))))
                                        }
                                    }
                                    LogosSpinBox { id: qty; from: 1; to: 20; value: 1; editable: true }
                                    LogosButton {
                                        variant: LogosButton.Variant.Primary
                                        text: qty.value === 1 ? qsTr("Buy 1") : qsTr("Buy %1").arg(qty.value)
                                        font.pixelSize: root.fBody
                                        enabled: !root.buying
                                        onClicked: root.buyFrom(offer.k.id, qty.value)
                                    }
                                }
                            }
                        }
                    }

                    // ── the links bought or received
                    Card {
                        spacing: 0
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.bottomMargin: root.gapS
                            Heading { text: qsTr("Your membership links"); Layout.fillWidth: false }
                            LogosText { visible: root.liveTokens.length > 0; text: String(root.liveTokens.length); color: root.cFaint; font.pixelSize: root.fLead }
                            Item { Layout.fillWidth: true }
                        }
                        Para {
                            visible: root.shownTokens.length === 0
                            text: qsTr("None yet. The links you buy show up here. Copy one and send it in a private chat, or use one yourself.")
                        }
                        Repeater {
                            model: root.shownTokens
                            delegate: ColumnLayout {
                                id: tokRow
                                required property var modelData
                                readonly property var t: modelData
                                readonly property bool usable: t.state === "held" && t.phase === "claimable"
                                readonly property bool refundable: t.state === "held" && t.phase === "refundable"
                                readonly property bool working: !!(t.op && t.op.state === "working")
                                Layout.fillWidth: true
                                spacing: root.gapS
                                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.cLine; Layout.topMargin: root.gapS }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: root.gap
                                    Rectangle { implicitWidth: 8; implicitHeight: 8; radius: 4; color: tokRow.usable ? root.cAccent : tokRow.refundable ? root.cWarn : root.cFaint }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2
                                        LogosText { Layout.fillWidth: true; text: root.tokenTitle(tokRow.t); color: tokRow.usable || tokRow.refundable ? root.cText : root.cSub; font.pixelSize: root.fBody; wrapMode: Text.WordWrap }
                                        Small { text: root.tokenWhen(tokRow.t); visible: text !== "" }
                                    }
                                    LogosButton {
                                        visible: tokRow.usable
                                        variant: tokRow.t.sharedMs ? LogosButton.Variant.Secondary : LogosButton.Variant.Primary
                                        text: root.copiedToken === tokRow.t.id ? qsTr("Copied ✓") : qsTr("Copy link")
                                        font.pixelSize: root.fBody
                                        enabled: !tokRow.working
                                        onClicked: root.copyToken(tokRow.t.id)
                                    }
                                    LogosButton {
                                        visible: tokRow.refundable
                                        text: qsTr("Hand back")
                                        font.pixelSize: root.fBody
                                        enabled: !tokRow.working
                                        onClicked: { root.refundFor = tokRow.t.id; refundField.text = root.lezAccts.length ? root.lezAccts[0].account : "" }
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.leftMargin: 20
                                    visible: tokRow.usable && !tokRow.working
                                    spacing: root.gapL
                                    LogosLink { text: qsTr("Use it myself"); underline: false; linkColor: root.cSub; onActivated: root.useToken(tokRow.t.id) }
                                    LogosLink { text: qsTr("Get a fresh link"); underline: false; linkColor: root.cSub; onActivated: root.swapToken(tokRow.t.id) }
                                    Item { Layout.fillWidth: true }
                                }
                                Small {
                                    Layout.leftMargin: 20
                                    visible: !!tokRow.t.op && tokRow.t.op.state !== "done" || (!!tokRow.t.op && tokRow.t.op.op === "refund")
                                    color: tokRow.t.op && tokRow.t.op.state === "failed" ? root.cWarn : root.cFaint
                                    text: root.tokenOpText(tokRow.t.op)
                                }
                                // Handing back: where the refund goes
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.leftMargin: 20
                                    visible: root.refundFor === tokRow.t.id
                                    spacing: root.gapS
                                    Small { text: qsTr("The mint pays %1 units to this LEZ account:").arg(root.units(String((tokRow.t.price || 0) - (tokRow.t.refundFee || 0)))) }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: root.gap
                                        LogosTextField {
                                            id: refundField
                                            Layout.fillWidth: true
                                            placeholderText: qsTr("Your LEZ account")
                                        }
                                        LogosButton {
                                            variant: LogosButton.Variant.Primary
                                            text: qsTr("Hand back")
                                            font.pixelSize: root.fBody
                                            enabled: refundField.text.trim().length >= 32
                                            onClicked: root.refundToken(tokRow.t.id, refundField.text.trim())
                                        }
                                        LogosButton { text: qsTr("Cancel"); font.pixelSize: root.fBody; onClicked: root.refundFor = "" }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    LogosWarningDialog {
        id: cancelDlg
        property var gift: null
        anchors.centerIn: parent
        preferredWidth: 420
        title: qsTr("Cancel this gift?")
        message: cancelDlg.gift && cancelDlg.gift.label
            ? qsTr("%1 won't be able to claim it any more. Anyone who already claimed keeps their membership.").arg(cancelDlg.gift.label)
            : qsTr("Nobody will be able to claim it any more. Anyone who already claimed keeps their membership.")
        leftActions: [ LogosButton { text: qsTr("Keep it"); onClicked: cancelDlg.close() } ]
        rightActions: [ LogosButton {
            variant: LogosButton.Variant.Primary
            text: qsTr("Cancel gift")
            onClicked: { root.cancelGift(cancelDlg.gift); cancelDlg.close() }
        } ]
    }
}
