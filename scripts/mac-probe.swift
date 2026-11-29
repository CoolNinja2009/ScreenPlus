// mac-probe: the eyes and ears of scripts/mac-autotest.sh, so the macOS test runs without a tester.
// It finds the engine's desktop window, captures it (even under other windows), measures a capture (brightness,
// how much of it is lit, how much changed since another capture), measures the engine's own sound, and moves the
// pointer. Captures and sound need Screen Recording permission for the app running it (Terminal); moving the pointer
// needs Accessibility. `access` says which are granted, so the test can skip what it can't see instead of failing.
// Built by build-mac.sh (swiftc, macOS 12 deployment target; capture needs 14+, sound 13+).
//
//   mac-probe access                      screen=yes|no accessibility=yes|no
//   mac-probe request                     ask macOS for both (the tester allows them in System Settings)
//   mac-probe windows <pid>               the pid's on-screen windows: id layer x y w h, the desktop's first
//   mac-probe grab <window id> <out.png>  capture one window
//   mac-probe stats <a.png> [<b.png>]     luma=<0-255> lit=<0-1> [changed=<0-1>]
//   mac-probe audio <pid> <seconds>       peak=<dBFS> rms=<dBFS> buffers=<n>: that process's sound only
//   mac-probe free                        x y: a spot of bare desktop (no window over it, 120 pt to its right too)
//   mac-probe move <x> <y> [<x2> <y2>]    move the pointer (global points), in steps, as a person would
import AppKit
import CoreGraphics
import Foundation
import ImageIO
import ScreenCaptureKit

func fail(_ msg: String, _ code: Int32 = 1) -> Never {
    FileHandle.standardError.write((msg + "\n").data(using: .utf8)!)
    exit(code)
}

// ------------------------------------------------------------------ windows
// The pid's on-screen windows, front to back (CGWindowList's order), desktop-level ones first. The engine makes a new
// window when the wallpaper changes, so look it up again after every change.
func windows(pid: pid_t) -> [(id: CGWindowID, layer: Int, rect: CGRect)] {
    let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]] ?? []
    var out: [(id: CGWindowID, layer: Int, rect: CGRect)] = []
    for w in list where (w[kCGWindowOwnerPID as String] as? pid_t) == pid {
        guard let id = w[kCGWindowNumber as String] as? CGWindowID,
              let layer = w[kCGWindowLayer as String] as? Int,
              let b = w[kCGWindowBounds as String] as? NSDictionary,
              let r = CGRect(dictionaryRepresentation: b) else { continue }
        out.append((id, layer, r))
    }
    return out.filter { $0.layer < 0 } + out.filter { $0.layer >= 0 }
}

// A point on the main display with no window over it or over the 120 pt to its right: the engine only follows the
// pointer over bare desktop. Searched on a grid from the middle out.
func freePoint() -> CGPoint? {
    let main = CGDisplayBounds(CGMainDisplayID())
    let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID)
        as? [[String: Any]] ?? []
    let covers: [CGRect] = list.compactMap { w in
        guard (w[kCGWindowLayer as String] as? Int ?? 0) >= 0, (w[kCGWindowAlpha as String] as? Double ?? 1) > 0,
              let b = w[kCGWindowBounds as String] as? NSDictionary else { return nil }
        return CGRect(dictionaryRepresentation: b)
    }
    var spots: [CGPoint] = []
    for gx in 1..<16 { for gy in 1..<10 {
        spots.append(CGPoint(x: main.minX + main.width * CGFloat(gx) / 16, y: main.minY + main.height * CGFloat(gy) / 10))
    } }
    let mid = CGPoint(x: main.midX, y: main.midY)
    spots.sort { hypot($0.x - mid.x, $0.y - mid.y) < hypot($1.x - mid.x, $1.y - mid.y) }
    return spots.first { p in
        let path = CGRect(x: p.x - 10, y: p.y - 10, width: 140, height: 20)
        return main.contains(path) && !covers.contains { $0.intersects(path) }
    }
}

