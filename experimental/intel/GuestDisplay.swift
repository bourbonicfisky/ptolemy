// Ptolemy Snow Leopard window. No network listener.
import AppKit
import UniformTypeIdentifiers
import Metal
import CoreImage
import QuartzCore

// The last descriptor is a nonblocking read end. Multiple pending wakeups
// still correspond to at most one published frame.
final class FrameWakeup {
    private let source: DispatchSourceRead
    init?(_ arguments: [String], action: @escaping () -> Void) {
        guard arguments.count == 5, let fd = Int32(arguments[4]), fd > 2 else { return nil }
        source = DispatchSource.makeReadSource(fileDescriptor: fd, queue: .main)
        source.setEventHandler { [weak self] in
            var pending = [UInt8](repeating: 0, count: 64)
            let n = Darwin.read(fd, &pending, 64)
            if n > 0 { action() }
            else if n == 0 || (errno != EAGAIN && errno != EINTR) { self?.source.cancel() }
        }
        source.resume()
    }
    deinit { source.cancel() }
}

// One frame in flight. The guest device publishes state 1 after all BGRA
// writes and waits for state 0 before reusing the buffer. Never retain a
// pointer into shared memory in a CGImage or a Metal command buffer.
final class LiveScanout {
    static let dimensions: (width: Int, height: Int) = {
        switch ProcessInfo.processInfo.environment["PT_RESOLUTION"] {
        case "1280x800": return (1280, 800)
        case "1600x900": return (1600, 900)
        case "1920x1080": return (1920, 1080)
        default: return (1024, 768)
        }
    }()
    static let bytes = dimensions.width * dimensions.height * 4
    static let desktopSize = 4096 + bytes
    static let cursorBytes = 64 * 64 * 4
    private let mappedSize: Int
    private let base: UnsafeMutableRawPointer
    struct Pointer {
        let width, height, left, top, screenWidth, screenHeight: Int
        let pixels: Data
    }
    private(set) var pointer: Pointer?
    init?(_ fd: Int32) {
        var st = stat()
        guard fstat(fd, &st) == 0, [Self.desktopSize, Self.desktopSize + Self.cursorBytes].contains(Int(st.st_size)),
              let address = mmap(nil, Int(st.st_size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0),
              address != MAP_FAILED else { return nil }
        mappedSize = Int(st.st_size)
        base = address
    }
    deinit { munmap(base, mappedSize) }
    private var previous: Data?
    private var previousWidth = 0
    func snapshot(skipUnchanged: Bool = false, waitingForVideo: Bool = false) -> CGImage? {
        let state = base.assumingMemoryBound(to: Int32.self)
        guard OSAtomicCompareAndSwap32Barrier(1, 2, state) else { return nil }
        pointer = nil
        // Older engines leave both words zero. The allocation and cursor
        // offset stay fixed when the guest switches to a smaller surface.
        let legacy = state[4] == 0 && state[5] == 0
        let width = legacy ? Self.dimensions.width : Int(state[4])
        let height = legacy ? Self.dimensions.height : Int(state[5])
        guard (1...Self.dimensions.width).contains(width),
              (1...Self.dimensions.height).contains(height) else {
            _ = OSAtomicCompareAndSwap32Barrier(2, 0, state)
            return nil
        }
        let count = width * height * 4
        if mappedSize > Self.desktopSize {
            let size = Int(state[1]), w = size >> 16, h = size & 65535
            if (1...64).contains(w), (1...64).contains(h) {
                pointer = Pointer(width: w, height: h, left: Int(state[2]), top: Int(state[3]),
                                  screenWidth: width, screenHeight: height,
                                  pixels: Data(bytes: base.advanced(by: Self.desktopSize), count: 256 * h))
            }
        }
        // The cursor can change without a single desktop pixel changing.
        // Avoid copying and submitting another Metal frame for pointer motion.
        let source = base.advanced(by: 4096)
        if skipUnchanged, let previous, previousWidth == width, previous.count == count,
           previous.withUnsafeBytes({ memcmp($0.baseAddress!, source, count) == 0 }) {
            _ = OSAtomicCompareAndSwap32Barrier(2, 0, state)
            return nil
        }
        let pixels = Data(bytes: source, count: count)
        _ = OSAtomicCompareAndSwap32Barrier(2, 0, state)
        previousWidth = width
        previous = pixels
        if waitingForVideo && pixels.withUnsafeBytes({ raw in
            raw.bindMemory(to: UInt32.self).allSatisfy { ($0 & 0xffffff) == 0 }
        }) { return nil }
        guard let provider = CGDataProvider(data: pixels as CFData) else { return nil }
        let info = CGBitmapInfo.byteOrder32Little.union(CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue))
        let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                       bytesPerRow: width * 4, space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: info,
                       provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
        #if PT_GAME_TEST
        if let image { GameProbe.shared.observe(image) }
        #endif
        return image
    }
}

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
        // The unflipped AppKit view presents the Metal sublayer with the
        // opposite vertical origin from the calibrated offscreen texture.
        // Correct only presentation. Guest memory and input remain top-down.
        render(CIImage(cgImage: image).oriented(.downMirrored), to: drawable.texture, using: command)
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

