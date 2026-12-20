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
    function callVia(method, args, cb) {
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
        callVia("redeem", [linkArea.text], function (raw) {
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
                                        onClicked: root.copy(root.made.link)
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
                                : qsTr("One last step: restart Basecamp. Chat and your other apps pick up the new membership when they start again. In Chat, start a new conversation with the person who sent the gift: chats from before the restart can only be read.")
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
                            placeholderText: qsTr("Paste the gift link here (it starts with logos-rln-gift:)")
                            wrapMode: TextEdit.WrapAnywhere
                            onTextChanged: root.receiveError = ""
                        }
                        Small {
                            readonly property bool looksWrong: linkArea.text.trim() !== "" && linkArea.text.indexOf("logos-rln-gift:") < 0
                            visible: looksWrong
                            color: root.cWarn
                            text: qsTr("That doesn't look like a gift link. A gift link starts with logos-rln-gift:")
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
                            enabled: linkArea.text.indexOf("logos-rln-gift:") >= 0
                            text: root.claimResult && root.claimState === "failed" ? qsTr("Try again") : qsTr("Claim my membership")
                                        font.pixelSize: root.fBody
                            onClicked: root.claim()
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
