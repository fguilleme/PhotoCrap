import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Studio.js" as Studio

ColumnLayout {
    id: control
    required property var host
    spacing: 12
    Label { text: qsTr("Assistants MCP"); color: Studio.ink; font.pixelSize: 20; font.bold: true }
    Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        text: qsTr("Permettez à Codex ou Claude de consulter vos documents, modifier les calques et réglages, retoucher un portrait et annuler les retouches. L’enregistrement et l’export restent à votre demande.")
        color: Studio.secondary
    }
    CheckBox {
        objectName: "mcpEnabledCheck"
        text: qsTr("Autoriser le pilotage local via MCP")
        checked: control.host.enabled
        onToggled: control.host.enabled = checked
    }
    Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        text: control.host.enabled
            ? qsTr("MCP est actif pour cette instance de PhotoCrap, uniquement dans votre session sur cet ordinateur.")
            : qsTr("Le pilotage par un assistant est désactivé.")
        color: Studio.secondary
    }
    Label {
        Layout.fillWidth: true
        visible: control.host.errorString.length > 0
        text: control.host.errorString
        color: "#f07878"
        wrapMode: Text.WordWrap
    }
    Rectangle { Layout.fillWidth: true; height: 1; color: Studio.line }
    Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        text: qsTr("Installez PhotoCrap à son emplacement définitif, puis copiez la configuration pour votre assistant. Gardez PhotoCrap ouvert et fermez ses dialogues pendant le pilotage.")
        color: Studio.secondary
    }
    RowLayout {
        Button {
            objectName: "copyCodexMcpButton"
            text: Qt.platform.os === "windows" ? qsTr("Copier pour Codex (PowerShell)") : qsTr("Copier pour Codex")
            onClicked: { control.host.copyConfiguration("codex"); copied.visible = true; copiedTimer.restart() }
        }
        Button {
            objectName: "copyClaudeMcpButton"
            text: qsTr("Copier pour Claude")
            onClicked: { control.host.copyConfiguration("claude"); copied.visible = true; copiedTimer.restart() }
        }
    }
    Label { id: copied; visible: false; text: qsTr("Configuration copiée"); color: Studio.accent }
    Timer { id: copiedTimer; interval: 3000; onTriggered: copied.visible = false }
    Item { Layout.fillHeight: true }
}
