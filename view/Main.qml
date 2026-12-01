import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Logos.Theme
import Logos.Controls

// Morpheus over Logos: the view over morpheus_client (Morpheus's consumer node + a local wallet, traffic over
// Logos Delivery via morpheus_bridge_core). Shows where things stand and offers a small chat to try it; the same
// OpenAI-compatible URL works in AI Gateway. Every core call is async.
Item {
    id: root
    width: 1000
    height: 760

    property var st: null            // morpheus_client.status()
    property string coreError: ""
    property var chat: []             // [{role, content}]
    property bool asking: false
    property string chatError: ""
    property string copied: ""

    function callCore(m, a, cb) {
        var done = function (r) { try { cb(r === undefined || r === null ? "" : String(r)); } catch (e) { console.warn("morpheus", m, e); } };
        if (typeof logos === "undefined" || !logos) { Qt.callLater(function () { done(""); }); return; }
        if (typeof logos.callModuleAsync === "function") {
            try { logos.callModuleAsync("morpheus_client", m, a || [], done, 20000); } catch (e) { Qt.callLater(function () { done(""); }); }
            return;
        }
        Qt.callLater(function () { var r = ""; try { r = logos.callModule("morpheus_client", m, a || []); } catch (e) {} done(r); });
    }
    function parse(raw) {
        var s = String(raw || "").trim();
        for (var i = 0; i < 2 && s.charAt(0) === "\""; i++) { try { s = String(JSON.parse(s)).trim(); } catch (e) { return null; } }
        if (s.charAt(0) !== "{") return null;
        try { return JSON.parse(s); } catch (e) { return null; }
    }
    function refresh() {
        callCore("status", [], function (r) {
            var v = parse(r);
            if (v) { root.st = v; root.coreError = ""; }
            else root.coreError = "morpheus_client isn't answering yet (it starts with Basecamp; give it a few seconds).";
        });
    }
    Timer { interval: 3000; running: true; repeat: true; triggeredOnStart: true; onTriggered: root.refresh() }

    function ok(b) { return b ? "✓" : "…"; }
    function stepColor(b) { return b ? Theme.palette.primary : Theme.palette.textTertiary; }
    function balanceOk() { return st && st.balances && parseFloat(st.balances.mor) > 0; }

    // Views can't make network requests in Basecamp: the core sends the chat and we poll its job
    property string jobId: ""
    function send() {
        var text = input.text.trim();
        if (!text || root.asking || !st) return;
        var msgs = root.chat.slice(); msgs.push({ role: "user", content: text });
        root.chat = msgs; input.text = ""; root.asking = true; root.chatError = "";
        var req = JSON.stringify({ model: (st.network && st.network.model) || "", messages: msgs });
        callCore("chatStart", [req], function (r) {
            var v = parse(r);
            if (!v || !v.ok) { root.asking = false; root.chatError = v && v.error ? v.error : "morpheus_client didn't take the request"; return; }
            root.jobId = v.jobId; poll.start();
        });
    }
    Timer {
        id: poll; interval: 1000; repeat: true
        onTriggered: root.callCore("chatJob", [root.jobId], function (r) {
            var v = root.parse(r);
            if (!v || v.state === "running") return;
            poll.stop(); root.asking = false;
            if (v.state === "done") { var m = root.chat.slice(); m.push({ role: "assistant", content: v.answer }); root.chat = m; }
            else root.chatError = v.error || "no answer";
        })
    }
    function copy(s) { clip.text = s; clip.selectAll(); clip.copy(); root.copied = s; copiedTimer.restart(); }
    TextEdit { id: clip; visible: false }
    Timer { id: copiedTimer; interval: 2000; onTriggered: root.copied = "" }

    Rectangle { anchors.fill: parent; color: Theme.palette.background }

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth
        ColumnLayout {
            width: parent.width
            spacing: Theme.spacing.large
            Item { Layout.preferredHeight: Theme.spacing.medium }

            ColumnLayout {
                Layout.leftMargin: Theme.spacing.xlarge; Layout.rightMargin: Theme.spacing.xlarge
                Layout.fillWidth: true
                spacing: Theme.spacing.small
                LogosText { textFormat: Text.PlainText; text: "Morpheus over Logos"; font.pixelSize: Theme.typography.pageTitleText; font.weight: Font.Bold; color: Theme.palette.text }
                LogosText {
                    textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                    text: "Decentralised inference from the Morpheus network. Morpheus's consumer node runs here with your own wallet; prompts and answers travel sealed over Logos Delivery to the provider."
                    color: Theme.palette.textSecondary; font.pixelSize: Theme.typography.primaryText
                }
                LogosText {
                    visible: !!(root.st && root.st.network); textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                    text: root.st && root.st.network ? ("Network: " + root.st.network.name + " (chain " + root.st.network.chainId + ")") : ""
                    color: Theme.palette.textTertiary; font.pixelSize: Theme.typography.secondaryText
                }
            }

            // ── where things stand ──
            Rectangle {
                Layout.leftMargin: Theme.spacing.xlarge; Layout.rightMargin: Theme.spacing.xlarge
                Layout.fillWidth: true
                implicitHeight: steps.implicitHeight + 2 * Theme.spacing.large
                radius: Theme.spacing.radiusLarge; color: Theme.palette.backgroundElevated; border.color: Theme.palette.borderHairline
                ColumnLayout {
                    id: steps
                    anchors.fill: parent; anchors.margins: Theme.spacing.large
                    spacing: Theme.spacing.medium
                    LogosText { textFormat: Text.PlainText; text: "Status"; font.pixelSize: Theme.typography.panelTitleText; font.weight: Font.Bold; color: Theme.palette.text }
                    LogosText { visible: root.coreError !== ""; textFormat: Text.PlainText; text: root.coreError; color: Theme.palette.textSecondary; font.pixelSize: Theme.typography.primaryText; Layout.fillWidth: true; wrapMode: Text.WordWrap }

                    Repeater {
                        model: root.st ? [
                            { done: !!root.st.network, label: "Network", detail: root.st.network ? ("provider " + root.st.network.provider + ", model " + root.st.network.model) : ("reading " + root.st.gateway) },
                            { done: root.balanceOk(), label: "Wallet", detail: root.st.wallet + "  ·  " + root.st.balances.eth + " ETH, " + root.st.balances.mor + " MOR" },
                            { done: root.st.node && root.st.node.running, label: "Morpheus node", detail: root.st.node && root.st.node.running ? "running" : "not running" },
                            { done: root.st.delivery && root.st.delivery.ready, label: "Logos Delivery", detail: root.st.delivery ? root.st.delivery.state : "" },
                            { done: root.st.session && root.st.session.id !== "", label: "Session", detail: root.st.session && root.st.session.id ? ("open, " + Math.round(root.st.session.endsInS / 60) + " min left") : "opens with your first message (on chain, a second or two)" }
                        ] : []
                        delegate: RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spacing.medium
                            LogosText { textFormat: Text.PlainText; text: root.ok(modelData.done); color: root.stepColor(modelData.done); font.pixelSize: Theme.typography.primaryText; font.weight: Font.Bold; Layout.preferredWidth: 20 }
                            LogosText { textFormat: Text.PlainText; text: modelData.label; color: Theme.palette.text; font.pixelSize: Theme.typography.primaryText; Layout.preferredWidth: 150 }
                            LogosText { textFormat: Text.PlainText; text: modelData.detail; color: Theme.palette.textSecondary; font.pixelSize: Theme.typography.secondaryText; Layout.fillWidth: true; elide: Text.ElideMiddle }
                        }
                    }
                    LogosText {
                        visible: !!(root.st && root.st.error); textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                        text: root.st && root.st.error ? root.st.error : ""; color: Theme.palette.error; font.pixelSize: Theme.typography.secondaryText
                    }
                    RowLayout {
                        visible: !!root.st
                        spacing: Theme.spacing.medium
                        LogosButton { text: root.copied && root.st && root.copied === root.st.wallet ? "Copied" : "Copy wallet address"; onClicked: root.copy(root.st.wallet) }
                        LogosButton { text: "Ask the faucet again"; onClicked: root.callCore("fund", [], function () { root.refresh(); }) }
                        LogosButton { text: "Close the session"; enabled: !!(root.st && root.st.session && root.st.session.id); onClicked: root.callCore("closeSession", [], function () { root.refresh(); }) }
                    }
                }
            }

            // ── try it ──
            Rectangle {
                Layout.leftMargin: Theme.spacing.xlarge; Layout.rightMargin: Theme.spacing.xlarge
                Layout.fillWidth: true
                implicitHeight: chatCol.implicitHeight + 2 * Theme.spacing.large
                radius: Theme.spacing.radiusLarge; color: Theme.palette.backgroundElevated; border.color: Theme.palette.borderHairline
                ColumnLayout {
                    id: chatCol
                    anchors.fill: parent; anchors.margins: Theme.spacing.large
                    spacing: Theme.spacing.medium
                    LogosText { textFormat: Text.PlainText; text: "Try it"; font.pixelSize: Theme.typography.panelTitleText; font.weight: Font.Bold; color: Theme.palette.text }
                    Repeater {
                        model: root.chat
                        delegate: ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            LogosText { textFormat: Text.PlainText; text: modelData.role === "user" ? "You" : "Morpheus"; color: Theme.palette.textTertiary; font.pixelSize: Theme.typography.secondaryText }
                            LogosText { textFormat: Text.PlainText; text: modelData.content; color: Theme.palette.text; font.pixelSize: Theme.typography.primaryText; Layout.fillWidth: true; wrapMode: Text.WordWrap }
                        }
                    }
                    LogosText {
                        visible: root.asking; textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                        text: "Waiting for the provider… (the first message also opens a session on chain; the test provider's model is slow)"
                        color: Theme.palette.textSecondary; font.pixelSize: Theme.typography.secondaryText
                    }
                    LogosText { visible: root.chatError !== ""; textFormat: Text.PlainText; text: root.chatError; color: Theme.palette.error; font.pixelSize: Theme.typography.secondaryText; Layout.fillWidth: true; wrapMode: Text.WordWrap }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing.medium
                        LogosTextField { id: input; Layout.fillWidth: true; placeholderText: "Ask something…"; enabled: !root.asking; Keys.onReturnPressed: root.send(); Keys.onEnterPressed: root.send() }
                        LogosButton { text: "Send"; enabled: !root.asking && !!root.st && root.st.delivery && root.st.delivery.ready; onClicked: root.send() }
                    }
                }
            }

            // ── use it from AI Gateway ──
            Rectangle {
                Layout.leftMargin: Theme.spacing.xlarge; Layout.rightMargin: Theme.spacing.xlarge
                Layout.fillWidth: true
                implicitHeight: gwCol.implicitHeight + 2 * Theme.spacing.large
                radius: Theme.spacing.radiusLarge; color: Theme.palette.backgroundElevated; border.color: Theme.palette.borderHairline
                ColumnLayout {
                    id: gwCol
                    anchors.fill: parent; anchors.margins: Theme.spacing.large
                    spacing: Theme.spacing.small
                    LogosText { textFormat: Text.PlainText; text: "Use it from AI Gateway"; font.pixelSize: Theme.typography.panelTitleText; font.weight: Font.Bold; color: Theme.palette.text }
                    LogosText {
                        textFormat: Text.PlainText; Layout.fillWidth: true; wrapMode: Text.WordWrap
                        text: "Add an OpenAI-compatible connector with this base URL (any API key). AI Gateway labels it local because the URL is on this computer; your prompts do go to the Morpheus provider, sealed on the way."
                        color: Theme.palette.textSecondary; font.pixelSize: Theme.typography.secondaryText
                    }
                    RowLayout {
                        spacing: Theme.spacing.medium
                        LogosText { textFormat: Text.PlainText; text: root.st ? root.st.openai : ""; color: Theme.palette.text; font.pixelSize: Theme.typography.primaryText }
                        LogosButton { visible: !!root.st; text: root.copied && root.st && root.copied === root.st.openai ? "Copied" : "Copy"; onClicked: root.copy(root.st.openai) }
                    }
                }
            }
            Item { Layout.preferredHeight: Theme.spacing.large }
        }
    }
}
