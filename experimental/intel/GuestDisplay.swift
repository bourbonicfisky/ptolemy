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
    // Physical ANSI key positions. The guest keyboard layout selects characters.
    static let codes: [UInt16:String] = [
        0:"a", 1:"s", 2:"d", 3:"f", 4:"h", 5:"g", 6:"z", 7:"x", 8:"c", 9:"v",
        11:"b", 12:"q", 13:"w", 14:"e", 15:"r", 16:"y", 17:"t",
        18:"1", 19:"2", 20:"3", 21:"4", 22:"6", 23:"5", 24:"equal", 25:"9",
        26:"7", 27:"minus", 28:"8", 29:"0", 30:"bracket_right", 31:"o", 32:"u",
        33:"bracket_left", 34:"i", 35:"p", 36:"ret", 37:"l", 38:"j", 39:"apostrophe",
        40:"k", 41:"semicolon", 42:"backslash", 43:"comma", 44:"slash", 45:"n",
        46:"m", 47:"dot", 48:"tab", 49:"spc", 50:"grave_accent", 51:"backspace",
        53:"esc", 76:"ret", 117:"delete", 123:"left", 124:"right", 125:"down", 126:"up"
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
