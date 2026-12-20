// RLN Gifter: give RLN memberships from your own Basecamp, and claim one with a gift link.
//
// A thin view over rln_gifter_core. Every call goes through callVia (logos.callModuleAsync; never
// a blocking call in a view). It polls status() every 3 s while shown and the gift list after each
// change (and every 15 s), and redraws only what changed.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Logos.Theme
import Logos.Controls

Item {
    id: root
    width: 1000
    height: 760

    // ── colours: design-system tokens with fallbacks
    function tok(v, fb) { return (v === undefined || v === null) ? fb : v }
    readonly property var pal: (typeof Theme !== "undefined" && Theme.palette) ? Theme.palette : ({})
    readonly property var sp: (typeof Theme !== "undefined" && Theme.spacing) ? Theme.spacing : ({})
    readonly property color cBg: tok(pal.background, "#141416")
    readonly property color cSurface: tok(pal.surface, "#1c1c20")
    readonly property color cText: tok(pal.text, "#ececf1")
    readonly property color cSub: tok(pal.textSecondary, "#a8a8b3")
    readonly property color cFaint: tok(pal.textTertiary, "#74747f")
    readonly property color cLine: tok(pal.borderHairline, "#2e2e36")
    readonly property color cOk: tok(pal.success, "#5fbf7f")
    readonly property color cWarn: tok(pal.warning, "#e0b04a")
    readonly property color cBad: tok(pal.error, "#ef6f6c")
    readonly property int gap: tok(sp.medium, 12)
    readonly property int gapS: tok(sp.small, 8)
    readonly property int gapL: tok(sp.large, 20)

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
    property var gifts: []             // listGifts()
    property string giftsKey: ""       // the list as text: redraw only when it changes
    property var made: null            // the gift just made (its link shown big, with a QR)
    property string note: ""           // a one-line result of the last action
    property bool noteBad: false
    property bool coreMissing: false
    property bool statusInFlight: false

    readonly property var serving: st && st.serving ? st.serving : ({ state: "stopped" })
    readonly property var wallet: st && st.wallet ? st.wallet : ({ state: "unknown" })
    readonly property var redeemSt: st && st.redeem ? st.redeem : ({ state: "idle" })
    readonly property bool isServing: serving.state === "serving"
    readonly property bool running: ["starting", "waiting", "serving"].indexOf(serving.state) >= 0

    function say(text, bad) { root.note = text; root.noteBad = !!bad }

    function refresh() {
        if (root.statusInFlight) return
        root.statusInFlight = true
        callVia("status", [], function (raw) {
            root.statusInFlight = false
            var s = parse(raw)
            root.coreMissing = (s === null)
            if (s) root.st = s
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

    Timer { id: poll; interval: 3000; repeat: true; running: root.visible; triggeredOnStart: true; onTriggered: root.refresh() }
    Timer { interval: 15000; repeat: true; running: root.visible; triggeredOnStart: true; onTriggered: root.refreshGifts() }
    Timer { interval: 60000; repeat: true; running: root.visible; triggeredOnStart: true; onTriggered: root.refreshWallet() }
    Timer { id: statusSoon; interval: 1500; onTriggered: root.refresh() }

    // ── helpers for display
    function servingLabel() {
        if (root.coreMissing) return qsTr("Core not loaded")
        if (st && st.paused && root.isServing) return qsTr("Paused")
        switch (serving.state) {
        case "serving": return qsTr("Giving")
        case "starting": return qsTr("Starting")
        case "waiting": return qsTr("Waiting for the network")
        case "failed": return qsTr("Stopped by an error")
        default: return qsTr("Not running")
        }
    }
    function servingColour() {
        if (root.coreMissing || serving.state === "failed") return root.cBad
        if (st && st.paused) return root.cWarn
        if (root.isServing) return root.cOk
        if (root.running) return root.cWarn
        return root.cFaint
    }
    function units(s) {
        // Native LEZ units, shown with thousands separators (1 LEZ = 1,000,000,000 units).
        var t = String(s || "0"), out = ""
        for (var i = 0; i < t.length; i++) { if (i > 0 && (t.length - i) % 3 === 0) out += ","; out += t[i] }
        return out
    }
    function when(ms) {
        if (!ms) return ""
        var d = new Date(ms)
        return d.toLocaleDateString(Qt.locale(), Locale.ShortFormat)
    }
    function stateText(g) {
        switch (g.state) {
        case "open": return g.uses > 1 ? qsTr("%1 of %2 claimed").arg(g.claimCount).arg(g.uses) : qsTr("Not claimed yet")
        case "spent": return g.uses > 1 ? qsTr("All %1 claimed").arg(g.uses) : qsTr("Claimed")
        case "expired": return qsTr("Expired")
        case "revoked": return qsTr("Revoked")
        }
        return g.state
    }
    function stateColour(g) {
        return g.state === "open" ? root.cOk : g.state === "spent" ? root.cSub : root.cFaint
    }

    Rectangle { anchors.fill: parent; color: root.cBg }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: root.gapL
        spacing: root.gap

        // ── header
        RowLayout {
            Layout.fillWidth: true
            spacing: root.gap
            LogosText { text: qsTr("RLN Gifter"); font.pixelSize: 22; font.weight: Font.DemiBold; color: root.cText }
            LogosBadge { text: root.servingLabel(); color: root.servingColour() }
            Item { Layout.fillWidth: true }
            LogosText {
                visible: root.note !== ""
                text: root.note
                color: root.noteBad ? root.cBad : root.cSub
                elide: Text.ElideRight
                Layout.maximumWidth: 460
            }
        }
        LogosText {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: root.cSub
            text: qsTr("Sending on Logos Messaging needs an RLN membership. Give one to someone by sending them a gift link: their Basecamp claims it, and your wallet pays.")
        }

        LogosTabBar {
            id: tabs
            Layout.fillWidth: true
            LogosTabButton { text: qsTr("Give") }
            LogosTabButton { text: qsTr("Receive") }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabs.currentIndex

            // ── Give
            ScrollView {
                id: giveScroll
                clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: giveScroll.availableWidth
                    spacing: root.gap

                    LogosNotice {
                        Layout.fillWidth: true
                        visible: root.coreMissing
                        severity: LogosNotice.Error
                        title: qsTr("rln_gifter_core isn't running")
                        message: qsTr("Install RLN Gifter Core and restart Basecamp.")
                    }

                    // The gifter itself
                    LogosGroupBox {
                        Layout.fillWidth: true
                        title: qsTr("Your gifter")
                        ColumnLayout {
                            width: parent.width
                            spacing: root.gapS
                            LogosText {
                                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cSub
                                visible: !root.running
                                text: qsTr("Start it to accept claims. It runs while Basecamp runs, and starts again with Basecamp.")
                            }
                            LogosText {
                                Layout.fillWidth: true; wrapMode: Text.WordWrap
                                visible: !!serving.error
                                color: serving.state === "failed" ? root.cBad : root.cSub
                                text: serving.error || ""
                            }
                            RowLayout {
                                spacing: root.gap
                                LogosButton {
                                    visible: !root.running
                                    variant: LogosButton.Variant.Primary
                                    text: serving.state === "failed" ? qsTr("Try again") : qsTr("Start giving")
                                    onClicked: root.callVia("startServing", ["{}"], function (raw) {
                                        var r = root.parse(raw)
                                        if (r && r.error) root.say(r.error, true)
                                        statusSoon.restart()
                                    })
                                }
                                LogosSwitch {
                                    visible: root.running
                                    text: qsTr("Pause: refuse every claim for now")
                                    checked: !!(st && st.paused)
                                    onToggled: root.callVia("setPaused", [checked ? "1" : "0"], function () { statusSoon.restart() })
                                }
                            }
                            GridLayout {
                                visible: root.isServing
                                columns: 2
                                columnSpacing: root.gap
                                rowSpacing: 4
                                LogosText { text: qsTr("Gifter name"); color: root.cFaint }
                                LogosCopyableText { text: st ? st.authType : "" }
                                LogosText { text: qsTr("Rate per gift"); color: root.cFaint }
                                LogosText { text: qsTr("%1 messages per 10 minutes").arg(st ? st.rate : 100); color: root.cText }
                                LogosText { text: qsTr("Peer"); color: root.cFaint }
                                LogosCopyableText { text: serving.peerId || ""; Layout.fillWidth: true }
                                LogosText { text: qsTr("Discovery"); color: root.cFaint }
                                LogosText {
                                    readonly property bool reached: !!serving.advertised && (serving.advertisedToPeers || 0) > 0
                                    Layout.fillWidth: true; wrapMode: Text.WordWrap
                                    color: reached ? root.cText : root.cWarn
                                    text: reached ? qsTr("Advertised to %1 peers: claimants find your gifter by its name").arg(serving.advertisedToPeers)
                                        : serving.advertiseError ? qsTr("Not advertised: %1. Claims work through the address in the link.").arg(serving.advertiseError)
                                        : qsTr("No discovery peers reached yet, so claimants can't look your gifter up. Claims work through the address in the link, which changes when Basecamp restarts: send a fresh link if one fails.")
                                }
                            }
                            // Reachability: a claimant dials the gifter directly.
                            LogosText {
                                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cSub
                                visible: root.isServing
                                text: qsTr("Others must be able to reach this computer. Behind a home router, forward a port and enter the public address here (for example /ip4/203.0.113.5/tcp/9111).")
                            }
                            RowLayout {
                                visible: root.isServing
                                Layout.fillWidth: true
                                spacing: root.gapS
                                LogosTextField {
                                    id: addrField
                                    Layout.fillWidth: true
                                    placeholderText: serving.detectedAddr ? qsTr("Detected: %1").arg(serving.detectedAddr) : qsTr("/ip4/…/tcp/…")
                                    text: st ? (st.publicAddr || "") : ""
                                }
                                LogosButton {
                                    text: qsTr("Save address")
                                    onClicked: root.callVia("setPublicAddr", [addrField.text.trim()], function (raw) {
                                        var r = root.parse(raw)
                                        root.say(r && r.error ? r.error : qsTr("Saved. New links carry it; restart Basecamp to advertise it."), !!(r && r.error))
                                        root.refreshGifts()
                                    })
                                }
                            }
                        }
                    }

                    // The wallet that pays
                    LogosGroupBox {
                        Layout.fillWidth: true
                        title: qsTr("Wallet")
                        ColumnLayout {
                            width: parent.width
                            spacing: root.gapS
                            LogosText {
                                Layout.fillWidth: true; wrapMode: Text.WordWrap
                                color: wallet.state === "ready" ? root.cText : (wallet.error ? root.cBad : root.cSub)
                                text: wallet.error ? wallet.error
                                    : wallet.state === "ready" ? qsTr("Every membership you give is paid from Basecamp's RLN wallet (the same one that pays for your own).")
                                    : wallet.state === "unknown" ? qsTr("Reading the wallet…")
                                    : qsTr("The wallet is %1. A new wallet syncs with the chain first, which can take a few minutes.").arg(wallet.state)
                            }
                            GridLayout {
                                visible: !!wallet.account
                                columns: 2
                                columnSpacing: root.gap
                                rowSpacing: 4
                                LogosText { text: qsTr("Account"); color: root.cFaint }
                                LogosCopyableText { text: wallet.account || ""; Layout.fillWidth: true }
                                LogosText { text: qsTr("Balance"); color: root.cFaint }
                                LogosText { text: qsTr("%1 units").arg(root.units(wallet.balance)); color: root.cText }
                                LogosText { text: qsTr("Enough for"); color: root.cFaint }
                                LogosText {
                                    color: (wallet.affordable || 0) > 0 ? root.cText : root.cWarn
                                    text: qsTr("about %1 memberships (~%2 units each, mostly the transaction fee)").arg(wallet.affordable || 0).arg(root.units(wallet.approxCost))
                                }
                            }
                            LogosText {
                                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cSub
                                visible: !!wallet.account
                                text: qsTr("To fund it, send LEZ testnet units to the account above.")
                            }
                            LogosButton { text: qsTr("Check again"); compact: true; onClicked: root.refreshWallet() }
                        }
                    }

                    // A new gift
                    LogosGroupBox {
                        Layout.fillWidth: true
                        title: qsTr("New gift")
                        ColumnLayout {
                            width: parent.width
                            spacing: root.gapS
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: root.gapS
                                LogosTextField { id: labelField; Layout.fillWidth: true; placeholderText: qsTr("Who is it for? (only you see this)") }
                                LogosTextField { id: daysField; Layout.preferredWidth: 110; text: "7"; suffix: qsTr(" days"); validator: IntValidator { bottom: 1; top: 365 } }
                                LogosTextField { id: usesField; Layout.preferredWidth: 110; text: "1"; suffix: qsTr(" uses"); validator: IntValidator { bottom: 1; top: 1000 } }
                                LogosButton {
                                    variant: LogosButton.Variant.Primary
                                    text: qsTr("Make a gift")
                                    onClicked: root.callVia("createGift", [labelField.text.trim(), daysField.text || "7", usesField.text || "1"], function (raw) {
                                        var r = root.parse(raw)
                                        if (!r || r.error) { root.say(r ? r.error : qsTr("No answer from the core"), true); return }
                                        root.made = r.gift
                                        labelField.text = ""
                                        root.say(qsTr("Gift made. Send the link in a private message."), false)
                                        root.refreshGifts()
                                    })
                                }
                            }
                            LogosText {
                                Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cWarn
                                visible: !root.isServing
                                text: qsTr("Gifts can be made now, but they can only be claimed while your gifter is giving.")
                            }
                            RowLayout {
                                visible: root.made !== null
                                Layout.fillWidth: true
                                spacing: root.gap
                                LogosQrCode { text: root.made ? root.made.link : ""; size: 168 }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: root.gapS
                                    LogosText { text: root.made ? (root.made.label || qsTr("Gift")) : ""; font.weight: Font.DemiBold; color: root.cText }
                                    LogosCopyableText { Layout.fillWidth: true; text: root.made ? root.made.link : ""; textItem.wrapMode: Text.WrapAnywhere }
                                    LogosText {
                                        Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cSub
                                        text: qsTr("Anyone who has this link can claim with it, so send it privately (a chat DM, or show the QR in person). They paste it in RLN Gifter → Receive.")
                                    }
                                }
                            }
                        }
                    }

                    // The gifts
                    LogosGroupBox {
                        Layout.fillWidth: true
                        title: qsTr("Gifts (%1)").arg(root.gifts.length)
                        ColumnLayout {
                            width: parent.width
                            spacing: 0
                            LogosText { visible: root.gifts.length === 0; text: qsTr("No gifts yet."); color: root.cFaint }
                            Repeater {
                                model: root.gifts
                                delegate: Rectangle {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: row.implicitHeight + root.gapS * 2
                                    color: "transparent"
                                    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: root.cLine }
                                    RowLayout {
                                        id: row
                                        anchors.fill: parent
                                        anchors.topMargin: root.gapS; anchors.bottomMargin: root.gapS
                                        spacing: root.gap
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2
                                            LogosText { text: modelData.label || qsTr("(no label)"); color: root.cText; elide: Text.ElideRight; Layout.fillWidth: true }
                                            LogosText {
                                                color: root.cFaint; font.pixelSize: 12
                                                text: qsTr("Made %1 · expires %2").arg(root.when(modelData.createdMs)).arg(root.when(modelData.expiresMs))
                                            }
                                        }
                                        LogosText { text: root.stateText(modelData); color: root.stateColour(modelData) }
                                        LogosButton {
                                            compact: true; visible: modelData.state === "open"; text: qsTr("Show link")
                                            onClicked: root.made = modelData
                                        }
                                        LogosButton {
                                            compact: true
                                            text: modelData.state === "open" ? qsTr("Revoke") : qsTr("Remove")
                                            onClicked: root.callVia(modelData.state === "open" ? "revokeGift" : "removeGift", [modelData.id], function (raw) {
                                                var r = root.parse(raw)
                                                if (r && r.error) root.say(r.error, true)
                                                if (root.made && root.made.id === modelData.id) root.made = null
                                                root.refreshGifts()
                                            })
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // ── Receive
            ColumnLayout {
                spacing: root.gap
                LogosText {
                    Layout.fillWidth: true; wrapMode: Text.WordWrap; color: root.cSub
                    text: qsTr("Someone sent you a gift link (it starts with logos-rln-gift:). Paste it here, or the whole message it came in.")
                }
                LogosTextArea {
                    id: linkArea
                    Layout.fillWidth: true
                    Layout.preferredHeight: 110
                    placeholderText: "logos-rln-gift:1?…"
                    wrapMode: TextEdit.WrapAnywhere
                }
                RowLayout {
                    spacing: root.gap
                    LogosButton {
                        variant: LogosButton.Variant.Primary
                        enabled: linkArea.text.indexOf("logos-rln-gift:") >= 0 && root.redeemSt.state !== "asking"
                        text: qsTr("Claim the membership")
                        onClicked: root.callVia("redeem", [linkArea.text], function (raw) {
                            var r = root.parse(raw)
                            if (r && r.error) root.say(r.error, true)
                            statusSoon.restart()
                        })
                    }
                    LogosSpinner { visible: root.redeemSt.state === "asking"; running: visible }
                }
                LogosNotice {
                    Layout.fillWidth: true
                    visible: root.redeemSt.state !== "idle"
                    severity: root.redeemSt.state === "granted" ? LogosNotice.Success
                            : root.redeemSt.state === "asking" ? LogosNotice.Info
                            : root.redeemSt.state === "refused" ? LogosNotice.Warning : LogosNotice.Error
                    title: root.redeemSt.state === "granted" ? qsTr("Membership received")
                         : root.redeemSt.state === "asking" ? qsTr("Claiming…")
                         : root.redeemSt.state === "refused" ? qsTr("The gifter said no") : qsTr("The claim failed")
                    message: root.redeemSt.state === "asking"
                             ? (root.redeemSt.stage === "chain" ? qsTr("The gifter accepted. Waiting for the registration to show on chain (a few minutes).")
                                : root.redeemSt.stage === "gifter" ? qsTr("Finding the gifter on the network and asking it…")
                                : qsTr("Opening your RLN keystore…"))
                             : (root.redeemSt.message || "")
                }
                Item { Layout.fillHeight: true }
            }
        }
    }
}
