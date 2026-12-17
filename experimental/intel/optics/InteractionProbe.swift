// Offline, disposable 10.6 desktop only. Measure the guest raster before
// presentation. Never start AppKit or send events to the host desktop.
import Foundation
import CoreGraphics

final class InteractionProbe {
    private let result: URL
    private let display: LiveScanout
    private let tablet: TabletPipe
    private var timer: Timer?
    private var wakeup: FrameWakeup?
    private var readyAt: Double?
    private var sent: Double?
    private var due = Double.infinity
    private var open = false
    private var times = [Double]()
    private let motion = ProcessInfo.processInfo.environment["PT_INTERACTION_MOTION"] == "1"
    private var input = SnowPointer()
    private var positions = Set<Int>()
    private var sweeping = false
    private let start = ProcessInfo.processInfo.systemUptime
    private func report(_ text: String) { fputs("INTERACTION " + text + "\n", stderr) }

    init(_ args: [String]) {
        let env = ProcessInfo.processInfo.environment
        guard args.count >= 4, env["PT_SNAPSHOT"] == "1", env["PT_NETWORK"] == "none",
              env["PT_OBSERVE_SECONDS"] != nil, env["PT_TARGET"] != nil,
              let fd = Int32(args[2]), let scan = LiveScanout(fd), let pointer = Int32(args[3]) else { exit(2) }
        result = URL(fileURLWithPath: args[1]).deletingLastPathComponent().appendingPathComponent("interaction.ok")
        display = scan
        tablet = TabletPipe(pointer)
    }

    // The stock wallpaper is dark behind the Apple menu. Sample the empty
    // right margin of the menu across multiple rows, away from menu text.
    private func detect(_ image: CGImage) -> (bar: Bool, open: Bool) {
        guard let bytes = image.dataProvider?.data, let p = CFDataGetBytePtr(bytes) else { exit(2) }
        func light(_ x: Int, _ y: Int) -> Bool {
            let i = y * image.bytesPerRow + 4 * x
            return p[i] > 170 && p[i+1] > 170 && p[i+2] > 170
        }
        let bar = light(420, 8) && light(450, 10) && !light(420, 46) && !light(450, 46)
        let rows = stride(from: 36, through: 268, by: 16)
        return (bar, rows.filter { light(222, $0) }.count >= 12)
    }

    func readFrame() {
        let frame = display.snapshot(skipUnchanged: true)
        // Cursor-only updates can leave the desktop unchanged.
        if sweeping, let cursor = display.pointer, (60...790).contains(cursor.left) {
            positions.insert(cursor.left)
        }
        guard let frame else { return }
        let now = ProcessInfo.processInfo.systemUptime
        let state = detect(frame)
        if readyAt == nil && state.bar && !state.open && display.pointer != nil {
            readyAt = now
            due = now + 5
            report("menu bar at \(now - start)s")
        }
        if let sent, state.bar && state.open != open {
            if motion && state.open {
                guard positions.count >= 6, let p = display.pointer,
                      abs(p.left - 22) <= 3, abs(p.top - 6) <= 3 else {
                    report("FAIL tracking or click position after \(positions.count) intermediate positions")
                    exit(1)
                }
                report("sweep \(positions.count) intermediate positions, arrived at \(p.left),\(p.top)")
                sweeping = false
                positions.removeAll(keepingCapacity: true)
            }
            open = state.open
            let ms = (now - sent) * 1000
            times.append(ms)
            report("\(times.count) \(open ? "open" : "close") \(String(format: "%.2f", ms)) ms")
            self.sent = nil
            due = now + 0.65 + 0.013 * Double(times.count % 5)
            if times.count == 32 {
                do { try Data("32".utf8).write(to: result, options: .atomic) }
                catch { report("FAIL could not save result"); exit(1) }
                report("PASS 16 open/close pairs")
            }
        }
    }

    private func point(_ action: String, remaining: CGFloat = 0) {
        // Use the same bottom-left view coordinates and tablet mapping as the window.
        let rect = CGRect(x: 0, y: 0, width: LiveScanout.dimensions.width, height: LiveScanout.dimensions.height)
        let p = CGPoint(x: 27 + 773 * remaining, y: rect.height - 10 - 490 * remaining)
        guard let (x, y) = input.sample(action, at: p, in: rect) else { return }
        tablet.submit(action, x, y)
    }

    private func step() {
        let now = ProcessInfo.processInfo.systemUptime
        if let sent, now - sent > 4 { report("FAIL timeout after \(times.count) transitions"); exit(1) }
        guard sent == nil, times.count < 32 else { return }
        if motion && !open && now >= due - 0.36 && now < due {
            sweeping = true
            point("move", remaining: (due - now) / 0.36)
        }
        guard now >= due else { return }
        // Click the Apple icon to both open and dismiss the menu.
        sent = now
        if motion || LiveScanout.dimensions.width != 1024 {
            point("down")
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.020) { self.point("up") }
            return
        }
        tablet.submit("down", 3188, 2840)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.065) { self.tablet.submit("up", 3188, 2840) }
    }

    func run() -> Never {
        wakeup = FrameWakeup(CommandLine.arguments) { self.readFrame() }
        report(wakeup == nil ? "polling" : "notifications")
        timer = Timer.scheduledTimer(withTimeInterval: motion ? 1.0/120 : 1.0/60, repeats: true) { _ in
            if self.wakeup == nil { self.readFrame() }
            self.step()
        }
        RunLoop.main.run()
        exit(1)
    }
}