// A single background writer keeps the window responsive even when the
// guest stops reading. Only consecutive moves may replace one another.
final class TabletPipe: @unchecked Sendable {
    private let fd: Int32
    private let lock = NSLock()
    private let writer = DispatchQueue(label: "Ptolemy.Tablet", qos: .userInteractive)
    private var pending = [[UInt16]]()
    private var active = false
    static let actions = ["move", "down", "up", "rightdown", "rightup", "wheelup", "wheeldown", "relative"]
    init(_ fd: Int32) { self.fd = fd }
    func submit(_ action: String, _ x: Int, _ y: Int) {
        guard let op = Self.actions.firstIndex(of: action) else { return }
        let packet: [UInt16] = [UInt16(truncatingIfNeeded: x), UInt16(truncatingIfNeeded: y), UInt16(op), 0]
        lock.lock()
        defer { lock.unlock() }
        if op == 0 && pending.last?[2] == 0 { pending[pending.count - 1] = packet }
        else { pending.append(packet) }
        if !active {
            active = true
            writer.async { self.drain() }
        }
    }
    private func drain() {
        while true {
            lock.lock()
            if pending.isEmpty { active = false; lock.unlock(); return }
            let packet = pending.removeFirst()
            lock.unlock()
            let sent = packet.withUnsafeBytes { data -> Int in
                var n: Int
                repeat { n = Darwin.write(fd, data.baseAddress!, data.count) } while n < 0 && errno == EINTR
                return n
            }
            if sent != 8 { exit(1) }
        }
    }
}

// Keep the same policy as the PPC view: absolute inside the guest,
// clamp a drag to the raster, and release held buttons when focus leaves.
struct SnowPointer {
    private var held = Set<String>()
    private(set) var location: (Int, Int)?
    private var moving = false

    mutating func sample(_ action: String, at p: NSPoint, in rect: NSRect) -> (Int, Int)? {
        guard !rect.isEmpty else { return nil }
        if action == "up" || action == "rightup" {
            guard held.remove(action) != nil else { return nil }
        } else if !rect.contains(p) && (held.isEmpty || action != "move") {
            return nil
        }
        if action == "down" { held.insert("up") }
        if action == "rightdown" { held.insert("rightup") }
        // 10.6 maps the middle 85% of the USB tablet to its entire screen.
        func scale(_ v: CGFloat) -> Int {
            Int((0.075 + max(0, min(1, v)) * 0.85) * 32767)
        }
        let xy = (scale((p.x - rect.minX) / rect.width), scale((rect.maxY - p.y) / rect.height))
        if action == "move", moving, let location, location == xy { return nil }
        moving = action == "move"
        location = xy
        return xy
    }

    mutating func release() -> [String] {
        defer { held.removeAll(); moving = false; location = nil }
        return held.sorted()
    }
}

extension LiveScanout.Pointer {
    // The Radeon registers describe image origin and clipping. Estimate the
    // hotspot only when tablet motion has settled. The 10.6 arrow uses (4,4).
    func hotspot(at tablet: (Int, Int)?) -> NSPoint {
        if let (x, y) = tablet {
            let dx = Int(((Double(x) / 32767 - 0.075) / 0.85 * Double(screenWidth - 1)).rounded()) - left
            let dy = Int(((Double(y) / 32767 - 0.075) / 0.85 * Double(screenHeight - 1)).rounded()) - top
            if (0..<width).contains(dx), (0..<height).contains(dy),
               pixels[dy * 256 + dx * 4 + 3] > 0 {
                return NSPoint(x: dx, y: dy)
            }
        }
        return NSPoint(x: min(4, width-1), y: min(4, height-1))
    }

    func nativeCursor(at tablet: (Int, Int)?) -> NSCursor {
        guard let provider = CGDataProvider(data: pixels as CFData),
              let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                                  bytesPerRow: 256, space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: CGBitmapInfo.byteOrder32Little.union(
                                    CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedFirst.rawValue)),
                                  provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)
        else { return .arrow }
        return NSCursor(image: NSImage(cgImage: image, size: NSSize(width: width, height: height)),
                        hotSpot: hotspot(at: tablet))
    }
}

// Captured keys are held until physical release, including Shift changes
// during motion. Drain on focus loss before the host resumes key handling.
struct GameKeys {
    private var held = Set<String>()

    mutating func event(_ key: String, down: Bool) -> String? {
        if down { return held.insert(key).inserted ? "press " + key : nil }
        return held.remove(key) != nil ? "release " + key : nil
    }

    mutating func release() -> [String] {
        defer { held.removeAll() }
        return held.sorted().map { "release " + $0 }
    }
}

// Same vertical trackpad response as input_macos.m, including fractional
// counts and the time clamp for the first event after a pause.
struct SnowWheel {
    private var last: TimeInterval = 0
    private var fraction: CGFloat = 0

    mutating func sample(_ delta: CGFloat, precise: Bool, at time: TimeInterval) -> Int {
        guard delta.isFinite, time.isFinite else { return 0 }
        let dt = CGFloat(min(0.1, max(1.0 / 240, time - last)))
        last = time
        let counts = precise ? copysign(pow(abs(delta) / dt / 7.2, 0.8) * dt, delta) : delta
        guard counts.isFinite else { return 0 }
        fraction += counts
        let steps = Int(max(-8, min(8, fraction)))
        fraction = fraction.truncatingRemainder(dividingBy: 1)
        return steps
    }
}

// Accumulate high-resolution motion between integral USB reports.
struct GameMotion {
    private var x: CGFloat = 0
    private var y: CGFloat = 0

