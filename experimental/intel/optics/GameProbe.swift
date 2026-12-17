// SPDX-License-Identifier: GPL-2.0-or-later
// Developer build only. Count changed guest rasters, not game engine frames.
import Foundation
import ImageIO
import CoreGraphics

final class GameProbe {
    static let shared = GameProbe()
    private let root: URL
    private let mode: String
    private let output: FileHandle
    private var started: Double?
    private var finished = false
    private var nextShot = 0.0
    private let writer = DispatchQueue(label: "pt.game.images", qos: .utility)
    private let slot = DispatchSemaphore(value: 1)

    private init() {
        let env = ProcessInfo.processInfo.environment
        guard let path = env["PT_GAME_OUTPUT"], let size = env["PT_GAME_MODE"] else { exit(2) }
        root = URL(fileURLWithPath: path, isDirectory: true)
        mode = size
        let file = root.appendingPathComponent("scanout.tsv")
        guard FileManager.default.createFile(atPath: file.path, contents: nil),
              let handle = try? FileHandle(forWritingTo: file) else { exit(2) }
        output = handle
    }

    private func mark(_ event: String, _ ms: Int) {
        output.write(Data("\(event)\t\(ms)\n".utf8))
        if event != "frame" {
            let from = root.appendingPathComponent("draws.log")
            let to = root.appendingPathComponent(event + ".log")
            // The renderer rewrites a small snapshot every 256 draws.
            // The report rejects missing or incomplete snapshots.
            do { try Data(contentsOf: from).write(to: to, options: .atomic) }
            catch { fputs("Game probe could not sample \(event) draw counters\n", stderr) }
        }
    }

    func observe(_ image: CGImage) {
        guard !finished else { return }
        let now = ProcessInfo.processInfo.systemUptime
        let size = "\(image.width)x\(image.height)"
        guard size == mode else {
            if let start = started {
                fputs("TEST native image \(size)\n", stderr)
                finished = true
                mark("end", Int((now - start) * 1000))
            }
            return
        }
        if started == nil {
            fputs("TEST native image \(size)\n", stderr)
            started = now
            mark("start", 0)
        }
        let elapsed = now - started!
        let ms = Int(elapsed * 1000)
        mark("frame", ms)
        // Cap captures and never queue a backlog on a slow volume.
        guard elapsed >= nextShot, elapsed < 600, slot.wait(timeout: .now()) == .success else { return }
        nextShot = elapsed + 5
        let file = root.appendingPathComponent("guest-\(ms).png")
        writer.async { [slot] in
            defer { slot.signal() }
            guard let target = CGImageDestinationCreateWithURL(file as CFURL, "public.png" as CFString, 1, nil) else { return }
            CGImageDestinationAddImage(target, image, nil)
            if !CGImageDestinationFinalize(target) { fputs("Game probe image write failed\n", stderr) }
        }
    }
}
