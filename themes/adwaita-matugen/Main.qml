// Adwaita (Matugen) SDDM theme - refined Adwaita with subtle glass.
// Palette comes from theme.conf (written by Matugen); every key has an
// Adwaita-dark fallback so the theme also works unconfigured.
import QtQuick 2.4
import SddmComponents 2.0

Rectangle {
    id: root
    width: 1280
    height: 800
    color: "#1e1e1e"

    TextConstants { id: textConstants }

    // ---- palette (theme.conf, with fallbacks when a key is missing) ----
    function cfg(key, fallback) {
        var v = config[key]
        return (v === undefined || v === null || v === "") ? fallback : v
    }
    readonly property color cSurface:   cfg("surface", "#242424")
    readonly property color cOnSurface: cfg("onSurface", "#ffffff")
    readonly property color cVariant:   cfg("onSurfaceVariant", "#c0bfbc")
    readonly property color cPrimary:   cfg("primary", "#78aeed")
    readonly property color cOnPrimary: cfg("onPrimary", "#1d1d20")
    readonly property color cError:     cfg("error", "#ff7b63")
    readonly property color cContainer: cfg("surfaceContainer", cfg("surface", "#242424"))
    readonly property color cOutline:   cfg("outline", "#5e5c64")
    readonly property color cScrim:     cfg("scrim", "#000000")
    readonly property string fontName:  cfg("fontFamily", "Cantarell")
    readonly property bool dateAccent:  String(cfg("dateAccent", "false")) === "true"
    readonly property bool showPower:   String(cfg("showPower", "false")) === "true"
    readonly property bool clock24:     String(cfg("clock24", "true")) !== "false"

    // ---- responsive metrics (logical px; Qt handles HiDPI scaling) ----
    readonly property real margin:    Math.max(16, Math.min(40, root.height * 0.035))
    readonly property real clockSize: Math.max(48, Math.min(132, root.height * 0.13))
    readonly property real dateSize:  Math.max(16, Math.min(28, root.height * 0.028))
    readonly property real panelWidth: Math.max(300, Math.min(420, root.width * 0.36))

    property int sessionIndex: session.index
    property bool busy: false

    // ---- login result handling ----
    Connections {
        target: sddm
        function onLoginSucceeded() { root.busy = false }
        function onLoginFailed() {
            root.busy = false
            msgText.isError = true
            msgText.text = textConstants.loginFailed
            password.text = ""
            password.forceActiveFocus()
        }
        function onInformationMessage(msg) {
            msgText.isError = false
            msgText.text = msg
        }
    }

    function doLogin() {
        if (users.currentItem === null || root.busy) return
        root.busy = true
        msgText.text = ""
        sddm.login(users.currentItem.userName, password.text, root.sessionIndex)
    }

    // ---- wallpaper: local override or gradient fallback ----
    // `background` may be an absolute path or a path relative to the theme.
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.lighter(root.cSurface, 1.45) }
            GradientStop { position: 0.55; color: root.cSurface }
            GradientStop { position: 1.0; color: Qt.darker(root.cSurface, 1.75) }
        }
    }
    Background {
        id: wallpaper
        anchors.fill: parent
        fillMode: Image.PreserveAspectCrop
        source: {
            var b = root.cfg("background", "")
            if (b === "") return ""
            return b.indexOf("/") === 0 ? "file://" + b : Qt.resolvedUrl(b)
        }
        visible: status === Image.Ready
        MouseArea { anchors.fill: parent; onClicked: password.forceActiveFocus() }
    }

    // ---- cinematic scrim + vignette (no extra modules) ----
    Rectangle { anchors.fill: parent; color: root.cScrim; opacity: 0.22 }
    Rectangle {
        anchors.top: parent.top; anchors.left: parent.left; anchors.right: parent.right
        height: parent.height * 0.42
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.rgba(root.cScrim.r, root.cScrim.g, root.cScrim.b, 0.55) }
            GradientStop { position: 1.0; color: Qt.rgba(root.cScrim.r, root.cScrim.g, root.cScrim.b, 0.0) }
        }
    }
    Rectangle {
        anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.right: parent.right
        height: parent.height * 0.32
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.rgba(root.cScrim.r, root.cScrim.g, root.cScrim.b, 0.0) }
            GradientStop { position: 1.0; color: Qt.rgba(root.cScrim.r, root.cScrim.g, root.cScrim.b, 0.45) }
        }
    }
    // soft edge vignette: stacked rounded borders give a stepped falloff
    // (three low-alpha rings instead of one visible hard edge)
    Repeater {
        model: [ {w: 0.36, a: 0.045}, {w: 0.27, a: 0.045}, {w: 0.18, a: 0.045} ]
        delegate: Rectangle {
            anchors.fill: parent
            radius: height
            color: "transparent"
            border.width: height * modelData.w
            border.color: Qt.rgba(root.cScrim.r, root.cScrim.g, root.cScrim.b, modelData.a)
        }
    }

    // ---- clock (top, elegant) ----
    Item {
        id: clockBlock
        anchors.top: parent.top
        anchors.topMargin: Math.max(margin, parent.height * 0.085)
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.max(timeText.width, dateText.width)
        height: timeText.height + dateText.height + 6

        property date now: new Date()
        Timer { interval: 1000; running: true; repeat: true; onTriggered: clockBlock.now = new Date() }

        // soft shadow as stacked copies (no extra modules)
        Repeater {
            model: [ {dy: 3, o: 0.30}, {dy: 6, o: 0.15}, {dy: 10, o: 0.08} ]
            delegate: Text {
                anchors.horizontalCenter: timeText.horizontalCenter
                y: timeText.y + modelData.dy
                text: timeText.text
                color: "black"; opacity: modelData.o
                font: timeText.font
            }
        }
        Text {
            id: timeText
            anchors.horizontalCenter: parent.horizontalCenter
            text: Qt.formatTime(clockBlock.now, root.clock24 ? "HH:mm" : "h:mm AP")
            color: root.cOnSurface
            font.family: root.fontName
            font.pixelSize: root.clockSize
            font.weight: Font.Light
        }
        Text {
            anchors.horizontalCenter: dateText.horizontalCenter
            y: dateText.y + 2
            text: dateText.text; color: "black"; opacity: 0.35; font: dateText.font
        }
        Text {
            id: dateText
            anchors.top: timeText.bottom
            anchors.topMargin: 6
            anchors.horizontalCenter: parent.horizontalCenter
            text: Qt.formatDate(clockBlock.now, "dddd, d MMMM")
            color: root.dateAccent ? root.cPrimary : root.cVariant
            font.family: root.fontName
            font.pixelSize: root.dateSize
            font.weight: Font.Medium
        }
    }

    // ---- login panel (centred glass card) ----
    Repeater {
        model: 4
        delegate: Rectangle {
            anchors.centerIn: panel
            anchors.verticalCenterOffset: 10
            width: panel.width + (index + 1) * 14
            height: panel.height + (index + 1) * 14
            radius: panel.radius + (index + 1) * 7
            color: "black"; opacity: 0.055
        }
    }
    Rectangle {
        id: panel
        width: root.panelWidth
        height: panelCol.height + 64
        anchors.centerIn: parent
        anchors.verticalCenterOffset: clockBlock.height / 3
        radius: 26
        color: Qt.rgba(root.cContainer.r, root.cContainer.g, root.cContainer.b, 0.86)
        border.width: 1
        border.color: Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.30)

        // glass highlight along the top edge
        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(1, 1, 1, 0.09) }
                GradientStop { position: 0.40; color: Qt.rgba(1, 1, 1, 0.0) }
            }
        }

        Column {
            id: panelCol
            width: parent.width - 64
            anchors.centerIn: parent
            spacing: 16

            // user selector
            ListView {
                id: users
                width: parent.width
                height: count > 0 ? avatarSize + 74 : 0
                visible: count > 0
                orientation: ListView.Horizontal
                snapMode: ListView.SnapOneItem
                highlightRangeMode: ListView.StrictlyEnforceRange
                preferredHighlightBegin: 0
                preferredHighlightEnd: width
                highlightMoveDuration: 200
                clip: true
                model: userModel
                currentIndex: userModel.lastIndex
                interactive: count > 1

                readonly property real avatarSize: Math.min(96, root.panelWidth * 0.26)

                delegate: Item {
                    width: users.width
                    height: users.height
                    property string userName: model.name

                    Rectangle {
                        id: avatar
                        width: users.avatarSize; height: users.avatarSize
                        radius: width / 2
                        anchors.top: parent.top
                        anchors.horizontalCenter: parent.horizontalCenter
                        color: Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.22)
                        Text {
                            anchors.centerIn: parent
                            z: 2
                            visible: !faceCanvas.ready
                            text: ((model.realName || model.name) + "?").charAt(0).toUpperCase()
                            color: root.cPrimary
                            font.family: root.fontName
                            font.pixelSize: users.avatarSize * 0.42
                        }
                        Canvas {
                            id: faceCanvas
                            anchors.fill: parent
                            property url src: model.icon ? model.icon : ""
                            property bool ready: false
                            onSrcChanged: if (src != "") loadImage(src)
                            Component.onCompleted: if (src != "") loadImage(src)
                            onImageLoaded: { ready = true; requestPaint() }
                            onPaint: {
                                var ctx = getContext("2d")
                                ctx.reset()
                                if (!ready || !isImageLoaded(src)) return
                                ctx.save()
                                ctx.beginPath()
                                ctx.arc(width / 2, height / 2, width / 2, 0, Math.PI * 2)
                                ctx.clip()
                                ctx.drawImage(src, 0, 0, width, height)
                                ctx.restore()
                            }
                        }
                        Rectangle {
                            anchors.fill: parent
                            radius: width / 2
                            color: "transparent"
                            border.width: 2
                            border.color: Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.85)
                        }
                    }
                    Text {
                        anchors.top: avatar.bottom
                        anchors.topMargin: 14
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: model.realName ? model.realName : model.name
                        color: root.cOnSurface
                        font.family: root.fontName
                        font.pixelSize: 20
                        font.weight: Font.Medium
                    }
                }
                onCurrentIndexChanged: { password.text = ""; msgText.text = "" }
            }

            // password
            PasswordBox {
                id: password
                width: parent.width
                height: 46
                radius: 12
                color: Qt.rgba(root.cOnSurface.r, root.cOnSurface.g, root.cOnSurface.b, 0.08)
                borderColor: Qt.rgba(root.cOutline.r, root.cOutline.g, root.cOutline.b, 0.7)
                focusColor: root.cPrimary
                hoverColor: Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.65)
                textColor: root.cOnSurface
                font.family: root.fontName
                font.pixelSize: 16
                focus: true
                tooltipEnabled: false
                KeyNavigation.tab: loginButton
                KeyNavigation.backtab: session
                // single solid focus border
                Rectangle {
                    anchors.fill: parent; radius: 12
                    color: "transparent"; border.width: 2
                    border.color: root.cPrimary
                    visible: password.activeFocus
                }
                Keys.onPressed: {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        root.doLogin(); event.accepted = true
                    }
                }
            }

            // message
            Text {
                id: msgText
                property bool isError: false
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                visible: text !== ""
                color: isError ? root.cError : root.cVariant
                font.family: root.fontName
                font.pixelSize: 14
            }

            // primary action
            Rectangle {
                id: loginButton
                width: parent.width
                height: 46
                radius: 12
                activeFocusOnTab: true
                color: lma.pressed ? Qt.darker(root.cPrimary, 1.15)
                       : ((lma.containsMouse || loginButton.activeFocus) ? Qt.lighter(root.cPrimary, 1.12) : root.cPrimary)
                signal clicked()
                onClicked: root.doLogin()
                Text {
                    anchors.centerIn: parent
                    text: root.busy ? "\u2026" : textConstants.login
                    color: root.cOnPrimary
                    font.family: root.fontName
                    font.pixelSize: 16
                    font.weight: Font.Medium
                }
                Rectangle {
                    anchors.fill: parent; anchors.margins: -4; radius: 16
                    color: "transparent"; border.width: 3
                    border.color: Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.45)
                    visible: loginButton.activeFocus
                }
                Keys.onPressed: {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                        loginButton.clicked(); event.accepted = true
                    }
                }
                MouseArea {
                    id: lma
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: { loginButton.forceActiveFocus(); loginButton.clicked() }
                }
                KeyNavigation.tab: session
                KeyNavigation.backtab: password
            }
        }
    }

    // ---- bottom bar: session, layout, power ----
    Row {
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: root.margin
        spacing: 12

        // session picker (opens upward so the list never leaves the screen)
        Item {
            id: session
            width: 210; height: 38
            property int index: sessionModel.lastIndex >= 0 ? sessionModel.lastIndex : 0
            property bool open: false
            KeyNavigation.tab: layoutBox.visible ? layoutBox : password
            KeyNavigation.backtab: loginButton
            onActiveFocusChanged: if (!activeFocus) open = false
            Keys.onPressed: {
                if (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    open = !open; event.accepted = true
                } else if (event.key === Qt.Key_Escape) {
                    open = false; event.accepted = true
                } else if (event.key === Qt.Key_Up && index > 0) {
                    index--; event.accepted = true
                } else if (event.key === Qt.Key_Down && index < sessionList.count - 1) {
                    index++; event.accepted = true
                }
            }

            Rectangle {
                id: sessionBtn
                anchors.fill: parent
                radius: 10
                color: Qt.rgba(root.cContainer.r, root.cContainer.g, root.cContainer.b, 0.88)
                border.width: 1
                border.color: session.activeFocus ? root.cPrimary
                              : Qt.rgba(root.cOutline.r, root.cOutline.g, root.cOutline.b, 0.7)
                Text {
                    anchors.left: parent.left; anchors.right: arrowTxt.left
                    anchors.leftMargin: 12; anchors.verticalCenter: parent.verticalCenter
                    elide: Text.ElideRight
                    text: sessionList.currentItem ? sessionList.currentItem.sname : ""
                    color: root.cOnSurface
                    font.family: root.fontName; font.pixelSize: 14
                }
                Text {
                    id: arrowTxt
                    anchors.right: parent.right; anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: session.open ? "\u25BE" : "\u25B4"
                    color: root.cVariant; font.pixelSize: 14
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: { session.forceActiveFocus(); session.open = !session.open }
                }
            }

            Rectangle {
                visible: session.open
                z: 10
                anchors.bottom: sessionBtn.top
                anchors.bottomMargin: 6
                width: parent.width
                height: sessionList.contentHeight + 8
                radius: 10
                color: root.cContainer
                border.width: 1
                border.color: Qt.rgba(root.cOutline.r, root.cOutline.g, root.cOutline.b, 0.7)
                ListView {
                    id: sessionList
                    anchors.fill: parent
                    anchors.margins: 4
                    interactive: false
                    model: sessionModel
                    currentIndex: session.index
                    delegate: Rectangle {
                        width: sessionList.width
                        height: 32
                        radius: 7
                        property string sname: model.name
                        color: index === session.index
                               ? Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.30)
                               : (hov.containsMouse ? Qt.rgba(1, 1, 1, 0.08) : "transparent")
                        Text {
                            anchors.left: parent.left; anchors.leftMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: model.name
                            color: root.cOnSurface
                            font.family: root.fontName; font.pixelSize: 14
                        }
                        MouseArea {
                            id: hov
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: { session.index = index; session.open = false }
                        }
                    }
                }
            }
        }
        LayoutBox {
            id: layoutBox
            visible: keyboard.layouts.length > 1
            width: 90; height: 38
            color: Qt.rgba(root.cSurface.r, root.cSurface.g, root.cSurface.b, 0.78)
            menuColor: root.cSurface
            borderColor: Qt.rgba(root.cOutline.r, root.cOutline.g, root.cOutline.b, 0.7)
            focusColor: root.cPrimary
            hoverColor: root.cVariant
            textColor: root.cOnSurface
            arrowColor: Qt.rgba(1, 1, 1, 0.0)
            font.family: root.fontName
            font.pixelSize: 14
            KeyNavigation.tab: password
            KeyNavigation.backtab: session
        }
    }

    // ---- power controls (minimal, bottom-right) ----
    Row {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: root.margin
        spacing: 10

        Repeater {
            model: [
                { label: textConstants.suspend,  ok: sddm.canSuspend,  act: "suspend" },
                { label: textConstants.reboot,   ok: sddm.canReboot,   act: "reboot" },
                { label: textConstants.shutdown, ok: sddm.canPowerOff, act: "poweroff" }
            ]
            delegate: Rectangle {
                id: pbtn
                visible: modelData.ok || root.showPower
                width: plabel.implicitWidth + 32
                height: 38
                radius: 19
                activeFocusOnTab: true
                color: pma.pressed ? Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.50)
                       : (pma.containsMouse || pbtn.activeFocus
                          ? Qt.rgba(root.cPrimary.r, root.cPrimary.g, root.cPrimary.b, 0.28)
                          : Qt.rgba(root.cContainer.r, root.cContainer.g, root.cContainer.b, 0.88))
                border.width: 1
                border.color: pbtn.activeFocus ? root.cPrimary
                              : Qt.rgba(root.cOutline.r, root.cOutline.g, root.cOutline.b, 0.7)
                function run() {
                    if (modelData.act === "suspend") sddm.suspend()
                    else if (modelData.act === "reboot") sddm.reboot()
                    else sddm.powerOff()
                }
                Text {
                    id: plabel
                    anchors.centerIn: parent
                    text: modelData.label
                    color: root.cOnSurface
                    font.family: root.fontName; font.pixelSize: 14
                }
                Keys.onPressed: {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                        pbtn.run(); event.accepted = true
                    }
                }
                MouseArea {
                    id: pma
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: { pbtn.forceActiveFocus(); pbtn.run() }
                }
            }
        }
    }

    Component.onCompleted: password.forceActiveFocus()
}