    mutating func sample(_ dx: CGFloat, _ dy: CGFloat) -> (Int, Int)? {
        guard dx.isFinite, dy.isFinite else { return nil }
        x += dx
        y += dy
        // The pipe carries signed 16-bit motion. HID splits it into
        // 8-bit reports and retains the remainder across polls.
        let ix = Int(max(-32768, min(32767, x)))
        let iy = Int(max(-32768, min(32767, y)))
        x = x.truncatingRemainder(dividingBy: 1)
        y = y.truncatingRemainder(dividingBy: 1)
        return ix == 0 && iy == 0 ? nil : (ix, iy)
    }
}

final class GuestView: NSView {
    var screen: NSRect {
        guard let image = image else { return .zero }
        return screenRect(bounds, width: image.width, height: image.height)
    }
    let sharing = ProcessInfo.processInfo.environment["PT_CLIPBOARD"] == "1"
    var clipboardVersion: Int?
    private var pendingPaste: (id: String, version: Int)?
    var installer = false
    var messageUntil = Date.distantPast

    static let formats = ["iso", "cdr", "dmg", "toast"]
    lazy var clipboard = NSPasteboard.general
    func files(_ pasteboard: NSPasteboard) -> [URL] {
        let paths = pasteboard.readObjects(forClasses: [NSURL.self],
            options: [.urlReadingFileURLsOnly: true]) as? [URL] ?? []
        if installer && (paths.count != 1 || !Self.formats.contains(paths[0].pathExtension.lowercased())) {
            return []
        }
        return paths
    }
    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        files(sender.draggingPasteboard).isEmpty ? [] : .copy
    }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let paths = files(sender.draggingPasteboard)
        guard !paths.isEmpty else { return false }
        if installer { choose(paths[0]); return true }
        return offerFiles(paths)
    }

    // Finder copies can also advertise the filenames as plain text.
    // Require explicit file URLs and confirmation before transferring them.
    func copiedFiles(_ board: NSPasteboard) -> [URL] {
        guard sharing, !installer, board.types?.contains(.fileURL) == true,
              let items = board.pasteboardItems, !items.isEmpty,
              items.allSatisfy({ $0.types.contains(.fileURL) }) else { return [] }
        let paths = files(board)
        return paths.count == items.count ? paths : []
    }

    private func offerFiles(_ paths: [URL], pasted: Bool = false) -> Bool {
        guard let data = try? JSONEncoder().encode(paths.map { $0.path }) else { return false }
        let payload = String(decoding: data, as: UTF8.self)
        if paths.count == 1 && ["dmg", "img", "iso", "toast", "cdr", "raw"].contains(paths[0].pathExtension.lowercased()),
           let window {
            let alert = NSAlert()
            alert.messageText = "Insert “\(paths[0].lastPathComponent)” as a disk?"
            let size = try? paths[0].resourceValues(forKeys: [.fileSizeKey]).fileSize
            let canCopy = sharing && (size ?? 0) <= Int(UInt32.max)
            if !sharing {
                alert.informativeText = "Insert as a read-only disk. Desktop copying requires file sharing at startup."
            } else {
                alert.informativeText = canCopy
                    ? "Insert the image as a read-only disk or copy the file to the Snow Leopard Desktop."
                    : "This image is too large for Desktop copy. Insert it as a read-only disk in Snow Leopard."
            }
            alert.addButton(withTitle: "Insert")
            if canCopy { alert.addButton(withTitle: "Copy File") }
            alert.addButton(withTitle: "Cancel")
            alert.beginSheetModal(for: window) { [weak self] choice in
                if choice == .alertFirstButtonReturn { self?.send("insert " + payload) }
                if canCopy && choice == .alertSecondButtonReturn { self?.send("drop " + payload) }
            }
        } else if pasted {
            guard let window, window.attachedSheet == nil else { return false }
            let alert = NSAlert()
            let selection = paths.count == 1 ? "this item" : "these \(paths.count) items"
            alert.messageText = "Copy \(selection) to the Snow Leopard Desktop?"
            alert.informativeText = paths.prefix(5).map { $0.path }.joined(separator: "\n")
                + (paths.count > 5 ? "\n…and \(paths.count - 5) more" : "")
            alert.addButton(withTitle: "Cancel")
            alert.addButton(withTitle: "Copy")
            alert.beginSheetModal(for: window) { [weak self] choice in
                if choice == .alertSecondButtonReturn { self?.send("drop " + payload) }
            }
        } else {
            send("drop " + payload)
        }
        return true
    }
    func choose(_ source: URL) {
        guard !source.path.contains("\n"), !source.path.contains("\r") else { NSSound.beep(); return }
        send(source.path)
        exit(0)
    }
    @objc func browse() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = Self.formats.compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK, let source = panel.url { choose(source) }
    }
    func status(_ text: String) {
        messageUntil = Date().addingTimeInterval(6)
        window?.title = text
    }
    // No guest helper is required for a short, single-line US keyboard paste.
    // Never synthesize Return, tabs, shortcuts or other control characters.
    static func pasteKeys(_ value: String) -> [String]? {
        guard value.utf8.count <= 258 else { return nil }
        var text = value
        if let last = text.last, last == "\n" || last == "\r" || last == "\r\n" { text.removeLast() }
        guard !text.isEmpty, text.utf8.count <= 256 else { return nil }
        let plain = Array("1234567890-=[]\\;',./\u{60}")
        let shifted = Array("!@#$%^&*()_+{}|:\"<>?~")
        let names = ["1","2","3","4","5","6","7","8","9","0","minus","equal","bracket_left","bracket_right",
                     "backslash","semicolon","apostrophe","comma","dot","slash","grave_accent"]
        var keys = [String]()
        for c in text {
            if c == " " { keys.append("spc") }
            else if c.isASCII && c.isLetter { keys.append((c.isUppercase ? "shift " : "") + c.lowercased()) }
            else if let i = plain.firstIndex(of: c) { keys.append(names[i]) }
            else if let i = shifted.firstIndex(of: c) { keys.append("shift " + names[i]) }
            else { return nil }
        }
        return keys
    }

    private var typing: Timer?
    func cancelPaste() {
        pendingPaste = nil
        typing?.invalidate()
        typing = nil
    }
    private func pasteFromMac() {
        guard let text = clipboard.string(forType: .string), let keys = Self.pasteKeys(text) else {
            status("Paste one line of up to 256 printable US keyboard characters")
            return
        }
        var index = 0
        let timer = Timer(timeInterval: 0.085, repeats: true) { [weak self] timer in
            guard let self, let window = self.window, window.isKeyWindow,
                  window.firstResponder === self, window.attachedSheet == nil else {
                timer.invalidate()
                return
            }
            self.send("type " + keys[index])
            index += 1
            if index == keys.count { self.cancelPaste() }
        }
        typing = timer
        RunLoop.main.add(timer, forMode: .common)
    }
    // Control-Return can arrive as either a key equivalent or a keyDown.
    private func handleKeypadShortcut(_ event: NSEvent) -> Bool {
        guard !installer, event.keyCode == 36,
              event.modifierFlags.intersection([.command,.control,.option,.shift]) == [.control]
        else { return false }
        cancelPaste()
        if !event.isARepeat { send("key kp_enter") }
        return true
    }

    override func performKeyEquivalent(with event: NSEvent) -> Bool {
        if handleKeypadShortcut(event) { return true }
        guard !installer, let key = event.charactersIgnoringModifiers?.lowercased() else { return false }
        let flags = event.modifierFlags.intersection([.command,.control,.option,.shift])
        if event.isARepeat && flags.contains(.command) && event.keyCode == 9 { return true }
        cancelPaste()
        if flags == [.command, .control] && event.keyCode == 5 {
            if !event.isARepeat { toggleCapture() }
            return true
        }
        if flags == [.command, .control] && event.keyCode == 53 {
            if captured { endCapture(); return true }
            send("force-quit-dialog")
            return true
        }
        if flags == [.command, .control] && event.keyCode == 9 {
            pasteFromMac()
            return true
        }
        if flags == [.command, .control] && key == "f" {
            window?.toggleFullScreen(nil)
            return true
        }
        if flags == [.command, .shift] && key == "v" {
            send("key meta_l v")
            return true
        }
        guard flags == [.command] else { return false }
        if key == "w" {
            window?.performClose(nil)
            return true
        }
        if key == "e" {
            let alert = NSAlert()
            alert.messageText = "Disconnect the last dropped volume?"
            alert.informativeText = "Eject it inside Snow Leopard first."
            alert.addButton(withTitle: "Cancel")
            alert.addButton(withTitle: "Disconnect")
            if alert.runModal() == .alertSecondButtonReturn { send("disconnect") }
            return true
        }
        guard ["c","v","x"].contains(key) else { return false }
        // A guest copy may include files or styles that the text bridge cannot carry.
        if !sharing || (key == "v" && clipboardVersion == clipboard.changeCount) {
            send("key meta_l " + key)
            return true
        }
        let board = clipboard
        if key == "v" {
            let paths = copiedFiles(board)
            if !paths.isEmpty {
                _ = offerFiles(paths, pasted: true)
                return true
            }
            guard let text = board.string(forType: .string), !text.isEmpty, text.utf8.count <= 1048576 else {
                status("Paste requires plain text up to 1 MiB")
                return true
            }
            let id = UUID().uuidString
            pendingPaste = (id, board.changeCount)
            send("paste " + id + " " + Data(text.utf8).base64EncodedString())
        } else {
            clipboardVersion = board.changeCount
            send(key == "c" ? "copy" : "cut")
        }
        return true
    }
    func receive(_ path: URL) {
        guard let data = try? Data(contentsOf: path),
              let parts = try? JSONDecoder().decode([String].self, from: data), parts.count == 2 else { return }
        try? FileManager.default.removeItem(at: path)
        switch parts[0] {
        case "copy" where sharing:
            let board = clipboard
            guard clipboardVersion == board.changeCount else { return }
            board.clearContents()
            board.setString(parts[1], forType: .string)
            clipboardVersion = board.changeCount
        case "paste" where sharing:
            guard let pending = pendingPaste, pending.id == parts[1] else { return }
            pendingPaste = nil
            if window?.isKeyWindow == true && pending.version == clipboard.changeCount {
                send("key meta_l v")
            }
        case "media-error":
            status("Couldn’t insert disk image")
            if let window, window.attachedSheet == nil {
                let alert = NSAlert()
                alert.messageText = "Couldn’t insert disk image"
                alert.informativeText = parts[1]
                alert.beginSheetModal(for: window)
            }
        case "error": pendingPaste = nil; status(parts[1])
        default: status(parts[1])
        }
    }
    var tablet: TabletPipe?
    private var pointer = SnowPointer()
    private var motion = GameMotion()
    private var gameKeys = GameKeys()
    private(set) var captured = false

    // Match the PPC capture shortcuts. Keep the host pointer where the
    // user left it and release it whenever the window loses focus.
    private func toggleCapture() {
        if captured { endCapture(); return }
        guard tablet != nil, let window, window.isKeyWindow,
              screen.contains(convert(window.mouseLocationOutsideOfEventStream, from: nil)),
              window.makeFirstResponder(self) else {
            status("Move the pointer over the accelerated display and press ⌃⌘G")
            return
        }
        guard CGAssociateMouseAndMouseCursorPosition(0) == .success else {
            status("Mouse capture unavailable")
            return
        }
        releasePointer()
        motion = GameMotion()
        captured = true
        NSCursor.hide()
        status("Mouse captured (⌃⌘Esc to release)")
    }

    func endCapture() {
        guard captured else { return }
        CGAssociateMouseAndMouseCursorPosition(1)
        NSCursor.unhide()
        captured = false
        releasePointer()
        for line in gameKeys.release() { send(line) }
        status("Mouse released")
    }

    override func flagsChanged(with event: NSEvent) {
        guard captured else { return }
        if event.modifierFlags.contains([.control, .option]) { endCapture(); return }
        if let line = gameKeys.event("shift", down: event.modifierFlags.contains(.shift)) { send(line) }
    }

    private var cursorPlane: LiveScanout.Pointer?
    private var localCursor = NSCursor.arrow
    private var lastInput = Date.distantPast
    private var needsHotspot = false

    // AppKit tracks the Mac pointer independently of guest frame delivery.
    // Cursor rects avoid a global hide/unhide count or capturing the mouse.
    override func resetCursorRects() {
        if !screen.isEmpty { addCursorRect(screen, cursor: localCursor) }
    }
    func updatePointer(_ plane: LiveScanout.Pointer?) {
        let changed = plane?.width != cursorPlane?.width || plane?.height != cursorPlane?.height
            || plane?.pixels != cursorPlane?.pixels
        let settled = pointer.location != nil && Date().timeIntervalSince(lastInput) >= 0.15
        guard changed || (needsHotspot && settled) else { return }
        cursorPlane = plane
        needsHotspot = plane != nil && !settled
        localCursor = plane?.nativeCursor(at: settled ? pointer.location : nil) ?? .arrow
        window?.invalidateCursorRects(for: self)
    }
    func releasePointer() {
        if let (x, y) = pointer.location {
            for action in pointer.release() { dispatchPointer(action, x, y) }
        }
        wheel = SnowWheel()
    }
    private var wheel = SnowWheel()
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
        if captured && action == "move" {
            if let (x, y) = motion.sample(event.deltaX, event.deltaY) { tablet?.submit("relative", x, y) }
            return
        }
        // Games park the guest pointer at the center while reading deltas.
        let p = captured ? NSPoint(x: screen.midX, y: screen.midY) : convert(event.locationInWindow, from: nil)
        guard let (x, y) = pointer.sample(action, at: p, in: screen) else { return }
        lastInput = Date()
        dispatchPointer(action, x, y)
    }
    private func dispatchPointer(_ action: String, _ x: Int, _ y: Int) {
        if let tablet { tablet.submit(action, x, y); return }
        send("\(action) \(x) \(y)")
    }
    override func mouseMoved(with event: NSEvent) { point(event, "move") }
    override func mouseDragged(with event: NSEvent) { point(event, "move") }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { !installer }
    override func mouseDown(with event: NSEvent) {
        cancelPaste()
        window?.makeFirstResponder(self)
        point(event, "down")
    }
    override func mouseUp(with event: NSEvent) { point(event, "up") }
    override func rightMouseDown(with event: NSEvent) {
        cancelPaste()
        window?.makeFirstResponder(self)
        point(event, "rightdown")
    }
    override func rightMouseDragged(with event: NSEvent) { point(event, "move") }
    override func rightMouseUp(with event: NSEvent) { point(event, "rightup") }
    override func scrollWheel(with event: NSEvent) {
        guard screen.contains(convert(event.locationInWindow, from: nil)) else { return }
        let steps = wheel.sample(event.scrollingDeltaY, precise: event.hasPreciseScrollingDeltas,
                                 at: event.timestamp)
        for _ in 0..<abs(steps) {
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
        53:"esc", 76:"kp_enter", 115:"home", 116:"pgup", 117:"delete", 119:"end", 121:"pgdn", 123:"left", 124:"right", 125:"down", 126:"up"
    ]
    override func keyDown(with event: NSEvent) {
        if handleKeypadShortcut(event) { return }
        if typing != nil || pendingPaste != nil {
            cancelPaste()
            if event.keyCode == 53 { return }
        }
        guard !installer, event.modifierFlags.intersection([.control, .option, .command]).isEmpty,
              let code = Self.codes[event.keyCode] else { return }
        if captured {
            guard !event.isARepeat else { return }
            if let line = gameKeys.event("shift", down: event.modifierFlags.contains(.shift)) { send(line) }
            if let line = gameKeys.event(code, down: true) { send(line) }
            return
        }
        let caps = event.modifierFlags.contains(.capsLock) && code.count == 1 && code.first!.isLetter
        let shifted = event.modifierFlags.contains(.shift) != caps
        send(shifted ? "key shift \(code)" : "key \(code)")
    }
    override func keyUp(with event: NSEvent) {
        if let code = Self.codes[event.keyCode], let line = gameKeys.event(code, down: false) { send(line) }
    }
}

