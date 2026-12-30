// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import UniformTypeIdentifiers

/* The machines are always listed; the selected one has one large button whose words say what it does now (Start Tiger, Show Tiger's Window,
 * Continue Installation, Finish Setup); a new machine is made in its own sheet. The window, its look and the sheets: Launcher.swift. */
final class PtolemyApp: NSObject, NSApplicationDelegate, NSWindowDelegate, NSDraggingDestination, NSUserInterfaceValidations,
    NSMenuDelegate
{
    private var window: NSWindow!, library: ProductLibrary!, ui: MainWindow!, form: NewMachineForm?, bare: BareMachineForm?
    private var urls = [URL](), items = [Installation?](), index = 0, installer: URL?, identity: InstallerIdentity?,
        message = ""
    private var pendingPackage: URL?
    private var busy = false, quitting = false, running: URL?, started: Date?
    private let lock = NSLock()
    private var process: Process?, cancelled = false
    private var resources: ProductResources { ProductResources(root: Bundle.main.resourceURL!) }
    func applicationDidFinishLaunching(_ n: Notification) {
        if let chosen = PtolemyApp.machinesFolderChosen, !directoryExists(chosen) {  // its disk is not connected
            let a = NSAlert()
            a.messageText = PT("The machines folder is not available")
            a.informativeText = PT("%@\n\nConnect the disk it is on and open Ptolemy again, or use the default folder.", chosen.path)
            a.addButton(withTitle: PT("Quit"))
            a.addButton(withTitle: PT("Use the Default Folder"))
            if a.runModal() == .alertFirstButtonReturn {
                NSApp.terminate(nil)
                return
            }
            UserDefaults.standard.removeObject(forKey: "MachinesFolder")
        }
        do { library = try ProductLibrary(root: PtolemyApp.machinesFolderChosen) } catch {
            NSAlert(error: error).runModal()
            NSApp.terminate(nil)
            return
        }
        NSApp.setActivationPolicy(.regular)
        ui = MainWindow(target: self)
        window = ui.window
        window.delegate = self
        window.center()
        window.setFrameAutosaveName("PtolemyLauncher")
        ui.sidebar.selected = { [weak self] i in self?.select(i) }
        ui.sidebar.moved = { [weak self] from, to in self?.move(from, to) }
        NSApp.mainMenu = mainMenu(target: self)
        /* A second display connected: say how a machine goes on it. */
        var displays = NSScreen.screens.count
        NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification, object: nil, queue: .main) {
            [weak self] _ in
            defer { displays = NSScreen.screens.count }
            guard NSScreen.screens.count > displays, let name = NSScreen.screens.last?.localizedName else { return }
            self?.state(PT("%@ connected: a machine shows on it when its Settings say so (Show On).", name))
        }
        _ = Timer.scheduledTimer(withTimeInterval: 30, repeats: true) { [weak self] _ in self?.updateCard() }
        reload()
        if NativeSnow.available, snowDisk != nil { index = urls.count + activeSnow; refresh() }
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        if let url = pendingPackage {
            pendingPackage = nil
            revealPackage(url)
        }
    }
    // Finder may deliver open documents before applicationDidFinishLaunching.
    // Select one known machine. Starting, importing and changing libraries remain explicit actions.
    func application(_ app: NSApplication, open documents: [URL]) {
        guard let url = documents.first(where: { $0.isFileURL && $0.pathExtension == "ptolemy" }) else { return }
        guard window != nil else { pendingPackage = url; return }
        window.makeKeyAndOrderFront(nil)
        guard window.attachedSheet == nil, !quitting else { return }
        if !busy { reload() }
        revealPackage(url)
    }
    private func revealPackage(_ url: URL) {
        guard let i = ProductLibrary.packageIndex(url, in: urls) else {
            let key = url.deletingLastPathComponent().standardizedFileURL.path == library.root.path
                ? "This machine’s settings could not be read." : "Installation is outside this library"
            show(InstallError(Bundle.main.localizedString(forKey: key, value: key, table: nil)))
            return
        }
        index = i
        message = ""
        refresh()
    }
    private var snowDisk: URL? { NativeSnow.disk }
    /* The Snow Leopard machines follow the PowerPC ones in the list. The NativeSnow settings are those of the active
     * one: the machine that runs, or else the one last selected. */
    #if SNOW_PRIMARY
    private var snowMachines = [SnowMachine]()
    private var liveSnow: String?  // the running machine's id
    private var activeSnow: Int { SnowLibrary.active(snowMachines, in: .standard) }
    private var snowCount: Int { snowMachines.count }
    private var chosenSnow: Int? { index >= urls.count && index - urls.count < snowMachines.count ? index - urls.count : nil }
    /* A setting changed through the Machine menu or a start: keep it with the active machine. */
    private func captureSnow() {
        guard snowMachines.indices.contains(activeSnow) else { return }
        SnowLibrary.capture(&snowMachines[activeSnow], from: .standard)
        SnowLibrary.save(snowMachines, to: .standard)
    }
    private func activateSnow(_ at: Int) {
        guard intel == nil, snowMachines.indices.contains(at) else { return }
        SnowLibrary.activate(snowMachines[at], in: .standard)
        syncSnowMenu()
    }
    private func syncSnowMenu() {
        guard let menu = NSApp.mainMenu?.item(withTitle: PT("Machine"))?.submenu else { return }
        func walk(_ items: [NSMenuItem]) {
            for item in items {
                switch item.action {
                case #selector(toggleSnowChanges(_:)): item.state = NativeSnow.keepChanges ? .on : .off
                case #selector(toggleSharing(_:)): item.state = NativeSnow.sharing ? .on : .off
                case #selector(toggleSnowAudio(_:)): item.state = NativeSnow.adaptiveAudio ? .on : .off
                case #selector(chooseSnowPanel(_:)): item.state = item.representedObject as? String == NativeSnow.preference ? .on : .off
                case #selector(chooseSnowProcessors(_:)): item.state = item.tag == NativeSnow.processors ? .on : .off
                default: break
                }
                if let sub = item.submenu { walk(sub.items) }
            }
        }
        walk(menu.items)
    }
    #else
    private var snowCount: Int { 0 }
    private var activeSnow: Int { 0 }
    #endif
    private var onSnow: Bool { index >= urls.count && index < urls.count + snowCount }
    private func reload() {
        #if SNOW_PRIMARY
        snowMachines = SnowLibrary.load(from: .standard)
        #endif
        do {
            let order = UserDefaults.standard.stringArray(forKey: "MachineOrder") ?? []
            urls = try library.list().sorted {  // as the user arranged them; machines not arranged yet go last
                (order.firstIndex(of: $0.lastPathComponent) ?? .max) < (order.firstIndex(of: $1.lastPathComponent) ?? .max)
            }
            items = urls.map { try? Installation.load($0) }
        } catch { show(error) }
        if index >= urls.count + snowCount || index < 0 { index = max(0, urls.count - 1) }
        refresh()
    }
    /* A machine dragged in the list from row `from` to the gap before row `to`; the order is kept for the next start. */
    private func move(_ from: Int, _ to: Int) {
        guard !busy, to >= 0 else { return }
        #if SNOW_PRIMARY
        if from >= urls.count {
            let source = from - urls.count, gap = to - urls.count
            guard snowMachines.indices.contains(source), (0...snowMachines.count).contains(gap) else { return }
            let selectedID = chosenSnow.map { snowMachines[$0].id }
            let moved = snowMachines.remove(at: source)
            snowMachines.insert(moved, at: gap > source ? gap - 1 : gap)
            SnowLibrary.save(snowMachines, to: .standard)
            if let id = selectedID, let pos = snowMachines.firstIndex(where: { $0.id == id }) { index = urls.count + pos }
            refresh()
            return
        }
        #endif
        guard urls.indices.contains(from), to <= urls.count else { return }
        let chosen = selected
        let at = to > from ? to - 1 : to
        urls.insert(urls.remove(at: from), at: at)
        items.insert(items.remove(at: from), at: at)
        UserDefaults.standard.set(urls.map { $0.lastPathComponent }, forKey: "MachineOrder")
        index = chosen.flatMap { urls.firstIndex(of: $0) } ?? at
        refresh()
    }
    private func refresh() {
        guard ui != nil else { return }
        var rows = urls.indices.map { i -> RowModel in
                let item = items[i]
                let live = running == urls[i]
                let state =
                    live
                    ? PT("Running")
                    : item?.phase == .ready
                        ? PT("Stopped") : item?.phase == .toolsPending ? PT("Setup: step 2 of 3") : PT("Installing: step 1 of 3")
                return RowModel(
                    guest: item.map { Guest($0.installerIdentity) }, name: item?.name ?? PT("Unreadable machine"),
                    system: item.map { Art.systemLabel($0.shownIdentity) } ?? "",
                    state: state, running: live)
            }
        #if SNOW_PRIMARY
        for machine in snowMachines {
            let live = intel != nil && liveSnow == machine.id
            rows.append(RowModel(guest: nil, name: machine.name, system: machine.diskURL?.lastPathComponent ?? "Mac OS X 10.6",
                                 state: live ? PT("Running") : machine.disk == nil ? PT("Choose a disk") : PT("Stopped"),
                                 running: live, snow: true))
        }
        #endif
        ui.sidebar.set(rows, selected: index)
        updateCard()
    }
    private func updateCard() {
        guard ui != nil else { return }
        let has = urls.indices.contains(index)
        let live = has && running == urls[index]
        let item: Installation? = has ? items[index] : nil
        var m = StageModel()
        m.busy = busy && running == nil
        m.actionsEnabled = has && !busy
        if onSnow {
            var disk = snowDisk
            m.snow = true
            m.guest = .leopard
            m.name = "Snow Leopard"
            m.system = "Mac OS X 10.6"
            m.specs = NativeSnow.specs
            var other = false  // another Snow Leopard machine is running: this one waits
            #if SNOW_PRIMARY
            if let at = chosenSnow {
                let machine = snowMachines[at]
                m.name = machine.name
                let net = SnowNetwork(rawValue: machine.network) ?? .off
                let web = SnowWeb(rawValue: machine.web ?? "") ?? .modern
                m.snowNetwork = net.title + (net == .nat ? " · " + web.title : "")
                m.snowSharing = machine.sharing ? PT("Clipboard, dropped files, sound") : PT("Sound")
                disk = machine.diskURL
                other = intel != nil && liveSnow != machine.id
                m.system = "Mac OS X 10.6" + (disk.map { " · " + $0.lastPathComponent } ?? "")
            }
            #endif
            let available = disk.map { FileManager.default.isReadableFile(atPath: $0.path) } ?? false
            let live = intel != nil && !other
            m.actionsEnabled = !busy
            m.status = live ? PT("Running") : available ? PT("Ready") : PT("Choose a disk")
            m.primary = live ? PT("Show %@’s Window", "Snow Leopard") : available ? PT("Start %@", "Snow Leopard") : PT("Choose Disk…")
            m.primaryEnabled = live || (!busy && !other)
            m.note = other ? PT("Another Snow Leopard machine is running.") : NativeSnow.note
            #if SNOW_PRIMARY
            if other {
                m.specs = "Radeon X1600 · Metal"
            } else {
                if let intel {
                    m.specs = NativeSnow.specs(for: intel.environment?["PT_XNU_SMP"] == "2" ? 2 : 1,
                                               memory: NativeSnow.memory(choice: Int(intel.environment?["PT_XNU_RAM"] ?? "") ?? 1))
                }
                if busy { m.note = message }
                else if available { m.note = NativeSnow.keepChanges ? PT("Changes are saved automatically.") : PT("Temporary session") }
            }
            #endif
        } else if let item = item {
            let minutes = started.map { Int(Date().timeIntervalSince($0) / 60) } ?? 0
            let cpu = cpus.first(where: { $0.id == item.cpu })?.name ?? item.cpu
            let card = gpuChoices(item, all: true).first(where: { $0.id == item.card })?.name ?? item.card
            let sys = item.installerIdentity.system
            m.guest = Guest(item.installerIdentity)  // the look follows the selected machine's system
            m.status =
                live
                ? (minutes < 1 ? PT("Running") : PTMinutes(minutes))
                : item.phase == .ready
                    ? PT("Ready")
                    : item.phase == .toolsPending ? PT("Setup: Ptolemy Tools are next") : PT("Installation not finished")
            m.name = item.name
            m.system = Art.systemLabel(item.shownIdentity)
            m.specs =
                PT("PowerPC %@ · %@ · %@ memory · %@ GB disk", cpu, card, item.ram >= 1024 && item.ram % 1024 == 0 ? PT("%@ GB", item.ram / 1024) : PT("%@ MB", item.ram), item.diskGiB)
            m.primary =
                live
                ? PT("Show %@’s Window", sys)
                : item.phase == .ready
                    ? PT("Start %@", sys) : item.phase == .toolsPending ? PT("Finish Setup") : PT("Continue Installation")
            m.primaryEnabled = live ? process != nil : !busy
            let bios = item.installerIdentity.bios
            m.note =
                live
                ? (bios ? PT("To stop, shut its system down, or choose Machine › Shut Down.") : PT("To stop, shut down from %@’s Apple menu.", sys))
                : busy && running != nil
                    ? PT("Another machine is running.")
                    : message.isEmpty && bios ? PT("Experimental: Ptolemy does not support systems started this way.") : message
            m.shared = bios ? PT("Nothing: no Ptolemy Tools") : m.shared
            m.network = item.networkMode.title
        } else if has {
            m.guest = .tiger
            m.status = PT("Unreadable")
            m.name = PT("Unreadable machine")
            m.specs = PT("This machine’s settings could not be read.")
            m.note = message
            m.primary = PT("Start")
            m.primaryEnabled = false
            m.actionsEnabled = false
        } else {
            m.status = PT("Welcome")
            m.name = PT("No machines yet")
            m.specs = PT("Drop a Mac OS 9, Jaguar, Panther, Tiger or Leopard install disc image onto this window, or choose New Machine…")
            m.note = message
            m.primary = PT("New Machine…")
            m.primaryEnabled = !busy
        }
        primaryEnabled = m.primaryEnabled
        NSApp.mainMenu?.item(withTitle: PT("File"))?.submenu?.items.first {
            $0.action == #selector(remove)
        }?.title = m.snow ? PT("Remove from List…") : PT("Move to Trash…")
        ui.stage.show(m)
        ui.setPrimary(m.primary, showsWindow: live || (m.snow && m.status == PT("Running")))
        NSApp.mainMenu?.item(withTitle: PT("Machine"))?.submenu?.item(at: 0)?.title = m.primary
    }
    private var primaryEnabled = true
    /* Menu commands and toolbar items are enabled as the stage's buttons are. */
    private var intel: Process?
    private var quitAfterSnow = false
    #if SNOW_PRIMARY
    @objc func setupSnow() { startSnow(snowDisk, setup: true) }
    @objc func toggleSharing(_ sender: NSMenuItem) {
        guard intel == nil, !busy else { return }
        let enabled = !NativeSnow.sharing
        if enabled {
            let alert = NSAlert()
            alert.messageText = PT("Enable Snow Leopard sharing?")
            alert.informativeText = PT("This adds a PTTOOLS volume at startup. Open PTTOOLS in Snow Leopard. For saved sessions, run Login.command once to start sharing at login. Clear.command removes it. Use Start.command for a single session.\n\nUse the viewer’s Sharing menu to send or receive plain text. Drop files and folders onto the viewer to copy them to the guest Desktop. Any guest app can read items you send.")
            alert.addButton(withTitle: PT("Enable"))
            alert.addButton(withTitle: PT("Cancel"))
            guard alert.runModal() == .alertFirstButtonReturn else { return }
        }
        UserDefaults.standard.set(enabled, forKey: NativeSnow.sharingKey)
        sender.state = enabled ? .on : .off
        captureSnow()
    }
    @objc func toggleSnowAudio(_ sender: NSMenuItem) {
        guard intel == nil, !busy else { return }
        let enabled = !NativeSnow.adaptiveAudio
        UserDefaults.standard.set(enabled, forKey: NativeSnow.audioKey)
        sender.state = enabled ? .on : .off
        captureSnow()
    }
    @objc func toggleSnowChanges(_ sender: NSMenuItem) {
        guard intel == nil else { return }
        let enabled = !NativeSnow.keepChanges
        if !enabled, let disk = snowDisk {
            do { try NativeSnow.validateTemporarySession(disk) }
            catch { show(error); return }
        }
        UserDefaults.standard.set(enabled, forKey: NativeSnow.saveKey)
        sender.state = enabled ? .on : .off
        captureSnow()
        refresh()
    }
    @objc func chooseSnowPanel(_ sender: NSMenuItem) {
        guard intel == nil, let mode = sender.representedObject as? String,
              mode == "auto" || NativeSnow.panels.contains(mode) else { return }
        UserDefaults.standard.set(mode, forKey: NativeSnow.panelKey)
        sender.menu?.items.forEach { $0.state = $0 === sender ? .on : .off }
        captureSnow()
        refresh()
    }
    @objc func chooseSnowProcessors(_ sender: NSMenuItem) {
        guard intel == nil else { return }
        UserDefaults.standard.set(NativeSnow.processors(choice: sender.tag), forKey: NativeSnow.processorsKey)
        sender.menu?.items.forEach { $0.state = $0 === sender ? .on : .off }
        captureSnow()
        refresh()
    }
    #endif
    /* Machine > Open Snow Leopard…: another machine, from a disk chosen in the setup sheet. */
    @objc func openIntel() { openSnow(nil) }
    private func openSnow(_ disk: URL?, installer: URL? = nil) {
        #if SNOW_PRIMARY
        guard intel == nil, !busy, form == nil else { return }
        let before = activeSnow, count = snowMachines.count
        if disk == nil, snowMachines.indices.contains(before), snowMachines[before].disk != nil { adoptSnow(nil) }
        startSnow(disk, installImage: installer)
        let now = activeSnow
        if snowMachines.count > count, snowMachines.indices.contains(now), snowMachines[now].disk == nil, intel == nil {
            snowMachines.remove(at: now)  // cancelled: no empty machine is left behind
            SnowLibrary.save(snowMachines, to: .standard)
            activateSnow(min(before, snowMachines.count - 1))
            index = urls.count + activeSnow
            refresh()
        }
        #else
        startSnow(disk ?? installer)
        #endif
    }
    #if SNOW_PRIMARY
    /* Make the machine with this disk the active one; a disk no machine has yet gets a new machine, with the settings
     * of the one that was active. */
    private func adoptSnow(_ disk: URL?) {
        guard intel == nil else { return }
        if let disk, let at = snowMachines.firstIndex(where: { $0.diskURL?.standardizedFileURL == disk.standardizedFileURL }) {
            activateSnow(at)
            index = urls.count + at
        } else if snowMachines.indices.contains(activeSnow), snowMachines[activeSnow].disk == nil {
            index = urls.count + activeSnow  // an empty machine waits for its disk
        } else {
            let template = snowMachines.indices.contains(activeSnow) ? snowMachines[activeSnow] : SnowMachine()
            snowMachines.append(template.newMachine(for: disk))
            SnowLibrary.save(snowMachines, to: .standard)
            activateSnow(snowMachines.count - 1)
            index = urls.count + snowMachines.count - 1
        }
        refresh()
    }
    #endif

    @objc func chooseSnowSMC() {
        guard intel == nil, !busy, form == nil else { return }
        _ = selectSnowSMC()
    }

    private func selectSnowSMC() -> URL? {
        let picker = NSOpenPanel()
        picker.title = PT("Choose AppleSMC File…")
        picker.message = PT("Choose your owner-only 64-byte AppleSMC file.")
            + " " + PT("Ptolemy will use this file for all Snow Leopard machines.")
        while picker.runModal() == .OK, let url = picker.url {
            if NativeSnow.validKey(url) {
                UserDefaults.standard.set(url, forKey: NativeSnow.smcKey)
                return url
            }
            let error = NSAlert()
            error.messageText = PT("Choose your own 64-byte AppleSMC file with owner-only permissions.")
            error.runModal()
        }
        return nil
    }

    private func startSnow(_ supplied: URL?, setup: Bool = false, processorOverride: Int? = nil, installImage: URL? = nil) {
        guard intel == nil, !busy, form == nil else { return }
        do {
            #if SNOW_PRIMARY
            if let supplied, supplied != snowDisk { adoptSnow(supplied) }  // a disk dropped or picked elsewhere
            var folder = NativeSnow.media
            var save = NativeSnow.keepChanges
            var network = SnowNetwork.remembered(for: supplied)
            var selectedDisk = supplied
            var installer = installImage ?? NativeSnow.installer
            // Boot files beside the machine are optional: the viewer reads the disk's own.
            if setup || supplied == nil || supplied != snowDisk {
                let panel = SnowSetup(disk: supplied, folder: folder, installer: installer,
                                      machine: setup && snowMachines.indices.contains(activeSnow) ? snowMachines[activeSnow] : nil)
                let choice = panel.choose()
                guard choice != .cancel, let chosen = panel.disk else { return }
                if let at = snowMachines.firstIndex(where: { $0.diskURL?.standardizedFileURL == chosen.standardizedFileURL }),
                   at != activeSnow {
                    throw InstallError("“\(snowMachines[at].name)” already uses this disk. Select that machine, or duplicate it for a second copy.")
                }
                selectedDisk = chosen
                folder = panel.folder
                save = panel.save
                network = panel.network
                installer = panel.installer
                // The sheet holds every setting of the machine: keep them all, started or not.
                let d = UserDefaults.standard
                d.set(chosen, forKey: NativeSnow.diskKey)
                d.set(folder, forKey: "NativeSnowBootFiles")
                if let installer { d.set(installer, forKey: NativeSnow.installerKey) } else { d.removeObject(forKey: NativeSnow.installerKey) }
                d.set(save, forKey: NativeSnow.saveKey)
                d.set(network.rawValue, forKey: SnowNetwork.preferenceKey)
                d.set(panel.resolution, forKey: NativeSnow.panelKey)
                d.set(panel.processors, forKey: NativeSnow.processorsKey)
                if panel.cpuSpeed < 100 { d.set(panel.cpuSpeed, forKey: NativeSnow.speedKey) } else { d.removeObject(forKey: NativeSnow.speedKey) }
                d.set(panel.memory, forKey: NativeSnow.memoryKey)
                d.set(panel.videoMemory, forKey: NativeSnow.vramKey)
                d.set(panel.renderScale, forKey: NativeSnow.scaleKey)
                d.set(panel.web.rawValue, forKey: SnowWeb.key)
                d.set(panel.sharing, forKey: NativeSnow.sharingKey)
                d.set(panel.adaptiveAudio, forKey: NativeSnow.audioKey)
                captureSnow()
                if snowMachines.indices.contains(activeSnow) {
                    if setup || panel.hasName || snowMachines[activeSnow].name == "Snow Leopard" {
                        snowMachines[activeSnow].name = panel.name
                    }
                    SnowLibrary.save(snowMachines, to: .standard)
                }
                syncSnowMenu()
                index = urls.count + activeSnow
                refresh()
                guard choice == .start else { return }
            }
            guard let disk = selectedDisk else { return }
            #else
            func choose(_ title: String, folder: Bool = false) -> URL? {
                let panel = NSOpenPanel()
                panel.message = title
                panel.canChooseDirectories = folder
                panel.canChooseFiles = !folder
                panel.allowsMultipleSelection = false
                return panel.runModal() == .OK ? panel.url : nil
            }
            guard let disk = supplied ?? choose("Choose an installed Snow Leopard disk (.qcow2). \(NativeSnow.note)") else { return }
            try NativeSnow.validate(disk)
            var folder = NativeSnow.media
            if !NativeSnow.bootFiles(folder).allSatisfy({ FileManager.default.isReadableFile(atPath: $0.path) }) {
                guard let selected = choose("Choose the folder containing mach_kernel and Extensions.mkext.", folder: true) else { return }
                folder = selected
            }
            let save = false
            let network = SnowNetwork.off
            let installer: URL? = nil
            #endif
            let configured = NativeSnow.smc
            guard let key = NativeSnow.validKey(configured) ? configured : selectSnowSMC() else { return }
            let child = try NativeSnow.process(disk: disk, folder: folder, key: key, save: save,
                                               network: network, processorOverride: processorOverride, installer: installer)
            let logs = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs/Ptolemy/Snow Leopard")
            try FileManager.default.createDirectory(at: logs, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
            let (logURL, log) = try openSessionLog(logs)
            defer { try? log.close() }
            child.standardOutput = log
            child.standardError = log
            child.standardInput = FileHandle.nullDevice
            child.terminationHandler = { [weak self] task in
                DispatchQueue.main.async {
                    guard let self, self.intel === task else { return }
                    self.intel = nil
                    #if SNOW_PRIMARY
                    self.liveSnow = nil
                    #endif
                    self.refresh()
                    let crashed = task.terminationReason == .uncaughtSignal
                    let quit = self.quitAfterSnow
                    self.quitAfterSnow = false
                    guard crashed || task.terminationStatus != 0 else {
                        if quit { NSApp.terminate(nil) }
                        return
                    }
                    let failure = NSAlert()
                    failure.messageText = PT("Snow Leopard stopped")
                    failure.informativeText = NativeSnow.stopMessage(task.terminationStatus, crashed: crashed)
                        + (save ? "" : PT(" This temporary session has ended. Its changes were discarded."))
                    failure.addButton(withTitle: PT("Close"))
                    failure.addButton(withTitle: PT("Show Log"))
                    let retry = crashed || ![73, 75, 76, 77].contains(task.terminationStatus)
                    let recover = NativeSnow.offerSingleCPU(task, code: task.terminationStatus, crashed: crashed)
                    if recover {
                        failure.informativeText += PT(" Restarting with one processor applies to this session only.")
                    }
                    if retry { failure.addButton(withTitle: recover ? PT("Restart with 1 Processor") : PT("Restart")) }
                    NSApp.activate(ignoringOtherApps: true)
                    switch failure.runModal() {
                    case .alertSecondButtonReturn: NSWorkspace.shared.activateFileViewerSelecting([logURL])
                    case .alertThirdButtonReturn where retry:
                        self.startSnow(disk, processorOverride: recover ? 1 : processorOverride)
                    default: break
                    }
                }
            }
            try child.run()
            intel = child
            let defaults = UserDefaults.standard
            #if SNOW_PRIMARY
            defaults.set(network.rawValue, forKey: SnowNetwork.preferenceKey)
            defaults.set(save, forKey: NativeSnow.saveKey)
            NSApp.mainMenu?.item(withTitle: PT("Machine"))?.submenu?.items.first {
                $0.action == #selector(PtolemyApp.toggleSnowChanges(_:))
            }?.state = save ? .on : .off
            #endif
            defaults.set(disk, forKey: NativeSnow.diskKey)
            defaults.set(folder, forKey: "NativeSnowBootFiles")
            #if SNOW_PRIMARY
            captureSnow()
            liveSnow = snowMachines.indices.contains(activeSnow) ? snowMachines[activeSnow].id : nil
            #endif
            index = urls.count + activeSnow
            refresh()
        } catch { show(error) }
    }
    func validateUserInterfaceItem(_ item: NSValidatedUserInterfaceItem) -> Bool {
        switch item.action {
        #if SNOW_PRIMARY
        case #selector(setupSnow): return intel == nil && !busy && form == nil
        case #selector(toggleSnowAudio(_:)), #selector(toggleSharing(_:)), #selector(chooseSnowPanel(_:)), #selector(toggleSnowChanges(_:)), #selector(chooseSnowProcessors(_:)):
            return intel == nil && !busy
        #endif
        case #selector(openIntel), #selector(chooseSnowSMC): return intel == nil && !busy && form == nil
        case #selector(primaryAction): return primaryEnabled
        case #selector(newMachine), #selector(newBareMachine): return !busy && intel == nil && form == nil && bare == nil
        #if SNOW_PRIMARY
        case #selector(growSnowDisk):
            return !busy && intel == nil && form == nil && chosenSnow.flatMap { snowMachines[$0].disk } != nil
        case #selector(settings) where chosenSnow != nil: return intel == nil && !busy && form == nil
        case #selector(remove) where chosenSnow != nil:
            return !busy && !(intel != nil && liveSnow == snowMachines[chosenSnow!].id)
        case #selector(duplicate) where chosenSnow != nil:
            return !busy && snowMachines[chosenSnow!].disk != nil && !(intel != nil && liveSnow == snowMachines[chosenSnow!].id)
        case #selector(reveal) where chosenSnow != nil: return snowMachines[chosenSnow!].disk != nil
        #endif
        case #selector(settings), #selector(remove): return selected != nil && !busy
        case #selector(duplicate): return selected != nil && !busy && running != selected
        case #selector(reveal): return selected != nil
        case #selector(machinesFolder): return !busy && running == nil && form == nil
        case #selector(machineCommand(_:)), #selector(insertRecent(_:)):
            #if SNOW_PRIMARY
            if let intel, intel.isRunning && (onSnow || running == nil) {
                return item.action == #selector(insertRecent(_:)) ||
                    NativeSnow.canSend((item as? NSMenuItem)?.representedObject as? String ?? "", to: intel)
            }
            // The PowerPC engine has no such command.
            if (item as? NSMenuItem)?.representedObject as? String == "forcequit" { return false }
            #endif
            lock.lock()
            defer { lock.unlock() }
            return process?.isRunning == true
        default: return true
        }
    }
    private var selected: URL? { urls.indices.contains(index) ? urls[index] : nil }
    private func system(_ folder: URL?) -> String {
        folder.flatMap { urls.firstIndex(of: $0) }.flatMap { items[$0]?.installerIdentity.system } ?? "Tiger"
    }
    private func state(_ text: String) {
        DispatchQueue.main.async {
            self.message = text
            self.updateCard()
        }
    }
    private func show(_ error: Error) {
        message = String(describing: error)
        updateCard()
        if let w = window { NSAlert(error: error).beginSheetModal(for: w) }
    }
    private func work(_ body: @escaping () throws -> Void) {
        guard !busy else { return }
        busy = true
        lock.lock()
        cancelled = false
        lock.unlock()
        refresh()
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try body() }
            DispatchQueue.main.async {
                self.busy = false
                self.running = nil
                self.started = nil
                self.reload()
                if case .failure(let e) = result { self.show(e) }
                if self.quitting { NSApp.terminate(nil) }
            }
        }
    }
    private func select(_ i: Int) {
        index = i
        message = ""
        #if SNOW_PRIMARY
        if let at = chosenSnow { activateSnow(at) }  // while one runs, its settings stay the active ones
        #endif
        updateCard()
    }
    @objc func primaryAction() {
        if onSnow {
            if let child = intel {
                #if SNOW_PRIMARY
                if let at = chosenSnow, liveSnow != snowMachines[at].id { return }
                sendSnowCommand("show", to: child)
                #endif
                NSRunningApplication(processIdentifier: child.processIdentifier)?.activate(options: [.activateAllWindows])
                return
            }
            startSnow(snowDisk.flatMap { FileManager.default.isReadableFile(atPath: $0.path) ? $0 : nil })
            return
        }
        guard let folder = selected else {
            newMachine()
            return
        }
        if running == folder {
            lock.lock()
            let pid = process?.processIdentifier
            lock.unlock()
            if let pid { _ = NSRunningApplication(processIdentifier: pid)?.activate(options: [.activateAllWindows]) }
            return
        }
        work {
            try self.resources.validate()
            try self.run(folder)
        }
    }
    /* About Ptolemy, with its puzzle: guest/agent/about.h (Objective-C, shared with the engine and Ptolemy Tools). */
    /* The running machine's commands from this window's Machine menu: a distributed notification for the engine's process
     * (guest_window_macos.m, launcherCommand). Disk images and files are chosen here, on this desktop. */
    #if SNOW_PRIMARY
    private func sendSnowCommand(_ name: String, to child: Process, path: String? = nil) {
        guard child.isRunning, NativeSnow.canSend(name, to: child),
              let session = child.environment?["PT_SNOW_WINDOW_ID"] else { return }
        var info: [String: Any] = ["command": name]
        if let path { info["paths"] = [path] }  // the viewer takes only an image from the recent list
        DistributedNotificationCenter.default().postNotificationName(
            Notification.Name("org.ptolemy.snow.window"), object: session,
            userInfo: info, deliverImmediately: true)
    }
    #endif
    @objc func machineCommand(_ sender: NSMenuItem) {
        guard let name = sender.representedObject as? String else { return }
        #if SNOW_PRIMARY
        if let intel, onSnow || running == nil {
            sendSnowCommand(name, to: intel)
            return
        }
        #endif
        lock.lock()
        let child = process
        lock.unlock()
        guard let pid = child?.processIdentifier, child?.isRunning == true else { return }
        var info: [String: Any] = ["command": name]
        if name == "insert" || name == "files" {
            let panel = NSOpenPanel()
            panel.allowsMultipleSelection = name == "files"
            panel.canChooseDirectories = name == "files"
            panel.prompt = name == "insert" ? PT("Insert") : PT("Send")
            panel.message = name == "insert"
                ? PT("Choose a disk image (.dmg, .img, .iso, .toast, .cdr, .sparseimage) or a .zip archive for %@.", system(running))
                : PT("Choose files or folders to send to %@.", system(running))
            guard panel.runModal() == .OK, !panel.urls.isEmpty else { return }
            info["paths"] = panel.urls.map { $0.path }
        }
        DistributedNotificationCenter.default().postNotificationName(
            Notification.Name("org.ptolemy.machine"), object: String(pid), userInfo: info, deliverImmediately: true)
    }
    /* Machine > Recent Disk Images: the images the machines were given lately (the engine keeps the list, PTRecentImages). */
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let paths = (UserDefaults.standard.stringArray(forKey: "RecentDiskImages") ?? []).filter { FileManager.default.fileExists(atPath: $0) }
        for p in paths {
            let i = NSMenuItem(title: (p as NSString).lastPathComponent, action: #selector(insertRecent(_:)), keyEquivalent: "")
            i.target = self
            i.representedObject = p
            i.toolTip = p
            menu.addItem(i)
        }
        if paths.isEmpty { menu.addItem(NSMenuItem(title: PT("No Recent Disk Images"), action: nil, keyEquivalent: "")) }
    }
    /// Machine > Recent Disk Images: asks the running machine's engine to insert this image again.
    @objc func insertRecent(_ sender: NSMenuItem) {
        guard let path = sender.representedObject as? String else { return }
        #if SNOW_PRIMARY
        if let intel, onSnow || running == nil {
            sendSnowCommand("insert", to: intel, path: path)
            return
        }
        #endif
        lock.lock()
        let child = process
        lock.unlock()
        guard let pid = child?.processIdentifier, child?.isRunning == true else { return }
        DistributedNotificationCenter.default().postNotificationName(
            Notification.Name("org.ptolemy.machine"), object: String(pid), userInfo: ["command": "insert", "paths": [path]],
            deliverImmediately: true)
    }
    /* The Dock icon's menu while a machine runs: the commands one most wants without its window. */
    func applicationDockMenu(_ sender: NSApplication) -> NSMenu? {
        lock.lock()
        let live = process?.isRunning == true
        lock.unlock()
        #if SNOW_PRIMARY
        let snow = intel?.isRunning == true && (onSnow || running == nil)
        #else
        let snow = false
        #endif
        guard live || snow else { return nil }
        let m = NSMenu()
        for (title, name) in [
            (PT("Show the Machine"), "show"), (PT("Pause or Resume"), "pause"), (PT("CPU Speed…"), "cpu-speed"),
            (PT("Take Screenshot"), "screenshot"),
            (PT("Mute or Unmute Sound"), "mute"), (PT("Full Screen On or Off"), "fullscreen"), (PT("Shut Down"), "shutdown"),
        ] {
            #if SNOW_PRIMARY
            if snow, let intel, !NativeSnow.canSend(name, to: intel) { continue }
            #endif
            let i = NSMenuItem(title: title, action: #selector(machineCommand(_:)), keyEquivalent: "")
            i.target = self
            i.representedObject = name
            m.addItem(i)
        }
        return m
    }
    #if SNOW_PRIMARY
    @objc func growSnowDisk() {
        guard let at = chosenSnow, let disk = snowMachines[at].diskURL, intel == nil, !busy, form == nil else { return }
        let machine = snowMachines[at]
        do {
            let bytes = try SnowLibrary.capacity(disk)
            let sizes = SnowLibrary.growthSizes.filter { UInt64($0) << 30 > bytes }
            guard !sizes.isEmpty else { throw InstallError("This disk is already at the largest supported size.") }
            let choice = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 240, height: 26), pullsDown: false)
            choice.addItems(withTitles: sizes.map { "\($0) GB" })
            let alert = NSAlert()
            alert.messageText = PT("Grow the disk for “%@”?", machine.name)
            alert.informativeText = PT("Ptolemy will switch to a larger copy including saved changes. The original stays in %@. Allow room for two copies of the used space. Keep this disk shut down until the copy finishes.", disk.deletingLastPathComponent().path)
            alert.accessoryView = choice
            alert.addButton(withTitle: PT("Grow Disk"))
            alert.addButton(withTitle: PT("Cancel"))
            guard alert.runModal() == .alertFirstButtonReturn else { return }
            let size = sizes[choice.indexOfSelectedItem]
            work {
                self.state("Growing “\(machine.name)” to \(size) GB…")
                let target = try SnowLibrary.growCopy(disk, to: size)
                try DispatchQueue.main.sync {
                    var all = SnowLibrary.load(from: .standard)
                    guard let i = all.firstIndex(where: { $0.id == machine.id }), all[i].disk == machine.disk else {
                        throw InstallError("Machine settings changed. The larger copy is at \(target.path).")
                    }
                    all[i].disk = target.path
                    SnowLibrary.save(all, to: .standard)
                    if SnowLibrary.active(all, in: .standard) == i { SnowLibrary.activate(all[i], in: .standard) }
                }
                self.state("“\(machine.name)” now uses the \(size) GB copy. Original kept at \(disk.path).")
            }
        } catch { show(error) }
    }
    #endif
    /* File > Duplicate: a copy of the stopped machine below it in the list (ProductLibrary.duplicate). */
    @objc func duplicate() {
        #if SNOW_PRIMARY
        if let at = chosenSnow {
            let machine = snowMachines[at], list = snowMachines
            guard !busy, !(intel != nil && liveSnow == machine.id) else { return }
            work {
                let copy = try SnowLibrary.duplicate(machine, among: list)
                DispatchQueue.main.sync {
                    var all = SnowLibrary.load(from: .standard)
                    all.insert(copy, at: min(at + 1, all.count))
                    SnowLibrary.save(all, to: .standard)
                    if self.intel == nil { SnowLibrary.activate(copy, in: .standard) }
                    self.index = self.urls.count + min(at + 1, all.count - 1)
                }
                self.state("Duplicated: “\(copy.name)” has its own copy of the disk and of its saved changes.")
            }
            return
        }
        #endif
        guard !busy, let folder = selected, running != folder else { return }
        let at = index, shown = urls.map { $0.lastPathComponent }
        work {
            let copy = try self.library.duplicate(folder)
            var order = UserDefaults.standard.stringArray(forKey: "MachineOrder") ?? shown
            if !order.contains(folder.lastPathComponent) { order = shown }
            order.insert(copy.lastPathComponent, at: (order.firstIndex(of: folder.lastPathComponent) ?? order.count - 1) + 1)
            UserDefaults.standard.set(order, forKey: "MachineOrder")
            DispatchQueue.main.async { self.index = at + 1 }
            self.state(PT("Duplicated: the copy shares the disk's space until either machine changes it."))
        }
    }
    /* Report a Problem: a zip on the Desktop with the selected machine's session logs and settings and this Mac's model
     * and system, to attach to an issue on GitHub. Nothing is sent. */
    @objc func report() {
        let fm = FileManager.default
        let f = DateFormatter()
        f.dateFormat = "yyyy-MM-dd 'at' HH.mm.ss"
        let name = "Ptolemy Report \(f.string(from: Date()))"
        let stage = fm.temporaryDirectory.appendingPathComponent(name)
        let desk = fm.urls(for: .desktopDirectory, in: .userDomainMask)[0], zip = desk.appendingPathComponent(name + ".zip")
        var size = 0
        sysctlbyname("hw.model", nil, &size, nil, 0)
        var model = [CChar](repeating: 0, count: max(size, 1))
        sysctlbyname("hw.model", &model, &size, nil, 0)
        var about = "Ptolemy \(Art.version)\nmacOS \(ProcessInfo.processInfo.operatingSystemVersionString)\nMac \(String(cString: model))\n"
        do {
            try? fm.removeItem(at: stage)
            try fm.createDirectory(at: stage, withIntermediateDirectories: true)
            defer { try? fm.removeItem(at: stage) }
            if let folder = selected, let i = urls.firstIndex(of: folder) {
                about += "Machine: \(items[i]?.name ?? "?"), \(system(folder))\(running == folder ? ", running" : "")\n"
                for file in ["installation.json", "session.log", "session-previous.log"]
                where fm.fileExists(atPath: folder.appendingPathComponent(file).path) {
                    try fm.copyItem(at: folder.appendingPathComponent(file), to: stage.appendingPathComponent(file))
                }
            }
            try about.write(to: stage.appendingPathComponent("about.txt"), atomically: true, encoding: .utf8)
            _ = try command("/usr/bin/ditto", ["-c", "-k", "--keepParent", stage.path, zip.path])
        } catch {
            show(error)
            return
        }
        let a = NSAlert()
        a.messageText = PT("The report is on your Desktop")
        a.informativeText = PT("%@ holds the selected machine’s session logs and settings and this Mac’s model and macOS version. Nothing has been sent: attach it to a new issue on GitHub and describe what happened.", zip.lastPathComponent)
        a.addButton(withTitle: PT("Open GitHub"))
        a.addButton(withTitle: PT("Show in Finder"))
        a.addButton(withTitle: PT("Done"))
        a.beginSheetModal(for: window) {
            if $0 == .alertFirstButtonReturn { NSWorkspace.shared.open(URL(string: "https://github.com/dadanobel/ptolemy/issues/new")!) }
            if $0 == .alertSecondButtonReturn { NSWorkspace.shared.activateFileViewerSelecting([zip]) }
        }
    }
    @objc func chooseLanguage(_ sender: NSMenuItem) {
        guard let code = sender.representedObject as? String else { return }
        if code.isEmpty {
            UserDefaults.standard.removeObject(forKey: "AppleLanguages")
        } else {
            UserDefaults.standard.set([code], forKey: "AppleLanguages")
        }
        for i in sender.menu?.items ?? [] where i.action == sender.action {
            i.state = i === sender ? .on : .off
        }
    }
    @objc func about() {
        (NSClassFromString("PTAboutView") as AnyObject?)?.perform(NSSelectorFromString("showPtolemy:"), with: Art.version)
    }
    @objc func aboutWeb() {
        let a = NSAlert()
        a.messageText = PT("Web pages in older systems")
        #if SNOW_PRIMARY
        if onSnow {
            a.informativeText = PT("In Settings choose Shared (NAT) and Modern pages (WebKit). Enter http:// followed by the site name in Safari. The Mac renders the page and sends a compatible copy to Snow Leopard. Direct https:// addresses still use the guest browser’s TLS support. Avoid signing in or sending sensitive information over the HTTP gateway.")
            a.beginSheetModal(for: window)
            return
        }
        #endif
        a.informativeText =
            PT("The browsers of older Mac systems can no longer open most of today’s secure sites. To help them, your Mac fetches http:// pages for them over a secure HTTPS connection whenever the site offers one, and adjusts them a little (links, newer picture formats) so the old browsers can show them. All of this happens on this Mac and nothing is sent anywhere else: the sites are reached the same way as when you browse on your Mac. Browsers that handle https:// themselves, such as PowerFox, connect directly.")
        a.beginSheetModal(for: window)
    }
    @objc func reveal() {
        #if SNOW_PRIMARY
        if let at = chosenSnow {
            if let disk = snowMachines[at].diskURL { NSWorkspace.shared.activateFileViewerSelecting([disk]) }
            return
        }
        #endif
        if let f = selected { NSWorkspace.shared.activateFileViewerSelecting([f]) }
    }
    /* File > Machines Folder… (asked on GitHub: the machines' disks on an external disk): the folder whose machines are
     * listed and where new ones are made - Application Support's, or one chosen here (MachinesFolder). Machines already
     * made stay where they are: the Finder moves them, with Ptolemy quit. */
    static var machinesFolderChosen: URL? {
        UserDefaults.standard.string(forKey: "MachinesFolder").map { URL(fileURLWithPath: $0, isDirectory: true) }
    }
    /// Machines Folder...: where the machines are listed and made; the user can choose another folder (an external disk
    /// too) or go back to the default.
    @objc func machinesFolder() {
        guard !busy, running == nil, form == nil else { return }
        let a = NSAlert()
        a.messageText = PT("Machines Folder")
        a.informativeText =
            PT("Ptolemy lists the machines in this folder and makes new ones in it:\n%@\n\nIt can be on an external disk: keep that disk connected while its machines run. Machines already made stay where they are; to move one, quit Ptolemy and drag its .ptolemy folder to the new folder in the Finder.", library.root.path)
        a.addButton(withTitle: PT("Choose Another Folder…"))
        a.addButton(withTitle: PT("Cancel"))
        if PtolemyApp.machinesFolderChosen != nil { a.addButton(withTitle: PT("Use the Default Folder")) }
        a.beginSheetModal(for: window) { r in
            if r == .alertThirdButtonReturn { self.useMachinesFolder(nil) }
            guard r == .alertFirstButtonReturn else { return }
            DispatchQueue.main.async {  // after the alert's sheet has gone
                let p = NSOpenPanel()
                p.canChooseFiles = false
                p.canChooseDirectories = true
                p.canCreateDirectories = true
                p.allowsMultipleSelection = false
                p.prompt = PT("Use This Folder")
                p.message = PT("Choose the folder for Ptolemy's machines")
                p.directoryURL = self.library.root
                p.beginSheetModal(for: self.window) { if $0 == .OK, let url = p.url { self.useMachinesFolder(url) } }
            }
        }
    }
    /// Lists and makes machines in this folder from now on, and remembers it.
    private func useMachinesFolder(_ url: URL?) {  // nil: Application Support's
        do {
            let next = try ProductLibrary(root: url)
            UserDefaults.standard.set(url.map { _ in next.root.path }, forKey: "MachinesFolder")
            library = next
            index = 0
            reload()
            state(PT("Machines folder: %@", next.root.path))
        } catch { show(error) }
    }
    /* Logs: ~/Library/Logs/Ptolemy (Console lists it too) gets a link named after each machine to its session logs,
     * which stay in the machine's folder; the links are made anew each time, so renamed and removed machines follow. */
    @objc func logs() {
        let fm = FileManager.default
        let dir = fm.urls(for: .libraryDirectory, in: .userDomainMask)[0].appendingPathComponent("Logs/Ptolemy")
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        for name in (try? fm.contentsOfDirectory(atPath: dir.path)) ?? []
        where (try? fm.destinationOfSymbolicLink(atPath: dir.appendingPathComponent(name).path)) != nil {
            try? fm.removeItem(at: dir.appendingPathComponent(name))  // only links: anything else there is not ours
        }
        for (url, item) in zip(urls, items) {
            let name = (item?.name ?? PT("Machine")).replacingOccurrences(of: "/", with: ":")
            for (file, suffix) in [("session.log", ""), ("session-previous.log", " (previous run)")]
            where fm.fileExists(atPath: url.appendingPathComponent(file).path) {
                let target = url.appendingPathComponent(file)
                if (try? fm.createSymbolicLink(at: dir.appendingPathComponent(name + suffix + ".log"), withDestinationURL: target)) == nil {
                    let id = url.deletingPathExtension().lastPathComponent.prefix(8)  // two machines of one name
                    try? fm.createSymbolicLink(at: dir.appendingPathComponent("\(name) \(id)\(suffix).log"), withDestinationURL: target)
                }
            }
        }
        NSWorkspace.shared.open(dir)
    }
    /* New machine: its own sheet (install image, name, disk size). */
    @objc func newMachine() {
        guard !busy, intel == nil, form == nil else { return }
        installer = nil
        identity = nil
        let f = NewMachineForm()
        f.choose = { [weak self] in self?.pick() }
        f.create = { [weak self] in self?.create() }
        f.cancel = { [weak self] in self?.closeSheet() }
        form = f
        window.beginSheet(f.window)
    }
    private func closeSheet() {
        if let f = form {
            window.endSheet(f.window)
            form = nil
        }
        if let b = bare {
            window.endSheet(b.window)
            bare = nil
        }
    }
    /* A machine without a system (owner 14.12): its sheet, its CD image, then created and started as it is. */
    @objc func newBareMachine() {
        guard !busy, form == nil, bare == nil else { return }
        let b = BareMachineForm()
        b.choose = { [weak b] in
            guard let b else { return }
            let p = NSOpenPanel()
            p.title = PT("Choose a Bootable PowerPC CD Image")
            p.message = PT("A raw image: .iso, .cdr, .img or .toast.")
            p.allowedContentTypes = ["iso", "cdr", "img", "toast"].compactMap { UTType(filenameExtension: $0) }
            p.beginSheetModal(for: b.window) { if $0 == .OK, let url = p.url { b.cd = url } }
        }
        b.create = { [weak self] in self?.createBare() }
        b.cancel = { [weak self] in self?.closeSheet() }
        bare = b
        window.beginSheet(b.window)
    }
    private func createBare() {
        guard let b = bare else { return }
        let item = b.item
        do { try item.validate() } catch {
            show(error)
            return
        }
        closeSheet()
        work {
            try self.resources.validate()
            self.state(PT("Creating the disk…"))
            let folder = try self.library.create(item)
            DispatchQueue.main.async {
                self.reload()
                if let i = self.urls.firstIndex(of: folder) {
                    self.index = i
                    self.refresh()
                }
            }
            try self.run(folder)
        }
    }
    private func pick() {
        guard !busy else { return }
        let p = NSOpenPanel()
        if NativeSnow.available {
            // Unknown disk extensions may have no registered UTI. Validate after selection.
            p.title = PT("Choose an installer or a Snow Leopard disk")
        } else {
            p.title = PT("Choose a PowerPC Mac OS 9, Jaguar, Panther, Tiger or Leopard Install Disc Image")
            p.allowedContentTypes = [.diskImage, UTType(filenameExtension: "iso") ?? .data]
        }
        p.allowsMultipleSelection = false
        p.beginSheetModal(for: form?.window ?? window) { if $0 == .OK, let url = p.url { self.choose(url) } }
    }
    private func openSnowFromForm(_ disk: URL?, installer: URL? = nil) {
        closeSheet()
        DispatchQueue.main.async { self.openSnow(disk, installer: installer) }
    }
    private func choose(_ url: URL) {
        guard !busy, let active = form else { return }
        installer = nil
        identity = nil
        if NativeSnow.available, url.pathExtension.lowercased() == "qcow2" {
            openSnowFromForm(url)
            return
        }
        form?.chosen.stringValue = PT("Checking %@…", url.lastPathComponent)
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                try regular(url)
                let identity: InstallerIdentity
                if let classic = try? os9Installer(url) {
                    identity = classic  // HFS Standard: never attached (macOS mounts none)
                } else {
                    let image = try ImageMount(image: url, readOnly: true)
                    if NativeSnow.available, SnowMedia.isSnowInstaller(image.volume) {
                        try image.close()
                        DispatchQueue.main.async { if self.form === active { self.openSnowFromForm(nil, installer: url) } }
                        return
                    }
                    identity = try validateSystemVolume(image.volume)
                    try image.close()
                }
                DispatchQueue.main.async {
                    guard self.form === active else { return }
                    self.installer = url
                    self.identity = identity
                    guard let f = self.form else { return }
                    f.slider.maxValue = Double(maxDiskGiB(identity))  // Mac OS 9: 128
                    f.slider.doubleValue = min(f.slider.doubleValue, f.slider.maxValue)
                    f.diskLabel.stringValue = PT("%@ GB", Int(f.slider.doubleValue))
                    if ["Tiger", "Leopard", "Panther", "Jaguar", "Puma", "Cheetah", "Mac OS 9"].contains(f.name.stringValue) {
                        f.name.stringValue = identity.system
                    }
                    f.chosen.stringValue = PT("%@ (%@) for PowerPC · %@", Art.fullName(identity), identity.build, url.lastPathComponent)
                        + (identity.early  // owner 9.12: say so before the machine is made
                            ? PT("\nExperimental: not tuned, and not for everyday use - limited acceleration, no Ptolemy Tools.") : "")
                }
            } catch {
                DispatchQueue.main.async {
                    guard self.form === active else { return }
                    self.form?.chosen.stringValue = String(describing: error)
                }
            }
        }
    }
    private func create() {
        guard let url = installer, let identity = identity, let f = form else {
            pick()
            return
        }
        var item = Installation(installer: url.path, installerIdentity: identity)
        item.networkMode = NetworkMode(rawValue: f.network.indexOfSelectedItem) ?? .off
        item.name = f.name.stringValue
        item.diskGiB = min(Int(f.slider.doubleValue), maxDiskGiB(identity))
        if identity.classic || identity.early || ["Panther", "Jaguar"].contains(identity.system) {  // as run: 7455/512 MB, 7400/1024 MB, 7400/512 MB
            item.cpu = identity.classic ? "7455" : "7400"
            item.ram = identity.classic || identity.early ? 512 : 1024
        }  // the display follows the screen (environment)
        closeSheet()
        work {
            try self.resources.validate()
            self.state(PT("Creating the %@ disk…", identity.system))
            let folder = try self.library.create(item)
            DispatchQueue.main.async {
                self.reload()
                if let i = self.urls.firstIndex(of: folder) {
                    self.index = i
                    self.refresh()
                }
            }
            try self.run(folder)
        }
    }
    private func run(_ folder: URL) throws {
        let lease = try ProductLock(folder)
        defer { withExtendedLifetime(lease) {} }
        var item = try Installation.load(folder)
        while true {
            lock.lock()
            let cancel = cancelled
            lock.unlock()
            if cancel { return }
            if item.phase == .toolsPending && item.installerIdentity.classic {
                state(PT("Preparing Mac OS 9…"))
                do {
                    let target = try ImageMount(
                        image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    try disableEnergySaver(target.volume)
                    if FileManager.default.fileExists(atPath: resources.classicTools.path) {
                        try resources.installClassic(target.volume)
                        item.toolsDigest = try resources.toolsDigest(item.installerIdentity)
                    }
                    if FileManager.default.fileExists(atPath: resources.classicDock.path) {
                        try? installClassicDock(target.volume, resources.classicDock)  // an offer: never stops the start
                    }
                    item.bootPartition = target.partition ?? item.bootPartition
                    try target.close()
                } catch {
                    throw InstallError(
                        PT("Mac OS 9's disk could not be prepared: %@. The disk is kept; Settings can resume the installer.", error)
                    )
                }
                try check(item.bootPartition != nil, PT("Mac OS 9's disk has no partition to start from"))
                item.phase = .ready
                try item.save(folder)
                continue
            }
            if item.phase == .toolsPending && (try? resources.toolsDigest(item.installerIdentity)) == nil {  // no Tools medium for it
                item.phase = .ready
                try item.save(folder)
                continue
            }
            if item.phase == .toolsPending {
                state(PT("Installing Ptolemy Tools…"))
                let medium = try ImageMount(image: resources.medium(item.installerIdentity), readOnly: true)
                do {
                    let target = try ImageMount(
                        image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    try ToolsPreinstaller.install(volume: target.volume, medium: medium.volume)
                    item.systemIdentity = try? validateSystemVolume(target.volume, installer: false)
                    item.toolsDigest = try? resources.toolsDigest(item.installerIdentity)
                    try target.close()
                    try medium.close()
                } catch {
                    throw InstallError(
                        PT("Ptolemy Tools could not be installed: %@. Finish Setup tries this step again; Settings can resume an unfinished installation; the disk is kept.", error)
                    )
                }
                item.phase = .ready
                try item.save(folder)
                continue
            }
            var optical: ImageMount?
            let shadow = folder.appendingPathComponent("installer.shadow")
            if item.phase == .installer && !item.installerIdentity.classic {  // Mac OS 9's CD goes to the engine as a file
                state(PT("Opening the %@ installer…", item.installerIdentity.system))
                optical = try openInstaller(item, shadow: shadow)
                _ = try validateSystemVolume(optical!.volume)
            }
            try ImageMount.requireDetached(folder.appendingPathComponent("Tiger.sparsebundle"))
            /* Silent Tools update (owner, 17.11): a machine whose disk has other Tools than this Ptolemy carries gets them
             * before it starts - the files on the disk now, the guest's own install at the next login, with no question. A
             * failure only leaves the earlier Tools: the machine starts anyway. Before ensureBundleV1: a writable attach. */
            if item.phase == .ready, let digest = try? resources.toolsDigest(item.installerIdentity), item.toolsDigest != digest {
                state(PT("Updating Ptolemy Tools…"))
                do {
                    _ = try updateTools(folder, &item, resources)
                    state("")
                } catch {
                    // A failed detach can leave macOS writing the same disk as the guest.
                    try ImageMount.requireDetached(folder.appendingPathComponent("Tiger.sparsebundle"))
                    state(PT("Ptolemy Tools were not updated (%@); %@ starts with the Tools it has.", error, item.installerIdentity.system))
                }
            }
            if item.phase == .ready, item.installerIdentity.classic, item.displayCard != item.card {  // b6-c322
                do {
                    let target = try ImageMount(image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    defer { try? target.close() }
                    try resetClassicDisplays(target.volume)
                    try target.close()
                    item.displayCard = item.card
                    try item.save(folder)
                } catch {
                    try ImageMount.requireDetached(folder.appendingPathComponent("Tiger.sparsebundle"))
                    state(PT("Mac OS 9's display settings were not reset (%@); it starts with the ones it has.", error))
                }
            }
            if item.phase == .ready, try ensureBundleV1(folder.appendingPathComponent("Tiger.sparsebundle")) {
                state(PT("The disk had been opened in Finder; Ptolemy converted it back."))
            }
            if !item.installerIdentity.classic, (try? nativeJournal(folder.appendingPathComponent("Tiger.sparsebundle"))) == true {
                state(PT("The disk's journal had been written by this Mac; Ptolemy put it back in the PowerPC byte order."))
            }
            let child = Process()
            if item.installerIdentity.classic {
                try regular(resources.v5Firmware)
                if item.card.hasSuffix("v5500") { try regular(resources.v5Driver) }
            }
            child.executableURL = resources.engine
            child.arguments = resources.arguments(
                item, folder,
                cd: item.installerIdentity.bios
                    ? (item.installer.isEmpty ? nil : item.installer)
                    : item.phase == .installer && item.installerIdentity.classic
                        ? item.installer : optical.map { $0.device.replacingOccurrences(of: "/dev/disk", with: "/dev/rdisk") })
            child.environment = resources.environment(item.phase, item, screen: hostScreen(item.screenName))
            /* RC debugging (owner 15.12, to catch a Mac OS 9 installer that hangs): when its session stops, the guest's
             * registers and the last ATA accesses go to the session log and its RAM to stop-ram.bin, removed once the
             * system is installed. */
            if item.phase == .installer && item.installerIdentity.classic {
                child.environment?["PT_STOP_DUMP"] = folder.appendingPathComponent("stop-ram.bin").path
                child.environment?["PT_ATA_LOG"] = "1"
            }
            if item.phase == .ready {  // the window as the machine was left (GitHub #17, #25); the engine writes it at a stop
                let state = folder.appendingPathComponent("window.state")
                applyWindowState(try? String(contentsOf: state, encoding: .utf8), &child.environment!, screen: hostScreen(item.screenName))
                child.environment?["PT_WINDOW_STATE"] = state.path
            }
            // Pass the app's language to AppKit, including its regional CJK font cascade.
            if let language = Bundle.main.preferredLocalizations.first {
                child.arguments?.append(contentsOf: ["-AppleLanguages", "(\(language))"])
            }
            child.environment?["PT_GUEST_SYSTEM"] = item.installerIdentity.system  // the engine's menus and messages name it
            child.environment?["PT_MACHINE_NAME"] = item.name  // the Dock and the menu bar show it (GitHub #46)
            child.environment?["PT_PRODUCT_VERSION"] = Art.version  // the engine's About Ptolemy
            let (logURL, log) = try openSessionLog(folder)
            child.standardOutput = log
            child.standardError = log
            child.standardInput = FileHandle.nullDevice
            lock.lock()
            if cancelled {
                lock.unlock()
                try? log.close()
                return
            }
            do {
                try child.run()
                process = child
                lock.unlock()
            } catch {
                process = nil
                lock.unlock()
                try? log.close()
                throw error
            }
            DispatchQueue.main.async {
                self.running = folder
                self.started = Date()
                self.message = ""
                self.refresh()
            }
            state(
                item.phase == .installer
                    ? PT("Complete the installation in %@; setup continues after Restart.", item.installerIdentity.system)
                    : "")
            child.waitUntilExit()
            try log.close()
            lock.lock()
            process = nil
            let stop = cancelled
            lock.unlock()
            try optical?.close()
            try? FileManager.default.removeItem(at: shadow)
            DispatchQueue.main.async {
                self.running = nil
                self.started = nil
                self.refresh()
            }
            if stop { return }
            if item.phase == .installer && item.installerIdentity.classic && child.terminationReason == .exit
                && [0, 95].contains(child.terminationStatus) && os9Installed(folder)
            {  // Mac OS 9's installer may end with Shut Down as well as with Restart
                try? FileManager.default.removeItem(at: folder.appendingPathComponent("stop-ram.bin"))
                item.phase = .toolsPending
                try item.save(folder)
                continue
            }
            if child.terminationReason == .exit && child.terminationStatus == 95 && item.phase == .installer {
                item.phase = .toolsPending
                try item.save(folder)
                continue
            }
            try check(
                child.terminationReason == .exit && child.terminationStatus == 0,
                PT("%@ stopped unexpectedly. The disk is kept; see %@.", item.installerIdentity.system, logURL.lastPathComponent)
            )
            if item.phase == .ready, !item.installerIdentity.bios, let id = try? installedIdentity(folder),
                id.version != item.systemIdentity?.version || id.build != item.systemIdentity?.build
            {
                item.systemIdentity = id  // an update installed in the guest shows in the window
                try? item.save(folder)
            }
            try? FileManager.default.removeItem(at: folder.appendingPathComponent("Tiger-v2.sparsebundle"))  // U1: started and stopped normally
            state(item.phase == .ready ? "" : PT("Installation paused. Continue Installation resumes it."))
            return
        }
    }
    @objc func settings() {
        #if SNOW_PRIMARY
        if let at = chosenSnow {
            guard intel == nil, !busy, form == nil else { return }
            activateSnow(at)
            startSnow(snowMachines[at].diskURL, setup: true)
            return
        }
        #endif
        guard !busy, let folder = selected else { return }
        do {
            var item = try Installation.load(folder)
            let (alert, profile, screen, cpu, gpu, vram, ram, disk, display, upscale, scale, network, speed) = settingsAlert(item)
            alert.beginSheetModal(for: window) { response in
                // Resume Installer starts immediately and must respect the selected network policy too.
                item.networkMode = NetworkMode(rawValue: network.indexOfSelectedItem) ?? .off
                if response == .alertThirdButtonReturn {
                    self.work {
                        do {
                            let lease = try ProductLock(folder)
                            defer { withExtendedLifetime(lease) {} }
                            item.phase = .installer
                            try item.save(folder)
                        }
                        try self.resources.validate()
                        try self.run(folder)
                    }
                    return
                }
                guard response == .alertFirstButtonReturn else { return }
                item.cpu = cpuChoices(item)[cpu.indexOfSelectedItem].id
                let card = gpu.selectedItem?.representedObject as? String ?? item.card
                item.gpu = card == gpuChoices(item)[0].id ? nil : card  // nil follows the default
                item.vram = nil
                if let v = vram.selectedItem?.representedObject as? Int, v != item.videoMemory { item.vram = v }  // nil: the default
                item.ram = Int(ram.titleOfSelectedItem!)!
                item.display = display.indexOfSelectedItem > 0 ? displayModes[display.indexOfSelectedItem] : nil
                item.profile = displayProfiles[profile.indexOfSelectedItem]
                let shown = screen.titleOfSelectedItem
                item.screenName = NSScreen.screens.count < 2 || shown == NSScreen.main?.localizedName ? nil : shown
                item.upscale = upscale.state == .on
                let pace = speed.percent
                item.cpuSpeed = pace >= 100 ? nil : pace  // nil: full speed
                let chosen = renderScales[scale.indexOfSelectedItem]
                item.renderScale = chosen == defaultRenderScale ? nil : chosen  // nil follows the default
                let limit = max(maxDiskGiB(item.installerIdentity), item.diskGiB)
                guard let size = Int(disk.stringValue), size >= item.diskGiB && size <= limit else {
                    self.show(InstallError(PT("Disk size must stay the same or increase, up to %@ GB", limit)))
                    return
                }
                self.work {
                    if size > item.diskGiB {
                        self.state(PT("Growing a cloned disk; keeping a recovery copy…"))
                        try self.library.resize(folder, to: size, settings: item)
                    } else {
                        let lease = try ProductLock(folder)
                        defer { withExtendedLifetime(lease) {} }
                        try item.save(folder)
                    }
                    self.state(PT("Settings saved."))
                }
            }
        } catch { show(error) }
    }
    @objc func remove() {
        #if SNOW_PRIMARY
        if let at = chosenSnow {
            let machine = snowMachines[at]
            guard !busy, !(intel != nil && liveSnow == machine.id) else { return }
            let a = NSAlert()
            a.messageText = "Remove “\(machine.name)” from the list?"
            a.informativeText = machine.disk == nil ? "This machine has no disk yet."
                : "Its disk and saved changes stay where they are; only the machine’s settings are removed. Choose Show in Finder first if you want to move the disk to the Trash yourself."
            a.addButton(withTitle: "Remove")
            a.addButton(withTitle: "Cancel")
            a.beginSheetModal(for: window) { response in
                guard response == .alertFirstButtonReturn, self.intel == nil || self.liveSnow != machine.id else { return }
                let wasActive = self.activeSnow == at
                self.snowMachines.removeAll { $0.id == machine.id }
                if self.snowMachines.isEmpty {
                    self.snowMachines = [SnowMachine()]
                    self.snowMachines[0].memory = NativeSnow.newMachineMemory
                }
                SnowLibrary.save(self.snowMachines, to: .standard)
                if wasActive, self.intel == nil { self.activateSnow(min(at, self.snowMachines.count - 1)) }
                self.index = self.urls.count + min(at, self.snowMachines.count - 1)
                self.refresh()
            }
            return
        }
        #endif
        guard !busy, let folder = selected else { return }
        let a = NSAlert()
        a.messageText = PT("Move this %@ machine to the Trash?", system(folder))
        a.informativeText = PT("Its disk and saved files go to the Mac’s Trash. Your install DVD image is kept.")
        a.addButton(withTitle: PT("Move to Trash"))
        a.addButton(withTitle: PT("Cancel"))
        a.beginSheetModal(for: window) {
            if $0 == .alertFirstButtonReturn {
                self.work {
                    try self.library.trash(folder)
                    self.state(PT("Moved to the Trash."))
                }
            }
        }
    }
    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        if let intel, intel.isRunning {
            let alert = NSAlert()
            #if SNOW_PRIMARY
            alert.messageText = "Shut down Snow Leopard and quit Ptolemy?"
            alert.informativeText = intel.environment?["PT_XNU_OVERLAY"] == nil
                ? "Temporary session changes will be discarded. Ptolemy waits for Snow Leopard to shut down."
                : "Applications may ask you to save changes. Ptolemy waits for Snow Leopard to shut down."
            alert.addButton(withTitle: "Shut Down and Quit")
            alert.addButton(withTitle: "Cancel")
            quitAfterSnow = alert.runModal() == .alertFirstButtonReturn
            if quitAfterSnow { sendSnowCommand("quit-shutdown", to: intel) }
            #else
            alert.messageText = "Close the Snow Leopard window before quitting Ptolemy."
            alert.runModal()
            #endif
            return .terminateCancel
        }
        guard busy else { return .terminateNow }
        let sys = system(running)
        let a = NSAlert()
        a.messageText = PT("Shut down %@ and quit Ptolemy?", sys)
        a.informativeText =
            PT("%@ shuts down as from its Apple menu; its applications may ask you to save first. Ptolemy quits when %@ has stopped.", sys, sys)
        a.addButton(withTitle: PT("Shut Down and Quit"))
        a.addButton(withTitle: PT("Cancel"))
        // SIGHUP asks Tiger to shut down (stand_window_macos.m); SIGTERM would stop it at once and lose its unwritten data.
        if a.runModal() == .alertFirstButtonReturn {
            quitting = true
            lock.lock()
            cancelled = true
            let child = process
            lock.unlock()
            if child?.isRunning == true { kill(child!.processIdentifier, SIGHUP) }
            state(PT("Waiting for %@ to shut down…", sys))
        }
        return .terminateCancel
    }
    /* An install image dropped anywhere on the window starts a new machine with it. */
    private func droppedImage(_ info: NSDraggingInfo) -> URL? {
        let urls =
            info.draggingPasteboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true])
            as? [URL]
        return urls?.count == 1 && !busy && intel == nil ? urls?[0] : nil
    }
    func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        guard droppedImage(sender) != nil else { return [] }
        ui.stage.dropTarget = true
        return .copy
    }
    func draggingExited(_ sender: NSDraggingInfo?) { ui.stage.dropTarget = false }
    func draggingEnded(_ sender: NSDraggingInfo) { ui.stage.dropTarget = false }
    func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        ui.stage.dropTarget = false
        guard let url = droppedImage(sender) else { return false }
        if NativeSnow.available, url.pathExtension.lowercased() == "qcow2" {
            guard intel == nil else { return false }
            openSnowFromForm(url)
        } else {
            newMachine()
            choose(url)
        }
        return true
    }
    func windowShouldClose(_ sender: NSWindow) -> Bool {
        if busy {
            NSApp.terminate(nil)
            return false
        }
        NSApp.terminate(nil)
        return true
    }
    static func main() {
        let app = NSApplication.shared
        let delegate = PtolemyApp()
        app.delegate = delegate
        withExtendedLifetime(delegate) { app.run() }
    }
}
private func directoryExists(_ url: URL) -> Bool {
    var folder: ObjCBool = false
    return FileManager.default.fileExists(atPath: url.path, isDirectory: &folder) && folder.boolValue
}