// ------------------------------------------------------------------ images
func load(_ path: String) -> CGImage {
    guard let src = CGImageSourceCreateWithURL(URL(fileURLWithPath: path) as CFURL, nil),
          let img = CGImageSourceCreateImageAtIndex(src, 0, nil) else { fail("can't read \(path)") }
    return img
}

// Luma of the image scaled to a fixed size: enough to see a counter tick, cheap to compare
let SW = 320, SH = 200
func luma(_ img: CGImage) -> [UInt8] {
    var px = [UInt8](repeating: 0, count: SW * SH * 4)
    let ctx = CGContext(data: &px, width: SW, height: SH, bitsPerComponent: 8, bytesPerRow: SW * 4,
                        space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
    ctx.interpolationQuality = .medium
    ctx.draw(img, in: CGRect(x: 0, y: 0, width: SW, height: SH))
    var y = [UInt8](repeating: 0, count: SW * SH)
    for i in 0..<(SW * SH) {
        let r = Int(px[i * 4]), g = Int(px[i * 4 + 1]), b = Int(px[i * 4 + 2])
        y[i] = UInt8((r * 54 + g * 183 + b * 19) >> 8)
    }
    return y
}

func savePNG(_ img: CGImage, _ path: String) {
    guard let dst = CGImageDestinationCreateWithURL(URL(fileURLWithPath: path) as CFURL, "public.png" as CFString, 1, nil)
    else { fail("can't write \(path)") }
    CGImageDestinationAddImage(dst, img, nil)
    if !CGImageDestinationFinalize(dst) { fail("can't write \(path)") }
}

// ------------------------------------------------------------------ capture and sound (ScreenCaptureKit)
@available(macOS 14.0, *)
func grab(window id: CGWindowID, to path: String) async {
    do {
        let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
        guard let w = content.windows.first(where: { $0.windowID == id }) else { fail("no window \(id)") }
        let cfg = SCStreamConfiguration()
        let scale = NSScreen.screens.map { $0.backingScaleFactor }.max() ?? 2
        cfg.width = Int(w.frame.width * scale)
        cfg.height = Int(w.frame.height * scale)
        cfg.showsCursor = false
        let img = try await SCScreenshotManager.captureImage(contentFilter: SCContentFilter(desktopIndependentWindow: w),
                                                             configuration: cfg)
        savePNG(img, path)
    } catch { fail("capture failed: \(error.localizedDescription)", 2) }
}

@available(macOS 13.0, *)
final class AudioMeter: NSObject, SCStreamOutput {
    var peak: Float = 0, sumSq: Double = 0, count = 0, buffers = 0
    func stream(_ stream: SCStream, didOutputSampleBuffer sb: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .audio, sb.isValid else { return }
        buffers += 1
        try? sb.withAudioBufferList { list, _ in
            for buf in list {
                guard let p = buf.mData?.assumingMemoryBound(to: Float.self) else { continue }
                let n = Int(buf.mDataByteSize) / MemoryLayout<Float>.size
                for i in 0..<n {
                    let v = abs(p[i]); if v > peak { peak = v }
                    sumSq += Double(v * v)
                }
                count += n
            }
        }
    }
}

@available(macOS 13.0, *)
func audio(pid: pid_t, seconds: Double) async {
    do {
        let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
        guard let app = content.applications.first(where: { $0.processID == pid }) else { fail("no app with pid \(pid)") }
        guard let display = content.displays.first else { fail("no display") }
        let cfg = SCStreamConfiguration()
        cfg.capturesAudio = true
        cfg.excludesCurrentProcessAudio = true
        cfg.width = 2; cfg.height = 2                      // the picture isn't used
        cfg.minimumFrameInterval = CMTime(value: 1, timescale: 1)
        let meter = AudioMeter()
        let stream = SCStream(filter: SCContentFilter(display: display, including: [app], exceptingWindows: []),
                              configuration: cfg, delegate: nil)
        try stream.addStreamOutput(meter, type: .audio, sampleHandlerQueue: DispatchQueue(label: "audio"))
        try await stream.startCapture()
        try await Task.sleep(nanoseconds: UInt64(seconds * 1e9))
        try await stream.stopCapture()
        let db = { (v: Double) -> String in v > 0 ? String(format: "%.1f", 20 * log10(v)) : "-inf" }
        let rms = meter.count > 0 ? (meter.sumSq / Double(meter.count)).squareRoot() : 0
        print("peak=\(db(Double(meter.peak))) rms=\(db(rms)) buffers=\(meter.buffers)")
    } catch { fail("sound capture failed: \(error.localizedDescription)", 2) }
}

// ------------------------------------------------------------------ pointer
func move(from a: CGPoint, to b: CGPoint) {
    let steps = 30
    for i in 0...steps {
        let t = CGFloat(i) / CGFloat(steps)
        let p = CGPoint(x: a.x + (b.x - a.x) * t, y: a.y + (b.y - a.y) * t)
        CGEvent(mouseEventSource: nil, mouseType: .mouseMoved, mouseCursorPosition: p, mouseButton: .left)?
            .post(tap: .cghidEventTap)
        usleep(16_000)
    }
}

// ------------------------------------------------------------------ main
let args = Array(CommandLine.arguments.dropFirst())
switch args.first ?? "" {
case "access":
    print("screen=\(CGPreflightScreenCaptureAccess() ? "yes" : "no") accessibility=\(AXIsProcessTrusted() ? "yes" : "no")")
case "request":
    _ = CGRequestScreenCaptureAccess()
    _ = AXIsProcessTrustedWithOptions([kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary)
case "free":
    guard let p = freePoint() else { fail("no bare desktop to point at", 4) }
    print(Int(p.x), Int(p.y))
case "windows" where args.count == 2:
    guard let pid = pid_t(args[1]) else { fail("pid?") }
    for w in windows(pid: pid) {
        print(w.id, w.layer, Int(w.rect.minX), Int(w.rect.minY), Int(w.rect.width), Int(w.rect.height))
    }
case "grab" where args.count == 3:
    guard let id = CGWindowID(args[1]) else { fail("window id?") }
    guard #available(macOS 14.0, *) else { fail("capture needs macOS 14", 3) }
    await grab(window: id, to: args[2])
case "stats" where args.count == 2 || args.count == 3:
    let a = luma(load(args[1]))
    let mean = Double(a.reduce(0) { $0 + Int($1) }) / Double(a.count)
    let lit = Double(a.filter { $0 > 24 }.count) / Double(a.count)
    var line = String(format: "luma=%.1f lit=%.3f", mean, lit)
    if args.count == 3 {
        let b = luma(load(args[2]))
        let changed = zip(a, b).filter { abs(Int($0) - Int($1)) > 12 }.count
        line += String(format: " changed=%.4f", Double(changed) / Double(a.count))
    }
    print(line)
case "audio" where args.count == 3:
    guard let pid = pid_t(args[1]), let secs = Double(args[2]) else { fail("pid seconds?") }
    guard #available(macOS 13.0, *) else { fail("sound capture needs macOS 13", 3) }
    await audio(pid: pid, seconds: secs)
case "move" where args.count == 3 || args.count == 5:
    let n = args.compactMap { Double($0) }
    guard n.count == args.count - 1 else { fail("x y?") }
    if !AXIsProcessTrusted() { fail("moving the pointer needs Accessibility permission", 3) }
    let start = CGEvent(source: nil)?.location ?? .zero
    if n.count == 2 { move(from: start, to: CGPoint(x: n[0], y: n[1])) }
    else { move(from: CGPoint(x: n[0], y: n[1]), to: CGPoint(x: n[2], y: n[3])) }
default:
    fail("usage: mac-probe access | request | free | windows <pid> | grab <id> <out.png> | stats <a.png> [<b.png>] | audio <pid> <s> | move <x> <y> [<x2> <y2>]")
}
