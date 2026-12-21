/* Screen+ on Plasma. The service writes this plugin's config (src/linux/desktop_kde.c) and everything below
 * follows it. Each view is its own file behind a Loader, so a missing Qt module (QtWebEngine, say) costs
 * that kind of wallpaper, not the plugin. */
import QtQuick
import QtQuick.Window
import org.kde.plasma.plasmoid

WallpaperItem {
    id: root

    readonly property string kind: configuration.Kind
    readonly property string src: configuration.Source
    property bool fullscreenHere: watch.item ? watch.item.fullscreen : false
    property bool coveredHere: watch.item ? watch.item.covered : false
    property bool appHere: watch.item ? watch.item.ruleApp : false
    readonly property bool held: configuration.Paused || (configuration.PauseOnFullscreen && fullscreenHere)
                                 || (configuration.PauseWhenCovered && coveredHere) || appHere
    /* Customise layout: the picture's rect in the display's (or the span box's) fractions; LayoutCover the rect that
     * covers the box (the blur border's picture). Both empty when the service doesn't know the picture's size: then
     * the cover comes from the size the view reports. */
    readonly property var lay: configuration.Layout ? configuration.Layout.split(",").map(Number) : null
    readonly property var layCover: configuration.LayoutCover ? configuration.LayoutCover.split(",").map(Number) : null
    readonly property real boxX: configuration.SpanW > 0 ? -configuration.SpanX : 0
    readonly property real boxY: configuration.SpanW > 0 ? -configuration.SpanY : 0
    readonly property real boxW: configuration.SpanW > 0 ? configuration.SpanW : width
    readonly property real boxH: configuration.SpanW > 0 ? configuration.SpanH : height
    readonly property real dpr: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    readonly property bool media: shownKind === "video" || shownKind === "image"
    readonly property int nativeW: media && view.item && view.item.nativeW > 0 ? view.item.nativeW : 0
    readonly property int nativeH: media && view.item && view.item.nativeH > 0 ? view.item.nativeH : 0
    function coverOf(w, h) {
        if (!(w > 0 && h > 0 && boxW > 0 && boxH > 0)) return null
        const s = Math.max(boxW / w, boxH / h), rw = w * s / boxW, rh = h * s / boxH
        return [(1 - rw) / 2, (1 - rh) / 2, rw, rh]
    }
    readonly property var cover: layCover ? layCover : coverOf(nativeW, nativeH)
    readonly property var rect: lay ? lay : shownKind === "html" ? [0, 0, 1, 1] : cover     /* a page fills its box */
    readonly property bool uncovered: rect !== null && (rect[0] > 0.001 || rect[1] > 0.001 || rect[0] + rect[2] < 0.999
                                                        || rect[1] + rect[3] < 0.999)
    readonly property int fill: configuration.LayoutFill        /* LFILL_*: 0 black, 1 blur, 2 mirror, 3 edges, 4 colour */

    /* The look (video.hlsl's apply_grade), a recording's value while one plays. */
    readonly property real bri: lookValue("brightness", configuration.Brightness)
    readonly property real con: lookValue("contrast", configuration.Contrast)
    readonly property real sat: lookValue("saturation", configuration.Saturation)
    readonly property real hue: lookValue("hue", configuration.Hue)
    readonly property real gam: lookValue("gamma", configuration.Gamma)
    readonly property int tint: lookValue("tint", parseInt(String(configuration.Tint).replace("#", ""), 16) || 0)
    readonly property real tintLift: lookValue("tintLift", configuration.TintLift)
    readonly property real tintBright: lookValue("tintBrightness", configuration.TintBrightness)
    readonly property bool graded: bri !== 0 || con !== 0 || sat !== 0 || hue !== 0 || gam !== 0 || tintLift > 0

    /* Upscaling (video.hlsl's draw_output): bicubic only while the picture shows larger than it is; Sharp always
     * sharpens, a source texel apart when enlarged, else a display pixel apart. */
    readonly property int upscale: media && nativeW > 0 ? configuration.Upscale : 0
    readonly property bool enlarged: rect !== null && nativeW > 0
                                     && (rect[2] * boxW * dpr > nativeW * 1.02 || rect[3] * boxH * dpr > nativeH * 1.02)
    readonly property int upMode: upscale === 2 ? (enlarged ? 2 : 3) : upscale === 1 && enlarged ? 1 : 0

    /* The shader pass is only for what plain drawing can't do; black and colour borders are the backdrop. */
    readonly property bool shaded: rect !== null && view.status === Loader.Ready
                                   && (graded || upMode > 0 || (uncovered && fill >= 1 && fill <= 3))

    /* A Customise recording's value while one plays, else the stored one. */
    function lookValue(key, stored) {
        const v = recording.look[key]
        return v === undefined ? stored : v
    }

    Recording {
        id: recording
        source: root.configuration.Recording
        running: !root.held
        onPropsScript: js => { if (root.shownKind === "html" && view.item && view.item.run) view.item.run(js) }
    }

    /* What the view shows. Every switch gets a new view: Source and Kind change one after the other, and a GIF put
     * into a view that was showing an image never starts. The timer lets both land first. */
    property string shownKind
    property string shownSrc

    function show() {
        view.source = ""
        shownKind = kind
        shownSrc = src
        view.source = kind === "video" ? "VideoView.qml"
                    : kind === "image" ? "ImageView.qml"
                    : kind === "html" ? "WebView.qml" : ""
    }
    onKindChanged: settle.restart()
    onSrcChanged: settle.restart()
    Component.onCompleted: show()

    Timer {
        id: settle
        interval: 0
        onTriggered: root.show()
    }

    Rectangle {
        anchors.fill: parent
        color: root.fill === 4 ? root.configuration.LayoutColor : "black"
    }

    Item {
        anchors.fill: parent
        clip: true

        Loader {
            id: view
            /* the picture's rect (span: this display's part of the whole); in the shader pass a picture is laid out
             * at its own size, so the pass samples every pixel it has */
            readonly property bool own: root.shaded && root.media
            x: root.boxX + (root.rect ? root.rect[0] * root.boxW : 0)
            y: root.boxY + (root.rect ? root.rect[1] * root.boxH : 0)
            width: own ? root.nativeW / root.dpr : root.rect ? root.rect[2] * root.boxW : root.boxW
            height: own ? root.nativeH / root.dpr : root.rect ? root.rect[3] * root.boxH : root.boxH
            onLoaded: {
                if (root.shownKind === "html") {    /* the shim first: it has to be in place when the page loads */
                    item.shim = Qt.binding(() => root.configuration.ShimUrl)
                    item.script = Qt.binding(() => root.configuration.Script)
                }
                if (item.stretch !== undefined) item.stretch = Qt.binding(() => root.rect !== null)
                item.paused = Qt.binding(() => root.held)
                item.muted = Qt.binding(() => root.configuration.Muted)
                if (item.volume !== undefined) item.volume = Qt.binding(() => root.configuration.Volume / 100)
                item.source = root.shownSrc      /* not a binding: the old view lingers a moment after a switch */
                recording.reset()
            }
        }

        ShaderEffectSource {
            id: picture
            visible: false
            sourceItem: root.shaded ? view : null
            hideSource: root.shaded
            live: true
            mipmap: root.fill === 1 && root.uncovered
            textureSize: Qt.size(Math.max(1, Math.round(view.width * root.dpr)), Math.max(1, Math.round(view.height * root.dpr)))
        }

        ShaderEffect {
            visible: root.shaded
            x: root.boxX
            y: root.boxY
            width: root.boxW
            height: root.boxH
            readonly property var r: root.rect ? root.rect : [0, 0, 1, 1]
            readonly property var c: root.cover ? root.cover : r
            readonly property real texW: picture.textureSize.width
            readonly property real texH: picture.textureSize.height
            property var source: picture
            property vector4d lay: Qt.vector4d(r[0], r[1], r[2], r[3])
            property vector4d cover: Qt.vector4d(c[0], c[1], c[2], c[3])
            property vector2d texel: Qt.vector2d(1 / texW, 1 / texH)
            property vector4d up: Qt.vector4d(root.upMode, 1,
                                              root.enlarged ? 1 / texW : 1 / Math.max(1, r[2] * root.boxW * root.dpr),
                                              root.enlarged ? 1 / texH : 1 / Math.max(1, r[3] * root.boxH * root.dpr))
            /* blur: a mip about 1/32 of the cover's size on the display, as Windows' 1/8 then 1/32 chain */
            property vector4d fill: Qt.vector4d(root.uncovered && root.fill >= 1 && root.fill <= 3 ? root.fill : 0,
                                                Math.max(0, Math.log2(texW * 32 / Math.max(1, c[2] * root.boxW * root.dpr))), 0, 0)
            property color fillColor: root.fill === 4 ? root.configuration.LayoutColor : "black"
            property vector4d grade: Qt.vector4d(root.bri / 200, 1 + root.con / 100,
                                                 root.gam >= 0 ? 1 / (1 + root.gam / 100) : 1 - root.gam / 100, 1 + root.sat / 100)
            property vector4d hueTint: Qt.vector4d(root.hue * Math.PI / 180, root.tintLift / 100, 0, 0)
            property vector4d tint: Qt.vector4d(((root.tint >> 16) & 255) / 255 * root.tintBright / 100,
                                                ((root.tint >> 8) & 255) / 255 * root.tintBright / 100,
                                                (root.tint & 255) / 255 * root.tintBright / 100, 0)
            fragmentShader: Qt.resolvedUrl("picture.frag.qsb")
        }
    }

    Loader {
        id: watch
        source: "FullscreenWatch.qml"
        onLoaded: item.rules = Qt.binding(() => root.configuration.PauseApps)
    }

    Loader {
        active: root.shownKind === "html" && root.configuration.Mouse && !root.held && view.status === Loader.Ready
        source: "PointerWatch.qml"
        onLoaded: item.target = Qt.binding(() => view.item)
    }
}
