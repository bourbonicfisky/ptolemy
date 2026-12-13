// Local preview for the disposable QEMU guest. No network listener.
import AppKit

func frame(_ data: Data) -> CGImage? {
    // QMP screendump writes a binary PPM with a three-line header.
    let parts = data.split(separator: 10, maxSplits: 3, omittingEmptySubsequences: false)
    guard parts.count == 4, parts[0] == Data("P6".utf8), parts[2] == Data("255".utf8) else { return nil }
    let dims = String(decoding: parts[1], as: UTF8.self).split(separator: " ")
    guard dims.count == 2, let w = Int(dims[0]), let h = Int(dims[1]),
          (1...4096).contains(w), (1...4096).contains(h), parts[3].count == w*h*3,
          let provider = CGDataProvider(data: parts[3] as CFData) else { return nil }
    return CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 24,
                   bytesPerRow: w*3, space: CGColorSpaceCreateDeviceRGB(),
                   bitmapInfo: [], provider: provider, decode: nil,
                   shouldInterpolate: false, intent: .defaultIntent)
}

// Keep the guest pixel aspect ratio through firmware resolution changes.
func screenRect(_ bounds: NSRect, width: Int, height: Int) -> NSRect {
    let scale = min(bounds.width / CGFloat(width), bounds.height / CGFloat(height))
    let w = CGFloat(width) * scale, h = CGFloat(height) * scale
    return NSRect(x: bounds.midX - w/2, y: bounds.midY - h/2, width: w, height: h)
}

final class GuestView: NSView {
    var screen: NSRect {
        guard let image = image else { return .zero }
        return screenRect(bounds, width: image.width, height: image.height)
    }
    var pressed = Set<String>()
    var wheelDelta: CGFloat = 0
    var image: CGImage?
    override var acceptsFirstResponder: Bool { true }
    override func draw(_ rect: NSRect) {
        NSColor.black.setFill()
        bounds.fill()
        if let image = image { NSGraphicsContext.current?.cgContext.draw(image, in: screen) }
    }
    func send(_ line: String) {
        print(line)
        fflush(stdout)
    }
    func point(_ event: NSEvent, _ action: String) {
        let p = convert(event.locationInWindow, from: nil)
        let rect = screen
        guard !rect.isEmpty else { return }
        // Ignore clicks in letterboxing. Always release a captured drag.
        if action.hasSuffix("up") {
            guard pressed.remove(action) != nil else { return }
        } else if !rect.contains(p) && pressed.isEmpty {
            return
        }
        if action == "down" { pressed.insert("up") }
        if action == "rightdown" { pressed.insert("rightup") }
        // Preserve the Snow Leopard USB tablet calibration.
        func scale(_ v: CGFloat) -> Int {
            Int((0.075 + max(0, min(1, v)) * 0.85) * 32767)
        }
        let x = scale((p.x - rect.minX) / rect.width)
        let y = scale((rect.maxY - p.y) / rect.height)
        send("\(action) \(x) \(y)")
    }
    override func mouseMoved(with event: NSEvent) { point(event, "move") }
    override func mouseDragged(with event: NSEvent) { point(event, "move") }
    override func mouseDown(with event: NSEvent) { point(event, "down") }
    override func mouseUp(with event: NSEvent) { point(event, "up") }
    override func rightMouseDown(with event: NSEvent) { point(event, "rightdown") }
    override func rightMouseDragged(with event: NSEvent) { point(event, "move") }
    override func rightMouseUp(with event: NSEvent) { point(event, "rightup") }
    override func scrollWheel(with event: NSEvent) {
        guard screen.contains(convert(event.locationInWindow, from: nil)) else { return }
        wheelDelta += event.scrollingDeltaY / (event.hasPreciseScrollingDeltas ? 12 : 1)
        let steps = Int(wheelDelta.rounded(.towardZero))
        wheelDelta -= CGFloat(steps)
        for _ in 0..<min(8, abs(steps)) {
            point(event, steps > 0 ? "wheelup" : "wheeldown")
        }
    }
    // Physical ANSI key positions. The guest keyboard layout selects characters.
    static let codes: [UInt16:String] = [
        0:"a", 1:"s", 2:"d", 3:"f", 4:"h", 5:"g", 6:"z", 7:"x", 8:"c", 9:"v",
        11:"b", 12:"q", 13:"w", 14:"e", 15:"r", 16:"y", 17:"t",
        18:"1", 19:"2", 20:"3", 21:"4", 22:"6", 23:"5", 24:"equal", 25:"9",
        26:"7", 27:"minus", 28:"8", 29:"0", 30:"bracket_right", 31:"o", 32:"u",
        33:"bracket_left", 34:"i", 35:"p", 36:"ret", 37:"l", 38:"j", 39:"apostrophe",
        40:"k", 41:"semicolon", 42:"backslash", 43:"comma", 44:"slash", 45:"n",
        46:"m", 47:"dot", 48:"tab", 49:"spc", 50:"grave_accent", 51:"backspace",
        53:"esc", 76:"ret", 115:"home", 116:"pgup", 117:"delete", 119:"end", 121:"pgdn", 123:"left", 124:"right", 125:"down", 126:"up"
    ]
    override func keyDown(with event: NSEvent) {
        guard event.modifierFlags.intersection([.control, .option, .command]).isEmpty,
              let code = Self.codes[event.keyCode] else { return }
        let caps = event.modifierFlags.contains(.capsLock) && code.count == 1 && code.first!.isLetter
        let shifted = event.modifierFlags.contains(.shift) != caps
        send(shifted ? "key shift \(code)" : "key \(code)")
    }
}

