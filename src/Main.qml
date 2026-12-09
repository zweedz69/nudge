import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 560
    height: 680
    minimumWidth: 420
    minimumHeight: 460
    visible: true
    title: "Nudge"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property color warning: theme.colors.red || "#e5484d"

    // Done reminders stay out of the way until asked for.
    property bool showDone: false
    readonly property var shown: backend.reminders.filter(r => win.showDone || !r.done)
    readonly property int toCome: backend.reminders.filter(r => !r.done).length
    // The selection is a reminder, not a row: the list is rebuilt whenever
    // anything changes, and rows move as reminders come and go.
    property string selectedId: ""
    readonly property int selectedIndex: shown.findIndex(r => r.id === selectedId)
    onShownChanged: if (selectedIndex < 0) selectedId = shown.length > 0 ? shown[0].id : ""

    // What the When? field means right now, in milliseconds, or 0.
    readonly property double parsed: backend.parseWhen(whenField.text)
    readonly property bool dialogOpen: help.opened || settings.opened || removal.opened
    // As in vim, the window is either typed into or driven by single keys:
    // Escape leaves the fields, and Escape again or i goes back to them.
    readonly property bool typing: whatField.activeFocus || whenField.activeFocus
    readonly property bool singleKeys: !typing && !dialogOpen
    property Item fieldLeft: whatField

    function whenLabel(ms) {
        // Read so the label is written again when the language changes.
        void translator.language
        const moment = new Date(ms)
        const day = new Date(ms)
        day.setHours(0, 0, 0, 0)
        const today = new Date()
        today.setHours(0, 0, 0, 0)
        const ahead = Math.round((day - today) / 86400000)
        const date = ahead === 0 ? qsTr("Today") : ahead === 1 ? qsTr("Tomorrow") : ahead === -1 ? qsTr("Yesterday")
                   : moment.toLocaleDateString(Qt.locale(), Locale.LongFormat)
        return qsTr("%1 at %2").arg(date).arg(moment.toLocaleTimeString(Qt.locale(), Locale.ShortFormat))
    }

    function statusLabel(reminder) {
        switch (reminder.status) {
        case "done": return qsTr("Done")
        case "due": return qsTr("Due: check it off")
        case "scheduled": return reminder.fallback ? qsTr("ntfy will notify you, through the fallback server")
                                                   : qsTr("ntfy will notify you")
        case "waiting": return qsTr("Goes to ntfy closer to the time")
        case "local": return qsTr("This computer will notify you")
        case "both": return reminder.fallback ? qsTr("This computer and ntfy, through the fallback server, will notify you")
                                              : qsTr("ntfy and this computer will notify you")
        case "localError": return qsTr("This computer will notify you; not sent to ntfy: %1").arg(reminder.error)
        case "localWaiting": return qsTr("This computer will notify you; goes to ntfy closer to the time")
        case "unconfigured": return qsTr("Nothing is set up to notify you")
        default: return qsTr("Not sent: %1").arg(reminder.error)
        }
    }

    function noticeLabel() {
        switch (backend.noticeKind) {
        case "cancelFailed": return qsTr("ntfy didn't cancel the notification, so it may still arrive: %1").arg(backend.noticeDetail)
        case "testSent": return qsTr("Test notification sent.")
        case "testFailed": return qsTr("ntfy couldn't be reached: %1").arg(backend.noticeDetail)
        case "localFailed": return qsTr("The desktop notification couldn't be shown: %1").arg(backend.noticeDetail)
        case "timerFailed": return qsTr("The desktop notification couldn't be scheduled, so it only shows while Nudge is open: %1").arg(backend.noticeDetail)
        case "saveFailed": return qsTr("The reminders couldn't be saved to %1").arg(backend.noticeDetail)
        default: return ""
        }
    }

    function addReminder() {
        if (whatField.text.trim() === "") {
            whatField.forceActiveFocus()
            return
        }
        if (win.parsed === 0) {
            whenField.forceActiveFocus()
            return
        }
        const id = backend.add(whatField.text, whenField.text)
        if (id === "")
            return
        selectedId = id
        whatField.clear()
        whenField.clear()
        whatField.forceActiveFocus()
    }

    function select(step) {
        if (shown.length === 0)
            return
        const index = Math.max(0, Math.min(shown.length - 1, selectedIndex + step))
        selectedId = shown[index].id
        list.positionViewAtIndex(index, ListView.Contain)
    }

    function selectAt(index) {
        if (shown.length === 0)
            return
        selectedId = shown[Math.max(0, Math.min(shown.length - 1, index))].id
        list.positionViewAtIndex(selectedIndex, ListView.Contain)
    }

    // Ctrl+J and Ctrl+K move through the list from inside a field. The field
    // would take Ctrl+K itself, to delete to the end of the line, so they
    // are caught here before it sees them.
    function moveFromField(event) {
        if (event.modifiers !== Qt.ControlModifier || (event.key !== Qt.Key_J && event.key !== Qt.Key_K))
            return
        select(event.key === Qt.Key_J ? 1 : -1)
        event.accepted = true
    }

    function toggleSelected() {
        if (selectedIndex >= 0)
            backend.setDone(selectedId, !shown[selectedIndex].done)
    }

    function askToRemove(id) {
        selectedId = id
        if (selectedIndex >= 0)
            removal.open()
    }

    // Coming back to the window is a good moment to offer ntfy again what
    // it didn't take while the server was away.
    onActiveChanged: if (active) backend.retry()

    // The window is typed into, so nothing is on a bare key.
    Shortcut { sequence: "F1"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+?"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: win.close() }
    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Ctrl+N"; enabled: !win.dialogOpen; onActivated: whatField.forceActiveFocus() }
    Shortcut { sequence: "Ctrl+D"; enabled: !win.dialogOpen; onActivated: win.toggleSelected() }
    Shortcut { sequence: "Ctrl+R"; enabled: !win.dialogOpen; onActivated: win.askToRemove(win.selectedId) }
    Shortcut { sequence: "Ctrl+H"; enabled: !win.dialogOpen; onActivated: win.showDone = !win.showDone }
    Shortcut { sequence: "Ctrl+,"; enabled: !win.dialogOpen; onActivated: settings.open() }
    Shortcut { sequence: "Ctrl+J"; enabled: !win.dialogOpen; onActivated: win.select(1) }
    Shortcut { sequence: "Ctrl+K"; enabled: !win.dialogOpen; onActivated: win.select(-1) }

    // The single keys, once Escape has left the fields.
    // Escape goes back and forth: out of the fields to the list, and from
    // the list back into the field that was left.
    Shortcut {
        sequence: "Escape"
        enabled: !win.dialogOpen
        onActivated: {
            if (win.typing) {
                win.fieldLeft = whenField.activeFocus ? whenField : whatField
                list.forceActiveFocus()
            } else {
                win.fieldLeft.forceActiveFocus()
            }
        }
    }
    Shortcut { sequence: "J"; enabled: win.singleKeys; onActivated: win.select(1) }
    Shortcut { sequence: "K"; enabled: win.singleKeys; onActivated: win.select(-1) }
    Shortcut { sequence: "G"; enabled: win.singleKeys; onActivated: win.selectAt(0) }
    Shortcut { sequence: "Shift+G"; enabled: win.singleKeys; onActivated: win.selectAt(win.shown.length - 1) }
    Shortcut { sequence: "X"; enabled: win.singleKeys; onActivated: win.toggleSelected() }
    Shortcut { sequence: "D"; enabled: win.singleKeys; onActivated: win.askToRemove(win.selectedId) }
    Shortcut { sequence: "I"; enabled: win.singleKeys; onActivated: whatField.forceActiveFocus() }
    Shortcut { sequence: "?"; enabled: !win.typing && !settings.opened && !removal.opened; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: win.singleKeys; onActivated: win.close() }

    // A button on the accent. A highlighted Material button colors its caption
    // by its own rule, which can't be read on every accent.
    component AccentButton: Button {
        id: accentButton
        highlighted: true
        focusPolicy: Qt.NoFocus
        Material.roundedScale: theme.radius
        contentItem: Label {
            text: accentButton.text
            font: accentButton.font
            color: theme.accentForeground
            opacity: accentButton.enabled ? 1 : 0.5
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    component PlainButton: Button {
        flat: true
        focusPolicy: Qt.NoFocus
        Material.roundedScale: theme.radius
    }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 24
            spacing: 12

            TextField {
                id: whatField
                objectName: "whatField"
                Layout.fillWidth: true
                focus: true
                placeholderText: qsTr("Remind me to…")
                Material.roundedScale: theme.radius
                onAccepted: text.trim() === "" ? undefined : whenField.text.trim() === "" ? whenField.forceActiveFocus() : win.addReminder()
                Keys.onPressed: event => win.moveFromField(event)
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                TextField {
                    id: whenField
                    objectName: "whenField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("When?")
                    Material.roundedScale: theme.radius
                    onAccepted: win.addReminder()
                    Keys.onPressed: event => win.moveFromField(event)
                }

                AccentButton {
                    objectName: "addButton"
                    text: qsTr("Remind me")
                    enabled: whatField.text.trim() !== "" && win.parsed !== 0
                    onClicked: win.addReminder()
                }
            }

            // What the words were understood as, before anything is added.
            Label {
                objectName: "preview"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: whenField.text.trim() === "" ? qsTr("Try “tomorrow at 8am”, “in 20 minutes” or “December 3rd at 2am”")
                    : win.parsed === 0 ? qsTr("That isn't a time to come that Nudge can read")
                    : win.whenLabel(win.parsed)
                color: whenField.text.trim() === "" ? theme.foreground : win.parsed === 0 ? win.warning : theme.accent
                opacity: whenField.text.trim() === "" ? 0.6 : 1
            }

            Rectangle {
                objectName: "setupBanner"
                visible: backend.silent
                Layout.fillWidth: true
                implicitHeight: setupRow.implicitHeight + 16
                color: "transparent"
                border.color: theme.accent
                radius: theme.radius

                RowLayout {
                    id: setupRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("Nothing will notify you until desktop notifications are on or an ntfy topic is set.")
                    }
                    PlainButton {
                        text: qsTr("Set up")
                        onClicked: settings.open()
                    }
                }
            }

            Rectangle {
                objectName: "notice"
                visible: backend.noticeKind !== ""
                Layout.fillWidth: true
                implicitHeight: noticeRow.implicitHeight + 16
                color: "transparent"
                border.color: backend.noticeKind === "testSent" ? theme.accent : win.warning
                radius: theme.radius

                RowLayout {
                    id: noticeRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 8
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: win.noticeLabel()
                    }
                    PlainButton {
                        text: qsTr("Dismiss")
                        onClicked: backend.dismissNotice()
                    }
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                ListView {
                    id: list
                    objectName: "list"
                    anchors.fill: parent
                    clip: true
                    spacing: 2
                    model: win.shown
                    currentIndex: win.selectedIndex
                    // The list handles no keys of its own: the arrows it
                    // would take belong to nobody now, and j and k move.
                    keyNavigationEnabled: false
                    delegate: Rectangle {
                        id: row
                        required property var modelData
                        width: ListView.view.width
                        height: rowLayout.implicitHeight + 12
                        radius: Math.min(4, theme.radius)
                        color: modelData.id === win.selectedId ? theme.colors.selection : "transparent"

                        TapHandler { onTapped: win.selectedId = row.modelData.id }

                        RowLayout {
                            id: rowLayout
                            anchors.fill: parent
                            anchors.leftMargin: 4
                            anchors.rightMargin: 4
                            spacing: 4

                            CheckBox {
                                focusPolicy: Qt.NoFocus
                                checked: row.modelData.done
                                onToggled: backend.setDone(row.modelData.id, checked)
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Label {
                                    Layout.fillWidth: true
                                    text: row.modelData.text
                                    wrapMode: Text.Wrap
                                    font.strikeout: row.modelData.done
                                    opacity: row.modelData.done ? 0.6 : 1
                                }
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    font.pixelSize: 12
                                    text: qsTr("%1 · %2").arg(win.whenLabel(row.modelData.when)).arg(win.statusLabel(row.modelData))
                                    color: ["error", "localError", "unconfigured"].includes(row.modelData.status) ? win.warning
                                         : row.modelData.status === "due" ? theme.accent : theme.foreground
                                    opacity: ["error", "localError", "unconfigured", "due"].includes(row.modelData.status) ? 1 : 0.6
                                }
                            }
                            PlainButton {
                                text: qsTr("Remove")
                                onClicked: win.askToRemove(row.modelData.id)
                            }
                        }
                    }
                }

                Label {
                    objectName: "empty"
                    anchors.centerIn: parent
                    width: parent.width
                    visible: list.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    text: backend.reminders.length > 0 ? qsTr("Everything is checked off. Ctrl+H shows what's done.")
                                                       : qsTr("Nothing to remember yet. Say what and when above.")
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Label {
                    objectName: "count"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    opacity: 0.6
                    font.pixelSize: 12
                    text: qsTr("%Ln reminders to come", "", win.toCome)
                }
                Label {
                    opacity: 0.6
                    font.pixelSize: 12
                    text: qsTr("F1 shows the shortcuts")
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Enter", action: qsTr("Add the reminder") },
                    { keys: "Esc", action: qsTr("Switch between typing and the single keys") },
                    { keys: "j  k", action: qsTr("Move through the reminders") },
                    { keys: "Ctrl+J  Ctrl+K", action: qsTr("The same, while typing") },
                    { keys: "g  G", action: qsTr("Go to the first or last reminder") },
                    { keys: "x  Ctrl+D", action: qsTr("Check the reminder off, or put it back") },
                    { keys: "d  Ctrl+R", action: qsTr("Remove the reminder and cancel its notification") },
                    { keys: "i  Ctrl+N", action: qsTr("Write a new reminder") },
                    { keys: "Ctrl+H", action: qsTr("Show or hide what's done") },
                    { keys: "Ctrl+,", action: qsTr("Choose how you are notified") },
                    { keys: "?  F1", action: qsTr("Show or hide the shortcuts") },
                    { keys: "q  Ctrl+Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 120
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
    }

    Dialog {
        id: removal
        objectName: "removal"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onAccepted: backend.remove(win.selectedId)
        onOpened: removalContent.forceActiveFocus()
        // Back to the list, where the next reminder is one key away.
        onClosed: list.forceActiveFocus()

        contentItem: ColumnLayout {
            id: removalContent
            spacing: 16
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            // Enter or y removes; n or Escape, which closes the dialog, keeps.
            Keys.onReturnPressed: removal.accept()
            Keys.onEnterPressed: removal.accept()
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Y)
                    removal.accept()
                else if (event.key === Qt.Key_N)
                    removal.reject()
            }

            Label {
                Layout.preferredWidth: 340
                wrapMode: Text.Wrap
                font.bold: true
                text: win.selectedIndex >= 0 ? win.shown[win.selectedIndex].text : ""
            }
            Label {
                Layout.preferredWidth: 340
                wrapMode: Text.Wrap
                text: qsTr("Remove this reminder? Its notification is cancelled at ntfy.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8

                PlainButton {
                    text: qsTr("Keep")
                    onClicked: removal.reject()
                }
                AccentButton {
                    objectName: "removeButton"
                    text: qsTr("Remove")
                    onClicked: removal.accept()
                }
            }
        }
    }

    Dialog {
        id: settings
        objectName: "settings"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        // Which field the last save refused: "server", "topic" or "write".
        property string problem: ""

        function save() {
            problem = backend.saveSettings(serverField.text, topicField.text, tokenField.text, localBox.checked,
                                           fallbackServerField.text, fallbackTopicField.text)
            return problem === ""
        }

        onOpened: {
            problem = ""
            serverField.text = backend.server !== "" ? backend.server : "https://ntfy.sh"
            topicField.text = backend.topic
            tokenField.text = backend.token
            localBox.checked = backend.local
            fallbackServerField.text = backend.fallbackServer
            fallbackTopicField.text = backend.fallbackTopic
            if (backend.topic === "")
                topicField.forceActiveFocus()
            else
                serverField.forceActiveFocus()
        }
        onClosed: whatField.forceActiveFocus()

        // Taller than a short window, so it scrolls inside one.
        contentItem: Flickable {
            implicitWidth: settingsColumn.implicitWidth
            implicitHeight: Math.min(settingsColumn.implicitHeight, win.height - 96)
            contentHeight: settingsColumn.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: settingsColumn
            width: parent.width
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.preferredWidth: 380
                wrapMode: Text.Wrap
                text: qsTr("Nudge can notify you on this computer, on your phone through ntfy, or both.")
            }
            CheckBox {
                id: localBox
                objectName: "localBox"
                text: qsTr("Notify me on this computer")
            }
            Label {
                Layout.preferredWidth: 380
                wrapMode: Text.Wrap
                opacity: 0.6
                text: qsTr("For ntfy, give a topic and subscribe to it in the ntfy app. Leave the topic empty for no ntfy.")
            }
            TextField {
                id: serverField
                objectName: "serverField"
                Layout.fillWidth: true
                placeholderText: qsTr("Server")
                inputMethodHints: Qt.ImhUrlCharactersOnly
                Material.roundedScale: theme.radius
                onAccepted: if (settings.save()) settings.close()
            }
            TextField {
                id: topicField
                objectName: "topicField"
                Layout.fillWidth: true
                placeholderText: qsTr("Topic")
                Material.roundedScale: theme.radius
                onAccepted: if (settings.save()) settings.close()
            }
            TextField {
                id: tokenField
                objectName: "tokenField"
                Layout.fillWidth: true
                placeholderText: qsTr("Access token, if the server asks for one")
                echoMode: TextInput.Password
                Material.roundedScale: theme.radius
                onAccepted: if (settings.save()) settings.close()
            }
            TextField {
                id: fallbackServerField
                objectName: "fallbackServerField"
                Layout.fillWidth: true
                placeholderText: qsTr("Fallback server, for when the first is down")
                inputMethodHints: Qt.ImhUrlCharactersOnly
                Material.roundedScale: theme.radius
                onAccepted: if (settings.save()) settings.close()
            }
            TextField {
                id: fallbackTopicField
                objectName: "fallbackTopicField"
                Layout.fillWidth: true
                placeholderText: qsTr("Fallback topic")
                Material.roundedScale: theme.radius
                onAccepted: if (settings.save()) settings.close()
            }
            Label {
                objectName: "settingsMessage"
                Layout.preferredWidth: 380
                wrapMode: Text.Wrap
                visible: text !== ""
                color: settings.problem !== "" || backend.noticeKind === "testFailed" ? win.warning : theme.accent
                text: settings.problem === "server" || settings.problem === "fallbackServer" ? qsTr("The server is an address like https://ntfy.sh")
                    : settings.problem === "topic" || settings.problem === "fallbackTopic" ? qsTr("A topic is letters, digits, dashes and underscores, with no spaces")
                    : settings.problem === "write" ? qsTr("The settings couldn't be saved")
                    : backend.noticeKind === "testSent" || backend.noticeKind === "testFailed" ? win.noticeLabel() : ""
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                PlainButton {
                    objectName: "testButton"
                    text: qsTr("Send a test")
                    enabled: topicField.text.trim() !== ""
                    onClicked: if (settings.save()) backend.sendTest()
                }
                Item { Layout.fillWidth: true }
                PlainButton {
                    text: qsTr("Cancel")
                    onClicked: settings.close()
                }
                AccentButton {
                    objectName: "saveButton"
                    text: qsTr("Save")
                    onClicked: if (settings.save()) settings.close()
                }
            }
        }
        }
    }
}
