import QtQuick
import QtQuick.Controls
import "Studio.js" as Studio

Label {
    required property var dialog
    property string handleName: ""
    text: dialog.title
    padding: 12
    color: Studio.ink
    font.bold: true
    elide: Text.ElideRight
    MouseArea {
        objectName: handleName
        anchors.fill: parent
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        property point grabOffset
        onPressed: function(mouse) {
            const p = mapToItem(dialog.parent, mouse.x, mouse.y)
            grabOffset = Qt.point(p.x - dialog.x, p.y - dialog.y)
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            const p = mapToItem(dialog.parent, mouse.x, mouse.y)
            dialog.draggedPosition = Qt.point(
                Math.max(0, Math.min(dialog.parent.width - dialog.width, p.x - grabOffset.x)),
                Math.max(0, Math.min(dialog.parent.height - dialog.height, p.y - grabOffset.y)))
        }
    }
}