final class CloseGuard: NSObject, NSWindowDelegate {
    func windowDidResignKey(_ notification: Notification) {
        let view = (notification.object as? NSWindow)?.contentView as? GuestView
        view?.endCapture()
        view?.cancelPaste()
        view?.releasePointer()
    }
    func windowWillClose(_ notification: Notification) { exit(0) }
    func windowShouldClose(_ sender: NSWindow) -> Bool {
        (sender.contentView as? GuestView)?.endCapture()
        let prompt = NSAlert()
        prompt.messageText = "Power off the virtual Mac?"
        let env = ProcessInfo.processInfo.environment
        prompt.informativeText = env["PT_SNAPSHOT"] == "1" && env["PT_SAVE_CHANGES"] != "1"
            ? "Closing discards all changes in this temporary session."
            : "Closing now interrupts disk writes. Shut down from the guest first if possible."
        prompt.addButton(withTitle: "Keep Running")
        prompt.addButton(withTitle: "Power Off")
        return prompt.runModal() == .alertSecondButtonReturn
    }
}

#if PT_INTERACTION_TEST
InteractionProbe(CommandLine.arguments).run()
#else
if !(2...5).contains(CommandLine.arguments.count) { exit(2) }
if CommandLine.arguments[1] == "--pointer-test" {
    precondition(GuestView.pasteKeys("Aa 0!_:/\\\r\n") == ["shift a","a","spc","0","shift 1","shift minus","shift semicolon","slash","backslash"])
    precondition(GuestView.pasteKeys(String((32...126).map { Character(UnicodeScalar($0)!) }))?.count == 95)
    for bad in ["", "a\nb", "a\tb", "a☃", String(repeating: "a", count: 257)] {
        precondition(GuestView.pasteKeys(bad) == nil)
    }
    precondition(GuestView.codes[36] == "ret" && GuestView.codes[76] == "kp_enter")
    let rect = NSRect(x: 20, y: 10, width: 800, height: 600)
    let center = NSPoint(x: 420, y: 310)
    var motion = GameMotion()
    precondition(motion.sample(0.5, -0.5) == nil)
    precondition(motion.sample(0.75, -0.75)! == (1, -1))
    precondition(motion.sample(-256.25, 256.25)! == (-256, 256))
    precondition(motion.sample(50000, -50000)! == (32767, -32768))
    var keys = GameKeys()
    precondition(keys.event("shift", down: true) == "press shift")
    precondition(keys.event("w", down: true) == "press w")
    precondition(keys.event("w", down: true) == nil)
    precondition(keys.event("shift", down: false) == "release shift")
    precondition(keys.event("shift", down: true) == "press shift")
    precondition(keys.release() == ["release shift", "release w"])
    precondition(keys.event("w", down: false) == nil && keys.release().isEmpty)
    var wheel = SnowWheel()
    precondition(wheel.sample(.nan, precise: true, at: 0) == 0)
    precondition(wheel.sample(0.5, precise: false, at: 0) == 0)
    precondition(wheel.sample(0.5, precise: false, at: 0) == 1)
    precondition(wheel.sample(-12, precise: true, at: 1) == 0)
    precondition(wheel.sample(-12, precise: true, at: 1.1) == -1)
    var input = SnowPointer()
    precondition(input.sample("down", at: .zero, in: rect) == nil)
    precondition(input.sample("move", at: center, in: rect)! == (16383, 16383))
    precondition(input.sample("move", at: center, in: rect) == nil)
    for action in ["wheelup", "wheeldown", "down", "rightdown"] {
        precondition(input.sample(action, at: center, in: rect) != nil)
    }
    let edge = NSPoint(x: -100, y: 900)
    precondition(input.sample("move", at: edge, in: rect)! == (2457, 2457))
    precondition(input.sample("up", at: edge, in: rect)! == (2457, 2457))
    precondition(input.release() == ["rightup"])
    precondition(input.sample("rightup", at: center, in: rect) == nil)

    let file = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    let fd = open(file.path, O_RDWR | O_CREAT | O_EXCL, 0o600)
    let size = LiveScanout.desktopSize + LiveScanout.cursorBytes
    guard fd >= 0, unlink(file.path) == 0, ftruncate(fd, off_t(size)) == 0,
          let live = LiveScanout(fd),
          let base = mmap(nil, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), base != MAP_FAILED else { exit(1) }
    let header = base.assumingMemoryBound(to: Int32.self)
    header[1] = (64 << 16) | 64
    header[2] = -4
    header[3] = -4
    base.storeBytes(of: UInt32.max, toByteOffset: LiveScanout.desktopSize + 4 * 256 + 16, as: UInt32.self)
    header[0] = 1
    precondition(live.snapshot(waitingForVideo: true) == nil && header[0] == 0)
    header[1024] = 1
    header[0] = 1
    precondition(live.snapshot(skipUnchanged: true, waitingForVideo: true) != nil && header[0] == 0)
    precondition(live.pointer?.hotspot(at: (2457, 2457)) == NSPoint(x: 4, y: 4))
    let cursor = live.pointer!.nativeCursor(at: (2457, 2457))
    precondition(cursor.hotSpot == NSPoint(x: 4, y: 4))
    header[2] = 123
    header[0] = 1
    precondition(live.snapshot(skipUnchanged: true) == nil && live.pointer?.left == 123 && header[0] == 0)
    header[1] = 0
    header[1024] = 321
    header[0] = 1
    precondition(live.snapshot(skipUnchanged: true) != nil && live.pointer == nil)
    header[1] = (65 << 16) | 64
    header[0] = 1
    precondition(live.snapshot() != nil && live.pointer == nil)
    header[4] = 800
    header[5] = 600
    header[0] = 1
    let game = live.snapshot(skipUnchanged: true)
    precondition(game?.width == 800 && game?.height == 600 && game?.bytesPerRow == 3200)
    header[4] = Int32.max
    header[0] = 1
    precondition(live.snapshot() == nil && header[0] == 0)
    header[4] = 0
    header[5] = 0
    header[0] = 1
    precondition(live.snapshot(skipUnchanged: true)?.width == LiveScanout.dimensions.width)
    munmap(base, size)
    close(fd)
    print("PASS: native cursor, held keys, fast motion, drag release, letterboxing and vertical scrolling")
    exit(0)
}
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
if CommandLine.arguments[1] == "--exchange-test" {
    let board = NSPasteboard.withUniqueName()
    let test = GuestView()
    test.clipboard = board
    test.installer = true
    let disk = URL(fileURLWithPath: "/tmp/Snow Leopard.DMG") as NSURL
    let file = URL(fileURLWithPath: "/tmp/example.txt") as NSURL
    precondition(board.writeObjects([disk]) && test.files(board).count == 1)
    board.clearContents()
    precondition(board.writeObjects([file]) && test.files(board).isEmpty)
    board.clearContents()
    precondition(board.writeObjects([disk, file]) && test.files(board).isEmpty)
    test.installer = false
    precondition(test.files(board).count == 2)
    precondition(test.copiedFiles(board).map { $0.lastPathComponent } == ["Snow Leopard.DMG", "example.txt"])
    board.clearContents()
    board.setString("file:///tmp/example.txt", forType: .string)
    precondition(test.copiedFiles(board).isEmpty)
    let message = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    let data = try JSONEncoder().encode(["copy", "Snow ☃"])
    test.clipboardVersion = board.changeCount
    try data.write(to: message)
    test.receive(message)
    precondition(board.string(forType: .string) == "Snow ☃")
    test.clipboardVersion = board.changeCount
    board.clearContents()
    board.setString("newer", forType: .string)
    try data.write(to: message)
    test.receive(message)
    precondition(board.string(forType: .string) == "newer")
    board.releaseGlobally()
    print("PASS: installer and runtime file URLs, UTF-8 and stale clipboard protection")
    exit(0)
}
let app = NSApplication.shared
app.setActivationPolicy(.regular)
var initialSize = NSSize(width: 800, height: 600)
if CommandLine.arguments[1] != "--choose", ProcessInfo.processInfo.environment["PT_LAUNCHER"] == "1",
   let screen = NSScreen.main?.visibleFrame {
    let width = CGFloat(LiveScanout.dimensions.width), height = CGFloat(LiveScanout.dimensions.height)
    let frame = NSWindow.frameRect(forContentRect: NSRect(x: 0, y: 0, width: width, height: height),
                                   styleMask: [.titled, .closable, .miniaturizable, .resizable])
    let scale = min(1, screen.width / frame.width, (screen.height - (frame.height - height)) / height)
    initialSize = NSSize(width: width * scale, height: height * scale)
}
let window = NSWindow(contentRect: NSRect(origin: .zero, size: initialSize),
                      styleMask: [.titled, .closable, .miniaturizable, .resizable],
                      backing: .buffered, defer: false)
