import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Studio.js" as Studio

Dialog {
    id: panel
    objectName: "portraitRetouchPanel"
    required property var document
    property int sidebarWidth: 0
    property point draggedPosition: Qt.point(-1, -1)
    readonly property var rows: visible ? document.portraitLayers : []
    title: qsTr("Retoucher un portrait")
    modal: false
    dim: false
    closePolicy: Popup.CloseOnEscape
    width: Math.min(390, parent.width)
    height: Math.min(implicitHeight, parent.height)
    x: Math.max(0, Math.min(parent.width - width, draggedPosition.x >= 0 ? draggedPosition.x : parent.width - sidebarWidth - width - 8))
    y: Math.max(0, Math.min(parent.height - height, draggedPosition.y >= 0 ? draggedPosition.y : 105))
    header: MovableDialogHeader { dialog: panel }
    contentItem: ScrollView {
        clip: true
        implicitHeight: settings.implicitHeight
        contentWidth: availableWidth
        ColumnLayout {
            id: settings
            width: parent.width
            spacing: 6
            Repeater {
                model: panel.rows.length
                delegate: ColumnLayout {
                    id: correction
                    required property int index
                    readonly property var row: panel.rows[index] || ({})
                    Layout.fillWidth: true
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        IconButton {
                            implicitWidth: 28
                            implicitHeight: 26
                            toolName: correction.row.visible ? "eye" : "eyeOff"
                            hint: correction.row.visible ? qsTr("Masquer la correction") : qsTr("Afficher la correction")
                            onClicked: panel.document.setLayerVisible(correction.row.layerIndex, !correction.row.visible)
                        }
                        Label { Layout.fillWidth: true; text: correction.row.name || ""; elide: Text.ElideRight; color: Studio.ink }
                        Label { text: Math.round(slider.value) + " %"; color: Studio.secondary }
                    }
                    DarkSlider {
                        id: slider
                        objectName: "portraitStrength_" + correction.index
                        Layout.fillWidth: true
                        Accessible.name: correction.row.name || ""
                        enabled: !!correction.row.visible && !correction.row.locked
                        from: 0
                        to: correction.row.maximum || 100
                        stepSize: 1
                        value: correction.row.strength || 0
                        onMoved: {
                            panel.document.previewPortraitStrength(correction.row.layerIndex, Math.round(value))
                            if (!pressed) panel.document.finishLayerPreview(panel.title)
                        }
                        onPressedChanged: if (!pressed) panel.document.finishLayerPreview(panel.title)
                    }
                }
            }
        }
    }
    footer: DialogButtonBox {
        Button {
            text: qsTr("Créer de nouveaux calques")
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                panel.close()
                panel.document.retouchPortrait()
            }
        }
        DialogActionButton {
            text: qsTr("Fermer")
            defaultButton: true
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            onClicked: panel.accept()
        }
    }
}
