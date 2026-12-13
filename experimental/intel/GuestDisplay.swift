// Local preview for the disposable QEMU guest. No network listener.
import AppKit
import Metal
import CoreImage
import QuartzCore

// Only the verified 1024x768 XRGB8888 low-memory GOP mode is published.
final class SharedFrame {
    private let ram: FileHandle
    private let offset: UInt64
    private static let length = 4096 * 768

    init?(_ directory: URL) {
        guard let text = try? String(contentsOf: directory.appendingPathComponent("offset"), encoding: .utf8),
              let base = UInt64(text), base > 0, base <= UInt64(1 << 31) - UInt64(Self.length),
              let file = try? FileHandle(forReadingFrom: directory.appendingPathComponent("guest.ram"))
        else { return nil }
        ram = file
        offset = base
    }

    func snapshot() -> CGImage? {
        do {
            try ram.seek(toOffset: offset)
            guard let data = try ram.read(upToCount: Self.length), data.count == Self.length,
                  let provider = CGDataProvider(data: data as CFData) else { return nil }
            let info = CGBitmapInfo.byteOrder32Little.union(CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue))
            return CGImage(width: 1024, height: 768, bitsPerComponent: 8, bitsPerPixel: 32,
                           bytesPerRow: 4096, space: CGColorSpaceCreateDeviceRGB(),
                           bitmapInfo: info, provider: provider, decode: nil,
                           shouldInterpolate: true, intent: .defaultIntent)
        } catch { return nil }
    }
}

private func scaledFrame(_ image: CIImage, size: CGSize) -> CIImage {
    let transform = CGAffineTransform(scaleX: size.width / image.extent.width,
                                      y: size.height / image.extent.height)
    return image.clampedToExtent().transformed(by: transform)
}

// Use opaque BGRX guest pixels with a zero padding byte, just like SharedFrame.
private func calibrationImage() -> CGImage? {
    let red: [UInt8] = [0, 0, 255, 0]
    let blue: [UInt8] = [255, 0, 0, 0]
    let green: [UInt8] = [0, 255, 0, 0]
    let white: [UInt8] = [255, 255, 255, 0]
    let top = red + red + blue + blue
    let bottom = green + green + white + white
    guard let provider = CGDataProvider(data: Data(top + bottom) as CFData) else { return nil }
    let info = CGBitmapInfo.byteOrder32Little.union(CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue))
    return CGImage(width: 4, height: 2, bitsPerComponent: 8, bitsPerPixel: 32,
                   bytesPerRow: 16, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                   bitmapInfo: info, provider: provider, decode: nil,
                   shouldInterpolate: true, intent: .defaultIntent)
}

// Check both axes and all channels. Texture row zero must be the visible top.
private func calibrated(_ bytes: [UInt8], flipped: Bool = false) -> Bool {
    guard bytes.count == 16 * 8 * 4 else { return false }
    let top = flipped ? 7 * 64 : 0, bottom = 7 * 64 - top
    func pixel(_ offset: Int) -> [UInt8] { Array(bytes[offset..<(offset + 4)]) }
    return pixel(top) == [0, 0, 255, 255] && pixel(top + 60) == [255, 0, 0, 255]
        && pixel(bottom) == [0, 255, 0, 255] && pixel(bottom + 60) == [255, 255, 255, 255]
}

final class MetalDisplay {
    let surface = CAMetalLayer()
    private let queue: MTLCommandQueue
    private let context: CIContext
    private(set) var overlay: MetalOverlay?
    private var flipVertical = false
    private let color = CGColorSpace(name: CGColorSpace.sRGB)!

