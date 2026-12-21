import QtQuick

AnimatedImage {
    property bool muted
    property bool stretch       /* a Customise layout: the item is the picture's rect */
    readonly property int nativeW: implicitWidth      /* the picture's size, for the layout and upscaling */
    readonly property int nativeH: implicitHeight
    fillMode: stretch ? Image.Stretch : Image.PreserveAspectCrop
    asynchronous: true
    cache: false
}