window.title = "Ptolemy • Snow Leopard"
window.isReleasedWhenClosed = false
let closeGuard = CloseGuard()
if CommandLine.arguments[1] != "--choose", ["PT_TARGET", "PT_NEW_DISK_GIB"].contains(where: { !(ProcessInfo.processInfo.environment[$0] ?? "").isEmpty }) {
    window.delegate = closeGuard
}
window.contentMinSize = NSSize(width: 320, height: 240)
let view = GuestView()
window.contentView = view
view.registerForDraggedTypes([.fileURL])
window.acceptsMouseMovedEvents = true
if CommandLine.arguments[1] != "--choose" {
    window.collectionBehavior.insert(.fullScreenPrimary)
    if ProcessInfo.processInfo.environment["PT_LAUNCHER"] == "1" {
        window.contentAspectRatio = NSSize(width: LiveScanout.dimensions.width, height: LiveScanout.dimensions.height)
    }
}
window.center()
window.makeKeyAndOrderFront(nil)
window.makeFirstResponder(view)
if CommandLine.arguments[1] != "--choose", ProcessInfo.processInfo.environment["PT_SNOW_FULLSCREEN"] == "1" {
    DispatchQueue.main.async { window.toggleFullScreen(nil) }
}
app.activate(ignoringOtherApps: true)
if CommandLine.arguments[1] == "--choose" {
    view.installer = true
    window.styleMask = [.titled, .closable, .miniaturizable]
    window.contentMinSize = NSSize(width: 500, height: 180)
    window.setContentSize(NSSize(width: 500, height: 180))
    window.center()
    let label = NSTextField(labelWithString: "Drop a Snow Leopard installer image here")
    label.textColor = .white
    label.frame = NSRect(x: 30, y: 108, width: 440, height: 30)
    label.alignment = .center
    view.addSubview(label)
    let button = NSButton(title: "Choose Installer…", target: view, action: #selector(GuestView.browse))
    button.frame = NSRect(x: 145, y: 45, width: 210, height: 35)
    view.addSubview(button)
    Timer.scheduledTimer(withTimeInterval: 0.2, repeats: true) { _ in
        if !window.isVisible && !window.isMiniaturized { exit(1) }
    }
    app.run()
    exit(1)
}
if CommandLine.arguments.count >= 4 {
    guard let fd = Int32(CommandLine.arguments[3]), fd > 2 else { exit(2) }
    view.tablet = TabletPipe(fd)
}
if let id = ProcessInfo.processInfo.environment["PT_SNOW_WINDOW"] {
    _ = DistributedNotificationCenter.default().addObserver(
        forName: Notification.Name("org.ptolemy.showSnow"), object: id, queue: .main
    ) { _ in
        if window.isMiniaturized { window.deminiaturize(nil) }
        window.makeKeyAndOrderFront(nil)
        app.activate(ignoringOtherApps: true)
    }
}
let parent = getppid()
let liveScanout = CommandLine.arguments.count >= 3 ? Int32(CommandLine.arguments[2]).flatMap { LiveScanout($0) } : nil
if CommandLine.arguments.count >= 3 && liveScanout == nil {
    fputs("Could not open shared display\n", stderr)
    exit(1)
}
let direct = ProcessInfo.processInfo.environment["PT_VIDEO"] == "ramfb"
var shared: SharedFrame?
let requestMetal = ProcessInfo.processInfo.environment["PT_METAL"].map { $0 == "1" } ?? (direct || liveScanout != nil)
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
// With verbose boot disabled the firmware hands us a black raster until
// WindowServer wakes up. Only cover black, never an error or a login screen.
var startup: NSStackView?
if liveScanout != nil && ProcessInfo.processInfo.environment["PT_SNOW_QUIET"] == "1" {
    let spinner = NSProgressIndicator()
    spinner.style = .spinning
    spinner.controlSize = .regular
    spinner.appearance = NSAppearance(named: .darkAqua)
    spinner.sizeToFit()
    let label = NSTextField(labelWithString: "Starting Snow Leopard…")
    label.font = .systemFont(ofSize: 15, weight: .medium)
    label.textColor = .white
    let stack = NSStackView(views: [spinner, label])
    stack.orientation = .vertical
    stack.alignment = .centerX
    stack.spacing = 14
    stack.translatesAutoresizingMaskIntoConstraints = false
    view.addSubview(stack)
    NSLayoutConstraint.activate([stack.centerXAnchor.constraint(equalTo: view.centerXAnchor),
                                 stack.centerYAnchor.constraint(equalTo: view.centerYAnchor)])
    spinner.startAnimation(nil)
    startup = stack
}
var lastBounds = NSRect.zero
var lastScale: CGFloat = 0
func nextFrame() -> CGImage? {
    if let liveScanout {
        let stable = view.bounds == lastBounds && window.backingScaleFactor == lastScale
        let frame = liveScanout.snapshot(skipUnchanged: (stable || startup != nil) && GLOverlay.path == nil,
                                         waitingForVideo: startup != nil)
        if frame != nil {
            startup?.removeFromSuperview()
            startup = nil
        }
        view.updatePointer(liveScanout.pointer)
        if frame != nil && !stable {
            lastBounds = view.bounds
            lastScale = window.backingScaleFactor
            window.invalidateCursorRects(for: view)
        }
        return frame
    }
    if direct {
        if shared == nil { shared = SharedFrame(url.deletingLastPathComponent()) }
        if let source = shared { return source.snapshot() }
    }
    guard let data = try? Data(contentsOf: url) else { return nil }
    try? FileManager.default.removeItem(at: url)
    return frame(data)
}
let exchangeURL = url.deletingLastPathComponent().appendingPathComponent("exchange.json")
func presentFrame() {
    guard !window.isMiniaturized else { lastBounds = .zero; return }
    if view.messageUntil != .distantPast && view.messageUntil < Date() { lastBounds = .zero }
    guard let desktop = nextFrame() else { return }
    let image = GLOverlay.compose(desktop, gpu: metal?.overlay) ?? desktop
    if view.messageUntil < Date() && (view.messageUntil != .distantPast || view.image?.width != image.width || view.image?.height != image.height) {
        view.messageUntil = .distantPast
        window.title = "Ptolemy • Snow Leopard • \(image.width)×\(image.height)" +
            (view.captured ? " • Mouse captured (⌃⌘Esc to release)" : "")
    }
    let modeChanged = view.image?.width != image.width || view.image?.height != image.height
    view.image = image
    if modeChanged {
        view.endCapture()
        view.releasePointer()
        // Follow game mode changes on subsequent window resizes without
        // forcing a new frame size or moving the user's window.
        if ProcessInfo.processInfo.environment["PT_LAUNCHER"] == "1" {
            window.contentAspectRatio = NSSize(width: image.width, height: image.height)
        }
        window.invalidateCursorRects(for: view)
        view.needsDisplay = true
    }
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
// The native display wakes on publication. Retain a slow timer for
// housekeeping, missed notifications, and returning from minimization.
let wakeup = FrameWakeup(CommandLine.arguments, action: presentFrame)
let interval = wakeup != nil && GLOverlay.path == nil ? 0.1 : liveScanout != nil ? 1.0/60 : direct ? 1.0/30 : 0.05
let frameTimer = Timer(timeInterval: interval, repeats: true) { _ in
    if getppid() != parent || (!window.isVisible && !window.isMiniaturized) { exit(0) }
    view.receive(exchangeURL)
    presentFrame()
}
RunLoop.main.add(frameTimer, forMode: .common)
app.run()
#endif