    init?() {
        guard let device = MTLCreateSystemDefaultDevice(), let commands = device.makeCommandQueue() else { return nil }
        queue = commands
        context = CIContext(mtlCommandQueue: commands, options: [.cacheIntermediates: false])
        if GLOverlay.path != nil && ProcessInfo.processInfo.environment["PT_METAL_OVERLAY"] == "1" {
            overlay = MetalOverlay(commands)
            fputs(overlay == nil ? "Using CPU overlay fallback\n" : "Metal overlay ready\n", stderr)
        }
        surface.device = device
        surface.colorspace = color
        surface.pixelFormat = .bgra8Unorm
        surface.framebufferOnly = false
        surface.isOpaque = true
        fputs("Host Metal display on \(device.name)\n", stderr)
    }

    func render(_ image: CIImage, to texture: MTLTexture, using command: MTLCommandBuffer) {
        let size = CGSize(width: texture.width, height: texture.height)
        let scaled = scaledFrame(flipVertical ? image.oriented(.downMirrored) : image, size: size)
        context.render(scaled, to: texture, commandBuffer: command,
                       bounds: CGRect(origin: .zero, size: size), colorSpace: color)
    }

    func present(_ image: CGImage, in rect: CGRect, scale: CGFloat) -> Bool {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        surface.isHidden = false
        surface.frame = rect
        surface.drawableSize = CGSize(width: max(1, (rect.width * scale).rounded()),
                                      height: max(1, (rect.height * scale).rounded()))
        CATransaction.commit()
        guard let drawable = surface.nextDrawable(), let command = queue.makeCommandBuffer() else { return false }
        render(CIImage(cgImage: image), to: drawable.texture, using: command)
        command.present(drawable)
        command.commit()
        return true
    }

    private func calibrationReadback() -> [UInt8]? {
        let desc = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: 16, height: 8, mipmapped: false)
        desc.storageMode = .shared
        desc.usage = [.shaderRead, .shaderWrite, .renderTarget]
        guard let texture = queue.device.makeTexture(descriptor: desc),
              let command = queue.makeCommandBuffer() else { return nil }
        guard let image = calibrationImage() else { return nil }
        render(CIImage(cgImage: image), to: texture, using: command)
        command.commit()
        command.waitUntilCompleted()
        guard command.status == .completed else { return nil }
        var bytes = [UInt8](repeating: 0, count: 16 * 8 * 4)
        texture.getBytes(&bytes, bytesPerRow: 64, from: MTLRegionMake2D(0, 0, 16, 8), mipmapLevel: 0)
        return bytes
    }

    func check() -> Bool {
        guard let pixels = calibrationReadback() else { return false }
        if calibrated(pixels) { return true }
        guard calibrated(pixels, flipped: true) else { return false }
        flipVertical.toggle()
        guard let corrected = calibrationReadback() else { return false }
        return calibrated(corrected)
    }
}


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

// Use exact integer math so the reference and GPU paths can be compared
// byte for byte. Each thread owns one demo pixel and at most one desktop pixel.
final class MetalOverlay {
    private let queue: MTLCommandQueue
    private let pipeline: MTLComputePipelineState
    private let source: MTLBuffer
    var failed = false
    private static let shader = """
    #include <metal_stdlib>
    using namespace metal;
    kernel void composite(device uchar4 *desktop [[buffer(0)]],
                          const device uchar4 *demo [[buffer(1)]],
                          constant int4 &geometry [[buffer(2)]],
                          uint2 uv [[thread_position_in_grid]]) {
        int2 xy = geometry.xy + int2(uv);
        if (any(xy < int2(0)) || any(xy >= geometry.zw)) return;
        uint index = uint(xy.y) * uint(geometry.z) + uint(xy.x);
        uchar4 key = desktop[index];
        if (key.r != 0 || key.b < 96 || abs(2 * int(key.g) - int(key.b)) > 2) return;
        uint3 rgb = uint3(demo[uv.y * 480u + uv.x].rgb);
        desktop[index] = uchar4(uchar3((rgb * uint(key.b) + 127u) / 255u), 255);
    }
    """

