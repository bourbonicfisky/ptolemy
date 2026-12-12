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

final class GuestView: NSView {
    var image: CGImage?
    override var acceptsFirstResponder: Bool { true }
    override func draw(_ rect: NSRect) {
        NSColor.black.setFill()
        bounds.fill()
        if let image = image { NSGraphicsContext.current?.cgContext.draw(image, in: bounds) }
    }
    func send(_ line: String) {
        print(line)
        fflush(stdout)
    }
    func point(_ event: NSEvent, _ action: String) {
        let p = convert(event.locationInWindow, from: nil)
        // The 10.6 USB tablet maps the central ~85% of its range onto
        // the desktop. Calibrated against the 1024x768 installer controls.
        func scale(_ v: CGFloat) -> Int {
            Int((0.075 + max(0, min(1, v)) * 0.85) * 32767)
        }
        send("\(action) \(scale(p.x/bounds.width)) \(scale(1-p.y/bounds.height))")
    }
    override func mouseMoved(with event: NSEvent) { point(event, "move") }
    override func mouseDragged(with event: NSEvent) { point(event, "move") }
    override func mouseDown(with event: NSEvent) { point(event, "down") }
    override func mouseUp(with event: NSEvent) { point(event, "up") }
    override func keyDown(with event: NSEvent) {
        let codes: [UInt16:String] = [36:"ret", 76:"ret", 48:"tab", 49:"spc", 53:"esc",
                                      123:"left", 124:"right", 125:"down", 126:"up"]
        if let code = codes[event.keyCode] { send("key " + code) }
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
window.contentAspectRatio = NSSize(width: 4, height: 3)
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
    view.image = image
    view.needsDisplay = true
}
app.run()
