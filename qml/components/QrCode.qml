import QtQuick
import "qrcodegen.js" as Qr

// a qr code of `text`: dark on white, with room around it for a camera
Rectangle {
    id: root

    property string text
    readonly property var modules: text.length > 0 ? Qr.matrix(text) : []

    implicitWidth: 200
    implicitHeight: 200
    radius: 12
    color: "white"
    Accessible.role: Accessible.Graphic
    Accessible.name: qsTr("QR code")

    Canvas {
        id: canvas
        anchors.fill: parent
        anchors.margins: 16
        onWidthChanged: requestPaint()
        onPaint: {
            const context = getContext("2d")
            context.reset()
            const count = root.modules.length
            if (count === 0)
                return
            // whole pixels a module, so no seams between them
            const side = Math.min(width, height)
            const cell = Math.floor(side / count)
            const offset = Math.floor((side - cell * count) / 2)
            context.fillStyle = "black"
            for (let y = 0; y < count; ++y) {
                for (let x = 0; x < count; ++x) {
                    if (root.modules[y][x])
                        context.fillRect(offset + x * cell, offset + y * cell, cell, cell)
                }
            }
        }
    }
    onModulesChanged: canvas.requestPaint()
}