    init?(_ queue: MTLCommandQueue) {
        self.queue = queue
        let device = queue.device
        guard let source = device.makeBuffer(length: GLOverlay.length - 8, options: .storageModeShared)
        else { return nil }
        self.source = source
        do {
            let library = try device.makeLibrary(source: Self.shader, options: nil)
            guard let kernel = library.makeFunction(name: "composite") else { return nil }
            pipeline = try device.makeComputePipelineState(function: kernel)
        } catch {
            fputs("Metal overlay compilation failed: \(error)\n", stderr)
            return nil
        }
    }

    // A CGImage can outlive this draw. Retain its unified-memory surface
    // until Core Graphics releases it, including on the AppKit fallback path.
    func compose(_ desktop: CGImage, data: Data, x: Int, y: Int) -> CGImage? {
        let w = desktop.width, h = desktop.height
        guard let dst = queue.device.makeBuffer(length: w*h*4, options: .storageModeShared)
        else { return nil }
        let owner = Unmanaged.passRetained(dst as AnyObject)
        let flags = CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.premultipliedLast.rawValue
        guard let ctx = CGContext(data: dst.contents(), width: w, height: h, bitsPerComponent: 8,
                                  bytesPerRow: w*4, space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: flags, releaseCallback: { info, _ in
                                      if let info { Unmanaged<AnyObject>.fromOpaque(info).release() }
                                  }, releaseInfo: owner.toOpaque()) else {
            owner.release()
            return nil
        }
        ctx.draw(desktop, in: CGRect(x: 0, y: 0, width: w, height: h))
        ctx.flush()
        guard let command = queue.makeCommandBuffer(),
              let encoder = command.makeComputeCommandEncoder() else { return nil }
        data.copyBytes(to: source.contents().assumingMemoryBound(to: UInt8.self), from: 8..<data.count)
        var geometry = SIMD4<Int32>(Int32(x), Int32(y), Int32(ctx.width), Int32(ctx.height))
        encoder.setComputePipelineState(pipeline)
        encoder.setBuffer(dst, offset: 0, index: 0)
        encoder.setBuffer(source, offset: 0, index: 1)
        encoder.setBytes(&geometry, length: MemoryLayout.size(ofValue: geometry), index: 2)
        encoder.dispatchThreads(MTLSize(width: GLOverlay.width, height: GLOverlay.height, depth: 1),
                                threadsPerThreadgroup: MTLSize(width: 16, height: 8, depth: 1))
        encoder.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        guard command.status == .completed else { return nil }
        return ctx.makeImage()
    }
}

// One opt-in host-rendered drawable. Compose at guest resolution before
// scaling. Never modify the guest framebuffer or write through its mapping.
enum GLOverlay {
    static let width = 480, height = 360
    static let length = 8 + width * height * 4
    static let path = ProcessInfo.processInfo.environment["PT_GL_OVERLAY"].map {
        URL(fileURLWithPath: $0).appendingPathComponent("gl.rgba").path
    }

