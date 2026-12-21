// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

#if SNOW_PRIMARY
// Exercise the same copy path as the menu without changing the machine list.
if CommandLine.arguments.dropFirst().first == "--grow-snow-copy" {
    do {
        let args = CommandLine.arguments
        guard args.count == 4, let size = Int(args[3]) else {
            throw InstallError("Usage: --grow-snow-copy disk.qcow2 largerSizeGB")
        }
        print(try SnowLibrary.growCopy(URL(fileURLWithPath: args[2]), to: size).path)
        exit(0)
    } catch {
        fputs("Disk growth failed: \(error)\n", stderr)
        exit(1)
    }
}
#endif

if CommandLine.arguments.dropFirst().first == "--check-native-desktop" {
    do {
        guard let disk = NativeSnow.disk else { throw InstallError("Choose a native Snow Leopard disk first.") }
        let viewer = try NativeSnow.process(disk: disk, folder: NativeSnow.media, key: NativeSnow.smc, check: true)
        try viewer.run()
        viewer.waitUntilExit()
        exit(viewer.terminationStatus)
    } catch {
        fputs("Native boot failed: \(error)\n", stderr)
        exit(1)
    }
}

if CommandLine.arguments.contains("--self-test") {
    do { try productSelfTest() } catch {
        fputs("Product check failed: \(error)\n", stderr)
        exit(1)
    }
} else if let i = CommandLine.arguments.firstIndex(of: "--snapshot"), i + 1 < CommandLine.arguments.count {
    do { try productSnapshot(CommandLine.arguments[i + 1]) } catch {
        fputs("Snapshots failed: \(error)\n", stderr)
        exit(1)
    }
} else if let i = CommandLine.arguments.firstIndex(of: "--update-tools"), i + 1 < CommandLine.arguments.count {
    /* The window's silent Tools update for one stopped machine folder (tests; also by hand). */
    do {
        let folder = URL(fileURLWithPath: CommandLine.arguments[i + 1])
        let lease = try ProductLock(folder)
        defer { withExtendedLifetime(lease) {} }
        var item = try Installation.load(folder)
        let changed = try updateTools(folder, &item, ProductResources(root: Bundle.main.resourceURL!))
        print(changed ? "Ptolemy Tools put on the disk; the guest installs them at its next login" : "Ptolemy Tools already current")
    } catch {
        fputs("Tools update failed: \(error)\n", stderr)
        exit(1)
    }
} else if let i = CommandLine.arguments.firstIndex(of: "--native-journal"), i + 1 < CommandLine.arguments.count {
    /* nativeJournal for one stopped machine folder (tests; also by hand). */
    do {
        let folder = URL(fileURLWithPath: CommandLine.arguments[i + 1])
        let lease = try ProductLock(folder)
        defer { withExtendedLifetime(lease) {} }
        let disk = folder.appendingPathComponent("Tiger.sparsebundle")
        try ImageMount.requireDetached(disk)
        let changed = try nativeJournal(disk)
        print(changed ? "The journal header was little-endian: written back big-endian" : "The journal header needs no change")
    } catch {
        fputs("Journal check failed: \(error)\n", stderr)
        exit(1)
    }
} else {
    PtolemyApp.main()
}