final class CloseGuard: NSObject, NSWindowDelegate {
    func windowShouldClose(_ sender: NSWindow) -> Bool {
        let prompt = NSAlert()
        prompt.messageText = "Power off the virtual Mac?"
        prompt.informativeText = "Closing now interrupts disk writes. Shut down from the guest first if possible."
        prompt.addButton(withTitle: "Keep Running")
        prompt.addButton(withTitle: "Power Off")
        return prompt.runModal() == .alertSecondButtonReturn
    }
}

if CommandLine.arguments.count != 2 { exit(2) }
if CommandLine.arguments[1] == "--geometry-test" {
    let bounds = NSRect(x: 0, y: 0, width: 800, height: 600)
    precondition(screenRect(bounds, width: 1024, height: 768) == bounds)
    precondition(screenRect(bounds, width: 1920, height: 1080)
                 == NSRect(x: 0, y: 75, width: 800, height: 450))
    precondition(screenRect(bounds, width: 1280, height: 1024)
                 == NSRect(x: 25, y: 0, width: 750, height: 600))
    print("PASS: preview geometry for 4:3, 16:9 and 5:4")
    exit(0)
}
let url = URL(fileURLWithPath: CommandLine.arguments[1])
if ProcessInfo.processInfo.environment["PT_FRAME_TEST"] == "1" {
    guard let image = frame(try Data(contentsOf: url)) else { exit(1) }
    print("\(image.width)x\(image.height)")
    exit(0)
}
let app = NSApplication.shared
app.setActivationPolicy(.regular)
let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 800, height: 600),
                      styleMask: [.titled, .closable, .miniaturizable, .resizable],
                      backing: .buffered, defer: false)
window.title = "Ptolemy • Snow Leopard"
window.isReleasedWhenClosed = false
let closeGuard = CloseGuard()
if ["PT_TARGET", "PT_NEW_DISK_GIB"].contains(where: { !(ProcessInfo.processInfo.environment[$0] ?? "").isEmpty }) {
    window.delegate = closeGuard
}
window.contentMinSize = NSSize(width: 320, height: 240)
let view = GuestView()
window.contentView = view
window.acceptsMouseMovedEvents = true
window.center()
window.makeKeyAndOrderFront(nil)
window.makeFirstResponder(view)
app.activate(ignoringOtherApps: true)
let parent = getppid()
Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { _ in
    if getppid() != parent || (!window.isVisible && !window.isMiniaturized) { exit(0) }
    guard let data = try? Data(contentsOf: url) else { return }
    try? FileManager.default.removeItem(at: url)
    guard let image = frame(data) else { return }
    if view.image?.width != image.width || view.image?.height != image.height {
        window.title = "Ptolemy • Snow Leopard • \(image.width)×\(image.height)"
    }
    view.image = image
    view.needsDisplay = true
}
app.run()