    static func snapshot() -> Data? {
        guard let path = path else { return nil }
        let fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK)
        guard fd >= 0 else { return nil }
        defer { close(fd) }
        var info = stat()
        guard fstat(fd, &info) == 0,
              info.st_mode & S_IFMT == S_IFREG, info.st_size == length, flock(fd, LOCK_SH) == 0 else { return nil }
        var frame = Data(count: length)
        let n = frame.withUnsafeMutableBytes { read(fd, $0.baseAddress, length) }
        return n == length ? frame : nil
    }

    // The key is (0, 0.5, 1). A black window shadow attenuates both
    // nonzero channels equally. Preserve that opacity on the host pixels.
    static func keyStrength(_ pixel: UInt32) -> Int {
        let blue = Int((pixel >> 16) & 255)
        let green = Int((pixel >> 8) & 255)
        guard pixel & 255 == 0, blue >= 96, abs(2 * green - blue) <= 2 else { return 0 }
        return blue
    }

    static func shade(_ pixel: UInt32, _ strength: Int) -> UInt32 {
        if strength == 255 { return pixel }
        let s = UInt32(strength)
        let r = ((pixel & 255) * s + 127) / 255
        let g = (((pixel >> 8) & 255) * s + 127) / 255
        let b = (((pixel >> 16) & 255) * s + 127) / 255
        return 0xff000000 | (b << 16) | (g << 8) | r
    }

    static func compose(_ desktop: CGImage, gpu: MetalOverlay? = nil, strict: Bool = false) -> CGImage? {
        guard let data = snapshot() else { return nil }
        // Explicit origin stays valid with every corner hidden. Validate
        // intersection before forming any ranges or indexing guest pixels.
        let (x, y) = data.withUnsafeBytes { raw in
            (Int(raw.loadUnaligned(as: Int32.self)),
             Int(raw.loadUnaligned(fromByteOffset: 4, as: Int32.self)))
        }
        let w = desktop.width, h = desktop.height
        guard x > -width, y > -height, x < w, y < h else { return nil }
        if let gpu = gpu, !gpu.failed {
            if let image = gpu.compose(desktop, data: data, x: x, y: y) { return image }
            gpu.failed = true
            if strict { return nil }
            fputs("Metal overlay failed, using CPU composition\n", stderr)
        }
        let flags = CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.premultipliedLast.rawValue
        guard let ctx = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8,
                                  bytesPerRow: w * 4, space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: flags), let raw = ctx.data else { return nil }
        ctx.draw(desktop, in: CGRect(x: 0, y: 0, width: w, height: h))
        let dst = UnsafeMutableBufferPointer(start: raw.assumingMemoryBound(to: UInt32.self), count: w*h)
        data.withUnsafeBytes { buffer in
            let src = UnsafeRawBufferPointer(rebasing: buffer[8...]).bindMemory(to: UInt32.self)
            for j in max(0, -y)..<min(height, h-y) {
                for i in max(0, -x)..<min(width, w-x) {
                    let k = (y+j)*w + x+i
                    let pixel = dst[k]
                    let strength = keyStrength(pixel)
                    if strength > 0 { dst[k] = shade(src[j*width+i], strength) }
                }
            }
        }
        return ctx.makeImage()
    }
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
    var usingMetal = false
    var image: CGImage?
    override var acceptsFirstResponder: Bool { true }
    override func draw(_ rect: NSRect) {
        NSColor.black.setFill()
        bounds.fill()
        if !usingMetal, let image = image { NSGraphicsContext.current?.cgContext.draw(image, in: screen) }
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
if let output = ProcessInfo.processInfo.environment["PT_OVERLAY_TEST"] {
    let strict = ProcessInfo.processInfo.environment["PT_OVERLAY_METAL_TEST"] == "1"
    var gpu: MetalOverlay?
    if strict {
        guard let device = MTLCreateSystemDefaultDevice() else { exit(77) }
        guard let queue = device.makeCommandQueue(), let overlay = MetalOverlay(queue) else { exit(2) }
        gpu = overlay
    }
    guard let source = frame(try Data(contentsOf: url)),
          let result = GLOverlay.compose(source, gpu: gpu, strict: strict)
    else { exit(1) }
    let target = URL(fileURLWithPath: output)
    if target.pathExtension == "rgba", let bytes = result.dataProvider?.data {
        try (bytes as Data).write(to: target)
    } else {
        guard let png = NSBitmapImageRep(cgImage: result).representation(using: .png, properties: [:])
        else { exit(1) }
        try png.write(to: target)
    }
    exit(0)
}
if ProcessInfo.processInfo.environment["PT_FRAME_TEST"] == "1" {
    guard let image = frame(try Data(contentsOf: url)) else { exit(1) }
    print("\(image.width)x\(image.height)")
    exit(0)
}
if CommandLine.arguments[1] == "--reference-test" {
    let info = CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.premultipliedFirst.rawValue
    guard let image = calibrationImage(),
          let context = CGContext(data: nil, width: 16, height: 8, bitsPerComponent: 8,
                                  bytesPerRow: 64, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: info) else { exit(1) }
    context.draw(image, in: CGRect(x: 0, y: 0, width: 16, height: 8))
    guard let data = context.data else { exit(1) }
    let pixels = Array(UnsafeRawBufferPointer(start: data, count: 8 * 64))
    let flipped = (0..<8).reversed().flatMap { pixels[($0 * 64)..<(($0 + 1) * 64)] }
    guard calibrated(pixels), !calibrated(flipped), calibrated(flipped, flipped: true),
          !calibrated(pixels, flipped: true) else { print("Reference orientation failed"); exit(1) }
    print("PASS: Core Graphics reference for scaling and BGRA channel order")
    exit(0)
}
if CommandLine.arguments[1] == "--metal-test" {
    guard let display = MetalDisplay() else { fputs("No Metal device available\n", stderr); exit(77) }
    guard display.check() else { fputs("Metal readback failed\n", stderr); exit(1) }
    print("PASS: Metal scaling and BGRA readback")
    exit(0)
}
if ProcessInfo.processInfo.environment["PT_SHARED_TEST"] == "1" {
    guard let image = SharedFrame(url)?.snapshot() else { exit(1) }
    if ProcessInfo.processInfo.environment["PT_CHECK_RED"] == "1" {
        var pixel = [UInt8](repeating: 0, count: 4)
        let valid = pixel.withUnsafeMutableBytes { bytes -> Bool in
            guard let ctx = CGContext(data: bytes.baseAddress, width: 1, height: 1,
                                      bitsPerComponent: 8, bytesPerRow: 4,
                                      space: CGColorSpaceCreateDeviceRGB(),
                                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
            else { return false }
            ctx.draw(image, in: CGRect(x: 0, y: 0, width: 1, height: 1))
            return true
        }
        guard valid, pixel == [255, 0, 0, 255] else { exit(1) }
    }
    print("Shared display \(image.width)x\(image.height)")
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
let direct = ProcessInfo.processInfo.environment["PT_VIDEO"] == "ramfb"
var shared: SharedFrame?
let requestMetal = ProcessInfo.processInfo.environment["PT_METAL"].map { $0 == "1" } ?? direct
var metal = requestMetal ? MetalDisplay() : nil
if let renderer = metal, !renderer.check() {
    fputs("Metal readback failed, disabling GPU presentation\n", stderr)
    metal = nil
}
if let renderer = metal {
    renderer.surface.isHidden = true
    view.wantsLayer = true
    view.layer?.addSublayer(renderer.surface)
} else if requestMetal { fputs("Using AppKit display fallback\n", stderr) }
func nextFrame() -> CGImage? {
    if direct {
        if shared == nil { shared = SharedFrame(url.deletingLastPathComponent()) }
        if let source = shared { return source.snapshot() }
    }
    guard let data = try? Data(contentsOf: url) else { return nil }
    try? FileManager.default.removeItem(at: url)
    return frame(data)
}
Timer.scheduledTimer(withTimeInterval: direct ? 1.0/30 : 0.1, repeats: true) { _ in
    if getppid() != parent || (!window.isVisible && !window.isMiniaturized) { exit(0) }
    guard !window.isMiniaturized, let desktop = nextFrame() else { return }
    let image = GLOverlay.compose(desktop, gpu: metal?.overlay) ?? desktop
    if view.image?.width != image.width || view.image?.height != image.height {
        window.title = "Ptolemy • Snow Leopard • \(image.width)×\(image.height)"
    }
    view.image = image
    if let renderer = metal, !direct || shared != nil {
        if renderer.present(image, in: view.screen, scale: window.backingScaleFactor) {
            if !view.usingMetal {
                view.usingMetal = true
                view.needsDisplay = true
            }
            return
        }
        view.usingMetal = false
        renderer.surface.removeFromSuperlayer()
        metal = nil
        fputs("Metal drawable unavailable, using AppKit\n", stderr)
    }
    view.needsDisplay = true
}
app.run()
