// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher's window. Outside it is a plain macOS window: toolbar, sidebar, menus and sheets are the system's own, so they
// take the system's material (Liquid Glass on macOS 26 and later), its light and dark appearance, accent colour and
// accessibility settings. Inside, the selected machine's pane (StageView) is drawn here in the manner of that machine's
// system (Look): its ground, a strip like its menu bar, the card as its Finder window; each system's emblem comes
// from the Ptolemy design kit (assets/guest-*.png), the metal from assets/launcher-art.py. No system artwork of Mac OS X or
// Mac OS 9 is used.
import AppKit
import QuartzCore

/* The accessibility display options: the system's, or the ones a snapshot asks for (Snapshot.swift). */
enum Env {
    static var transparencyOff: Bool?, contrastUp: Bool?, motionOff: Bool?
    static var reduceTransparency: Bool {
        transparencyOff ?? NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency
    }
    static var increaseContrast: Bool { contrastUp ?? NSWorkspace.shared.accessibilityDisplayShouldIncreaseContrast }
    static var reduceMotion: Bool { motionOff ?? NSWorkspace.shared.accessibilityDisplayShouldReduceMotion }
}

enum Guest: String {  // the raw value: the system's name in the design kit (beta6 plan/design-kit)
    case tiger, leopard, panther, jaguar, puma, cheetah, os9 = "mac-os-9", bios = "ptolemy"
    init(_ identity: InstallerIdentity) {
        switch identity.system {
        case "Leopard": self = .leopard
        case "Panther": self = .panther
        case "Jaguar": self = .jaguar
        case "Puma": self = .puma
        case "Cheetah": self = .cheetah
        case "Mac OS 9": self = .os9
        case "PtolemyBIOS": self = .bios
        default: self = .tiger
        }
    }
    /* The pane's manner: 10.0 and 10.1 have their own emblems (design kit) but Jaguar's Aqua pinstripes; a machine
     * without a system Ptolemy's own emblem and the metal. */
    var look: Guest { self == .puma || self == .cheetah ? .jaguar : self == .bios ? .tiger : self }
}

enum Art {
    static func image(_ name: String) -> NSImage? {
        Bundle.main.url(forResource: name, withExtension: nil).flatMap { NSImage(contentsOf: $0) }
    }
    static let metal = image("launcher-metal.jpg")
    /* The system's emblem: assets/guest-<name>.png, 256 px (NSImage(named:) keeps it once loaded). */
    static func tile(_ guest: Guest) -> NSImage? { guest == .bios ? NSApp.applicationIconImage : NSImage(named: "guest-\(guest.rawValue)") }
    static let snowTile = image("guest-snow-leopard.png") ?? NSImage(systemSymbolName: "snowflake", accessibilityDescription: "Snow Leopard")
    /* Inside the stage: Lucida Grande, the system font of both guests (it is still installed on macOS), else the system's. */
    static let cjk = ["ja", "zh-Hans"].contains(Bundle.main.preferredLocalizations.first ?? "")
    static func font(_ size: CGFloat, bold: Bool = false) -> NSFont {
        // AppKit selects the regional glyph forms for mixed CJK and Latin text.
        if cjk { return .systemFont(ofSize: size, weight: bold ? .bold : .regular) }
        return NSFont(name: bold ? "LucidaGrande-Bold" : "LucidaGrande", size: size)
            ?? (bold ? .boldSystemFont(ofSize: size) : .systemFont(ofSize: size))
    }
    static func rgb(_ v: UInt32, _ a: CGFloat = 1) -> NSColor {
        NSColor(
            srgbRed: CGFloat(v >> 16 & 255) / 255, green: CGFloat(v >> 8 & 255) / 255, blue: CGFloat(v & 255) / 255,
            alpha: a)
    }
    /* "1.0 RC dev1": the bundle's version and the build label that tools/build-product.sh writes (PT_PRODUCT_LABEL).
     * The window's subtitle shows it. */
    static let version: String = {
        let info = Bundle.main.infoDictionary ?? [:]
        var s = (info["CFBundleShortVersionString"] as? String ?? "").replacingOccurrences(of: "b", with: " beta ")
        if let l = info["PtolemyBuildLabel"] as? String, !l.isEmpty { s += (s.isEmpty ? "" : " ") + l }  // "1.0 RC dev1"
        return s
    }()
    /* "Mac OS X Tiger 10.4.11": a system's full name, as the list and the pane show it. */
    static func fullName(_ identity: InstallerIdentity) -> String {
        identity.bios ? "PtolemyBIOS" : identity.classic ? "Mac OS 9" : identity.early ? "Mac OS X \(identity.version)" : "Mac OS X \(identity.system) \(identity.version)"
    }
    static func systemLabel(_ id: InstallerIdentity) -> String {
        id.bios ? PT("PtolemyBIOS (experimental)") : "\(fullName(id)) (\(id.build))"
    }
    /* Aspect-fill an image into r (cropped by the current clip). */
    static func fill(_ image: NSImage?, _ r: NSRect, fraction: CGFloat = 1) {
        guard let i = image, i.size.width > 0, i.size.height > 0 else { return }
        let k = max(r.width / i.size.width, r.height / i.size.height)
        let w = i.size.width * k
        let h = i.size.height * k
        i.draw(
            in: NSRect(x: r.midX - w / 2, y: r.midY - h / 2, width: w, height: h), from: .zero, operation: .sourceOver,
            fraction: fraction, respectFlipped: true, hints: nil)
    }
    /* Pinstripes: rows of a and b, step points each, from r's top. */
    static func stripes(_ r: NSRect, _ a: UInt32, _ b: UInt32, _ step: CGFloat) {
        rgb(a).setFill()
        r.fill()
        rgb(b).setFill()
        for y in stride(from: r.minY + step, to: r.maxY, by: 2 * step) {
            NSRect(x: r.minX, y: y, width: r.width, height: min(step, r.maxY - y)).fill()
        }
    }
    static func symbol(_ name: String, _ size: CGFloat, _ color: NSColor) -> NSImage? {
        let c = NSImage.SymbolConfiguration(pointSize: size, weight: .regular).applying(
            NSImage.SymbolConfiguration(paletteColors: [color]))
        return NSImage(systemSymbolName: name, accessibilityDescription: nil)?.withSymbolConfiguration(c)
    }
}

/* A floating panel over the window's content: the system's glass on macOS 26 and later, a visual-effect view before, and
 * a plain opaque view when a snapshot asks for reduced transparency (the system does that itself for the first two).
 * NSGlassEffectView is reached by name, so the same source builds with the macOS 15 SDK. content fills the panel. */
enum GlassPanel {
    static func make(_ content: NSView, radius: CGFloat) -> NSView {
        if Env.transparencyOff == true {
            let v = NSBox()
            v.boxType = .custom
            v.borderWidth = 1
            v.borderColor = .separatorColor
            v.cornerRadius = radius
            v.fillColor = .windowBackgroundColor
            v.contentViewMargins = .zero
            v.contentView = content
            return v
        }
        if let type = NSClassFromString("NSGlassEffectView") as? NSObject.Type, let glass = type.init() as? NSView,
            glass.responds(to: NSSelectorFromString("setContentView:")),
            glass.responds(to: NSSelectorFromString("setCornerRadius:"))
        {
            glass.setValue(radius, forKey: "cornerRadius")
            glass.setValue(content, forKey: "contentView")
            return glass
        }
        let v = NSVisualEffectView()
        v.material = .hudWindow
        v.blendingMode = .withinWindow
        v.state = .active
        v.wantsLayer = true
        v.layer?.cornerRadius = radius
        v.layer?.masksToBounds = true
        content.frame = v.bounds
        content.autoresizingMask = [.width, .height]
        v.addSubview(content)
        return v
    }
}

/* The stage in the manner of the machine's system (b6-c96, the owner's pick of the 1.12 mock-up): the ground as its
 * desktop and windows (brushed metal for Tiger and Panther, Leopard's slate, Jaguar's pinstripes, Platinum), a strip in
 * the manner of its menu bar along the top, and the card as one of its Finder windows - title bar, controls, body -
 * around the white well with the text. Those systems had no dark appearance: in the Mac's dark appearance only the ground
 * darkens. All of it is drawn here from gradients and lines; no artwork of Apple. */
struct Look {
    let guest: Guest, dark: Bool, contrast: Bool, opaque: Bool
    /* The card's text, on the white well. */
    var text: NSColor { Art.rgb(contrast ? 0x000000 : 0x1c1e21) }
    var dim: NSColor { contrast ? text : Art.rgb(0x4a525d) }
    var accent: NSColor { Art.rgb(guest == .os9 ? (contrast ? 0x22226e : 0x3a3a7a) : (contrast ? 0x0b3a78 : 0x245a9c)) }
    /* What stands on the ground (the dock): light on Leopard's slate and on the darkened ground. */
    var groundText: NSColor { guest == .leopard || dark ? Art.rgb(contrast ? 0xffffff : 0xf0f1f3) : text }
    var wellFill: NSColor { .white }
    var wellEdge: NSColor { contrast ? .black : Art.rgb(guest == .os9 ? 0x555555 : 0x8c929a) }
    var rule: NSColor { text.withAlphaComponent(contrast ? 0.6 : 0.14) }
    var titleHeight: CGFloat { guest == .leopard ? 36 : guest == .os9 ? 20 : 22 }
    /* A pill's gradient stops (top, above the middle, below it, bottom), ink and edge. */
    func pill(_ primary: Bool) -> (stops: [UInt32], ink: UInt32, edge: UInt32) {
        if guest == .os9 { return ([0xf6f6f6, 0xe4e4e4, 0xdadada, 0xcfcfcf], 0x000000, 0x000000) }  // Platinum's grey button
        if primary { return ([0xb4dbff, 0x5fa6ee, 0x2f82e2, 0x8fcbff], 0x04203f, 0x1a4d92) }
        return ([0xffffff, 0xeef0f3, 0xdfe2e6, 0xf8f9fa], 0x1c1e21, 0x858b94)
    }
    /* The strip along the top in the manner of the system's menu bar: the machine's name in bold, two titles, its state
     * at the right. A picture only: the commands are in the Mac's own menus and in the dock. */
    func paintMenuStrip(_ r: NSRect, name: String, state: String) {
        switch guest {
        case .jaguar, .puma, .cheetah: Art.stripes(r, 0xffffff, 0xf1f1f1, 2)
        case .panther: NSGradient(colors: [Art.rgb(0xffffff), Art.rgb(0xf2f2f2)])?.draw(in: r, angle: 90)
        case .tiger, .bios:
            NSGradient(colors: [0xfdfdfd, 0xefefef, 0xe1e1e1, 0xececec].map { Art.rgb($0) }, atLocations: [0, 0.5, 0.51, 1],
                colorSpace: .sRGB)?.draw(in: r, angle: 90)
        case .leopard:  // translucent over the slate
            NSGradient(colors: [NSColor(white: 1, alpha: opaque ? 1 : 0.78), NSColor(white: 0.91, alpha: opaque ? 1 : 0.62)])?
                .draw(in: r, angle: 90)
        case .os9:
            Art.rgb(0xdddddd).setFill()
            r.fill()
            NSColor.white.setFill()
            NSRect(x: r.minX, y: r.minY, width: r.width, height: 1).fill()
        }
        let line: [Guest: UInt32] = [.jaguar: 0x8f8f8f, .panther: 0x9ea2a8, .tiger: 0x6f6f6f, .os9: 0x555555]
        (guest == .leopard ? NSColor(white: 0, alpha: 0.35) : Art.rgb(line[guest] ?? 0)).setFill()
        NSRect(x: r.minX, y: r.maxY - 1, width: r.width, height: 1).fill(using: .sourceOver)
        func font(_ bold: Bool) -> NSFont {
            guest == .os9 ? .systemFont(ofSize: 12, weight: bold ? .heavy : .semibold) : Art.font(13, bold: bold)
        }
        /* The machine's name in bold, no menu titles: they would look like menus and do nothing (the owner, 1.12; lost
         * after dev1, the owner 2.12); the commands are in the Mac's own menus and in the dock. */
        let n: [NSAttributedString.Key: Any] = [.font: font(true), .foregroundColor: NSColor.black]
        (name as NSString).draw(at: NSPoint(x: r.minX + 14, y: r.midY - (name as NSString).size(withAttributes: n).height / 2), withAttributes: n)
        let a: [NSAttributedString.Key: Any] = [.font: font(false), .foregroundColor: Art.rgb(0x3b3b3b)]
        let z = (state as NSString).size(withAttributes: a)
        (state as NSString).draw(at: NSPoint(x: r.maxX - 14 - z.width, y: r.midY - z.height / 2), withAttributes: a)
    }
    /* The card as one of the system's Finder windows; r is the whole window, its title bar at the top. */
    func paintWindow(_ r: NSRect, title: String) {
        let t = titleHeight, radius: CGFloat = guest == .os9 ? 0 : 6, bar = NSRect(x: r.minX, y: r.minY, width: r.width, height: t)
        let shape = NSBezierPath(roundedRect: r, xRadius: radius, yRadius: radius)
        NSGraphicsContext.saveGraphicsState()
        let shadow = NSShadow()  // a flipped view: a positive height goes down
        shadow.shadowColor = NSColor(white: 0, alpha: guest == .os9 ? 0.22 : guest == .leopard ? 0.55 : 0.32)
        shadow.shadowOffset = guest == .os9 ? NSSize(width: 3, height: 4) : NSSize(width: 0, height: 8)
        shadow.shadowBlurRadius = guest == .os9 ? 0 : guest == .leopard ? 18 : 12
        shadow.set()
        Art.rgb(0xdddddd).setFill()
        shape.fill()
        NSGraphicsContext.restoreGraphicsState()
        NSGraphicsContext.saveGraphicsState()
        shape.addClip()
        switch guest {
        case .jaguar, .puma, .cheetah: Art.stripes(r, 0xf6f6f6, 0xececec, 2)
        case .panther, .tiger, .bios:
            Art.rgb(guest == .panther ? 0xdcdfe3 : 0xc4c8cd).setFill()
            r.fill()
            Art.fill(Art.metal, r, fraction: guest == .panther ? 0.35 : 0.55)
        case .leopard:
            Art.rgb(0xe8e8e8).setFill()
            r.fill()
            NSGradient(colors: [Art.rgb(0xd6d6d6), Art.rgb(0xa9a9a9)])?.draw(in: bar, angle: 90)
        case .os9:
            Art.rgb(0xdddddd).setFill()
            r.fill()
        }
        if guest != .panther && guest != .tiger {  // metal runs on into the body; the others draw the bar's lower edge
            Art.rgb(guest == .leopard ? 0x6a6a6a : guest == .os9 ? 0x777777 : 0xa9a9a9).setFill()
            NSRect(x: r.minX, y: bar.maxY - 1, width: r.width, height: 1).fill()
        }
        NSGraphicsContext.restoreGraphicsState()
        let edges: [Guest: UInt32] = [.jaguar: 0x7d7d7d, .panther: 0x7e848c, .tiger: 0x6d737b, .leopard: 0x5d5d5d, .os9: 0x000000]
        Art.rgb(edges[guest] ?? 0).setStroke()
        let edge = NSBezierPath(roundedRect: r.insetBy(dx: 0.5, dy: 0.5), xRadius: radius, yRadius: radius)
        edge.lineWidth = 1
        edge.stroke()
        let a: [NSAttributedString.Key: Any] = [
            .font: guest == .os9 ? NSFont.systemFont(ofSize: 12, weight: .bold) : Art.font(13), .foregroundColor: Art.rgb(0x222222),
        ]
        let z = (title as NSString).size(withAttributes: a)
        let tx = (r.midX - z.width / 2).rounded(), ty = guest == .leopard ? bar.minY + 4 : bar.midY - z.height / 2
        if guest == .os9 {  // Platinum: a close box, stripes either side of the title, the zoom and collapse boxes
            let y = bar.midY - 5.5
            func box(_ x: CGFloat) {
                let b = NSRect(x: x, y: y, width: 11, height: 11)
                NSGradient(colors: [.white, Art.rgb(0xb5b5b5)])?.draw(in: b, angle: 90)
                Art.rgb(0x444444).setStroke()
                NSBezierPath(rect: b.insetBy(dx: 0.5, dy: 0.5)).stroke()
            }
            box(r.minX + 6)
            box(r.maxX - 34)
            box(r.maxX - 17)
            Art.stripes(NSRect(x: r.minX + 23, y: y, width: max(0, tx - 6 - r.minX - 23), height: 11), 0xf4f4f4, 0x9a9a9a, 1)
            let rx = tx + z.width + 6
            Art.stripes(NSRect(x: rx, y: y, width: max(0, r.maxX - 40 - rx), height: 11), 0xf4f4f4, 0x9a9a9a, 1)
        } else {  // the three buttons; in a flipped view the light sits at -y
            let colours: [(UInt32, UInt32, UInt32)] = [(0xffd9d6, 0xe2463f, 0xa61e19), (0xfff1c9, 0xe9b32b, 0xa8760d), (0xdff7d6, 0x4fb33d, 0x23731a)]
            for (i, c) in colours.enumerated() {
                let o = NSRect(x: r.minX + 9 + CGFloat(i) * 19, y: guest == .leopard ? bar.minY + 5 : bar.midY - 6, width: 12, height: 12)
                let p = NSBezierPath(ovalIn: o)
                NSGradient(colors: [Art.rgb(c.0), Art.rgb(c.1), Art.rgb(c.2)], atLocations: [0, 0.6, 1], colorSpace: .sRGB)?
                    .draw(in: p, relativeCenterPosition: NSPoint(x: 0, y: -0.45))
                NSColor(white: 0, alpha: 0.45).setStroke()
                p.lineWidth = 0.5
                p.stroke()
            }
        }
        var shade = a
        if guest != .jaguar && guest != .os9 {
            let s = NSShadow()
            s.shadowColor = NSColor(white: 1, alpha: 0.7)
            s.shadowOffset = NSSize(width: 0, height: 1)
            shade[.shadow] = s
        }
        (title as NSString).draw(at: NSPoint(x: tx, y: ty), withAttributes: shade)
    }
    func paintStage(_ r: NSRect) {
        NSGraphicsContext.saveGraphicsState()
        NSBezierPath(rect: r).addClip()
        switch guest {
        case .jaguar, .puma, .cheetah, .os9:
            /* Jaguar: Aqua's white with fine grey pinstripes; Mac OS 9: Platinum's flat light grey with a pinstriped band */
            Art.rgb(dark ? 0x2c2e32 : guest == .os9 ? 0xdcdcdc : 0xf2f2f2).setFill()
            r.fill()
            let step: CGFloat = guest == .os9 ? 2 : 4
            NSColor(white: dark ? 1 : 0, alpha: guest == .os9 ? 0.07 : 0.045).setFill()
            for y in stride(from: r.minY, to: guest == .os9 ? min(r.maxY, r.minY + 22) : r.maxY, by: step) {
                NSRect(x: r.minX, y: y, width: r.width, height: 1).fill(using: .sourceOver)
            }
        case .tiger, .panther, .bios:
            Art.rgb(dark ? 0x3a3d41 : 0xb9bcc1).setFill()
            r.fill()
            Art.fill(Art.metal, r)
            if guest == .panther && !dark {  // Panther's metal: lighter and cooler than Tiger's
                Art.rgb(0xeef2f8, 0.30).setFill()
                r.fill(using: .sourceOver)
            }
            if dark {
                Art.rgb(0x1e2023, 0.74).setFill()
                r.fill(using: .sourceOver)
            }
            NSGradient(colors: [
                NSColor(white: 1, alpha: dark ? 0.06 : 0.26), NSColor(white: 1, alpha: 0),
                NSColor(white: 0, alpha: dark ? 0.22 : 0.10),
            ])?.draw(in: r, angle: 90)
        case .leopard:
            NSGradient(colors: [Art.rgb(dark ? 0x3b3e44 : 0x767b84), Art.rgb(dark ? 0x1d1f23 : 0x484c54)])?.draw(
                in: r, angle: 90)
        }
        NSGraphicsContext.restoreGraphicsState()
    }
}

/* What the stage shows; PtolemyApp fills it from the selected machine. */
struct StageModel {
    var guest: Guest?  // nil: no machine is selected
    var status = "", name = "", system = "", specs = "", note = "", primary = ""
    var shared = PT("Clipboard, dropped files, sound"), network = PT("On · Web gateway on")
    var primaryEnabled = true, actionsEnabled = false, busy = false, snow = false
    var snowNetwork = "", snowSharing = ""
}
struct RowModel {
    var guest: Guest?
    var name = "", system = "", state = ""
    var running = false, snow = false
}

/* A capsule button in the guest's manner: Aqua's gloss with a hard line across the middle. primary: the one action that
 * matters. A real NSButton: keyboard, focus ring and VoiceOver are the system's. */
final class PillButton: NSButton {
    let primary: Bool
    var look = Look(guest: .tiger, dark: false, contrast: false, opaque: false) { didSet { needsDisplay = true } }
    init(_ title: String, primary: Bool, target: AnyObject?, action: Selector?) {
        self.primary = primary
        super.init(frame: .zero)
        self.title = title
        self.target = target
        self.action = action
        isBordered = false
        setButtonType(.momentaryPushIn)
        focusRingType = .exterior
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }
    override var isFlipped: Bool { true }
    private var capsule: NSBezierPath {
        let b = bounds.insetBy(dx: 0.5, dy: 0.5)
        return NSBezierPath(roundedRect: b, xRadius: b.height / 2, yRadius: b.height / 2)
    }
    override var intrinsicContentSize: NSSize {
        let w = (title as NSString).size(withAttributes: [.font: Art.font(13)]).width
        return NSSize(width: max(ceil(w) + 44, 96), height: 30)
    }
    override var focusRingMaskBounds: NSRect { bounds }
    override func drawFocusRingMask() { capsule.fill() }
    override func draw(_ dirty: NSRect) {
        let b = bounds.insetBy(dx: 0.5, dy: 0.5), p = capsule, c = look.pill(primary)
        guard let g = NSGraphicsContext.current?.cgContext else { return }
        g.saveGState()
        if !isEnabled { g.setAlpha(0.45) }
        g.beginTransparencyLayer(auxiliaryInfo: nil)
        NSGraphicsContext.saveGraphicsState()
        p.addClip()
        NSGradient(colors: c.stops.map { Art.rgb($0) }, atLocations: [0, 0.5, 0.51, 1], colorSpace: .sRGB)?.draw(
            in: b, angle: 90)
        /* The light on the upper half: a soft lozenge under the top edge. */
        let shine = NSRect(x: b.minX + b.height * 0.3, y: b.minY + 1.5, width: b.width - b.height * 0.6, height: b.height * 0.42)
        NSGradient(colors: [NSColor(white: 1, alpha: look.contrast ? 0 : 0.62), NSColor(white: 1, alpha: 0.04)])?.draw(
            in: NSBezierPath(roundedRect: shine, xRadius: shine.height / 2, yRadius: shine.height / 2), angle: 90)
        if isHighlighted {
            NSColor(white: 0, alpha: 0.22).setFill()
            b.fill(using: .sourceOver)
        }
        NSGraphicsContext.restoreGraphicsState()
        (look.contrast ? look.wellEdge : Art.rgb(c.edge)).setStroke()
        p.lineWidth = look.contrast ? 1.5 : 1
        p.stroke()
        let shadow = NSShadow()
        shadow.shadowColor = c.ink == 0xffffff ? NSColor(white: 0, alpha: 0.45) : NSColor(white: 1, alpha: 0.5)
        shadow.shadowOffset = NSSize(width: 0, height: c.ink == 0xffffff ? 1 : -1)
        shadow.shadowBlurRadius = 0
        let a: [NSAttributedString.Key: Any] = [.font: Art.font(13), .foregroundColor: Art.rgb(c.ink), .shadow: shadow]
        let s = (title as NSString).size(withAttributes: a)
        (title as NSString).draw(
            at: NSPoint(x: bounds.midX - s.width / 2, y: bounds.midY - s.height / 2 - 0.5), withAttributes: a)
        g.endTransparencyLayer()
        g.restoreGState()
    }
}

/* One action in the dock: a symbol over its caption. */
final class DockItem: NSButton {
    let symbol: String
    var look = Look(guest: .tiger, dark: false, contrast: false, opaque: false) { didSet { needsDisplay = true } }
    init(_ title: String, symbol: String, target: AnyObject?, action: Selector?) {
        self.symbol = symbol
        super.init(frame: .zero)
        self.title = title
        self.target = target
        self.action = action
        isBordered = false
        setButtonType(.momentaryPushIn)
        focusRingType = .exterior
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }
    override var isFlipped: Bool { true }
    override var focusRingMaskBounds: NSRect { bounds.insetBy(dx: 4, dy: 4) }
    override func drawFocusRingMask() {
        NSBezierPath(roundedRect: bounds.insetBy(dx: 4, dy: 4), xRadius: 6, yRadius: 6).fill()
    }
    var symbolRect: NSRect { NSRect(x: bounds.midX - 22, y: 2, width: 44, height: 40) }
    func image(_ alpha: CGFloat = 1) -> NSImage? { Art.symbol(symbol, 30, look.groundText.withAlphaComponent(alpha)) }
    /// Where the symbol is drawn: centred in symbolRect, never scaled up. Its foot is where it stands on Leopard's shelf.
    func symbolFrame(_ i: NSImage) -> NSRect {
        let k = min(symbolRect.width / max(i.size.width, 1), symbolRect.height / max(i.size.height, 1), 1)
        let w = i.size.width * k, h = i.size.height * k
        return NSRect(x: symbolRect.midX - w / 2, y: symbolRect.maxY - h, width: w, height: h)
    }
    override func draw(_ dirty: NSRect) {
        // Switched off: still 3:1 against Leopard's slate (0.38 gave 2.2:1 - grey on grey).
        let f: CGFloat = !isEnabled ? (look.contrast ? 0.75 : 0.55) : isHighlighted ? 0.6 : 1
        if let i = image() {
            i.draw(in: symbolFrame(i), from: .zero, operation: .sourceOver, fraction: f, respectFlipped: true, hints: nil)
        }
        let a: [NSAttributedString.Key: Any] = [.font: Art.font(11), .foregroundColor: look.groundText.withAlphaComponent(f)]
        let s = (title as NSString).size(withAttributes: a)
        (title as NSString).draw(at: NSPoint(x: bounds.midX - s.width / 2, y: bounds.height - s.height - 3), withAttributes: a)
    }
}

/* The dock of the machine's actions: a flat translucent strip, Platinum's grey one, or Leopard's shelf with the symbols'
 * reflections. */
final class DockView: NSView {
    let items: [DockItem]
    var look = Look(guest: .tiger, dark: false, contrast: false, opaque: false) {
        didSet {
            items.forEach { $0.look = look }
            needsDisplay = true
        }
    }
    static let itemWidth: CGFloat = 120, height: CGFloat = 84
    init(_ items: [DockItem]) {
        self.items = items
        super.init(frame: .zero)
        items.forEach(addSubview)
        setAccessibilityRole(.toolbar)
        setAccessibilityLabel(PT("Machine actions"))
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }
    override var isFlipped: Bool { true }
    var fittingWidth: CGFloat { CGFloat(items.count) * DockView.itemWidth + 24 }
    override func layout() {
        super.layout()
        for (i, item) in items.enumerated() {
            item.frame = NSRect(x: 12 + CGFloat(i) * DockView.itemWidth, y: 0, width: DockView.itemWidth, height: bounds.height)
        }
    }
    override func draw(_ dirty: NSRect) {
        let b = bounds.insetBy(dx: 0.5, dy: 0.5)
        if look.guest == .os9 && !look.dark {  // Platinum: square, grey, a light top-left edge
            Art.rgb(0xdddddd).setFill()
            b.fill()
            Art.rgb(0x555555).setStroke()
            NSBezierPath(rect: b).stroke()
            NSColor.white.setFill()
            NSRect(x: b.minX + 1, y: b.minY + 1, width: b.width - 2, height: 1).fill()
            return
        }
        if look.guest != .leopard {
            let p = NSBezierPath(roundedRect: b, xRadius: 5, yRadius: 5)
            (look.opaque
                ? Art.rgb(look.dark ? 0x2a2c30 : 0xdfe2e6) : NSColor(white: 1, alpha: look.dark ? 0.08 : 0.34)).setFill()
            p.fill()
            (look.contrast ? look.wellEdge : NSColor(white: 1, alpha: look.dark ? 0.22 : 0.80)).setStroke()
            p.lineWidth = 1
            p.stroke()
            return
        }
        /* The shelf: seen from above, its far edge shorter than the near one; a bright line along the far edge. The
         * symbols stand on it (their feet a little past the far edge, as on Leopard's Dock), their captions are under it. */
        let top = b.minY + 37, foot = b.minY + 64, lean: CGFloat = 20
        let shelf = NSBezierPath()
        shelf.move(to: NSPoint(x: b.minX + lean, y: top))
        shelf.line(to: NSPoint(x: b.maxX - lean, y: top))
        shelf.line(to: NSPoint(x: b.maxX, y: foot))
        shelf.line(to: NSPoint(x: b.minX, y: foot))
        shelf.close()
        if look.opaque {
            Art.rgb(look.dark ? 0x34373c : 0x5a5e66).setFill()
            shelf.fill()
        } else {
            NSGradient(colors: [NSColor(white: 1, alpha: 0.26), NSColor(white: 1, alpha: 0.08)])?.draw(in: shelf, angle: 90)
        }
        NSColor(white: 1, alpha: look.contrast ? 1 : 0.55).setFill()
        NSRect(x: b.minX + lean, y: top, width: b.width - 2 * lean, height: 1).fill(using: .sourceOver)
        if look.contrast || look.opaque { return }
        NSGraphicsContext.saveGraphicsState()
        shelf.addClip()
        for item in items {
            /* The reflection: the symbol again, upside down under its own foot (an image drawn unflipped in a flipped view). */
            guard let i = item.image() else { continue }
            let s = item.symbolFrame(i)
            i.draw(
                in: NSRect(x: item.frame.minX + s.minX, y: s.maxY + 1, width: s.width, height: s.height),
                from: .zero, operation: .sourceOver, fraction: 0.16, respectFlipped: false, hints: nil)
        }
        NSGraphicsContext.restoreGraphicsState()
    }
}

/* The selected machine's pane, in the manner of its system. */
final class StageView: NSView {
    private(set) var model = StageModel()
    var dropTarget = false {
        didSet {
            // In the view tree only while an image is over the window: drawn off screen, hidden glass still shows.
            if dropTarget { addSubview(badge) } else { badge.removeFromSuperview() }
            needsDisplay = true
        }
    }
    let primary: PillButton, dock: DockView
    private let status = NSTextField(labelWithString: ""), name = NSTextField(labelWithString: ""),
        system = NSTextField(labelWithString: ""), specs = NSTextField(wrappingLabelWithString: ""),
        note = NSTextField(wrappingLabelWithString: ""), sharedHead = NSTextField(labelWithString: PT("SHARED WITH THE MAC")),
        sharedText = NSTextField(wrappingLabelWithString: PT("Clipboard, dropped files, sound")),
        netHead = NSTextField(labelWithString: PT("NETWORK")), netText = NSTextField(labelWithString: PT("On · Web gateway on")),
        hint = NSTextField(wrappingLabelWithString: PT("Drop a Mac OS 9, Jaguar, Panther, Tiger or Leopard install disc image here")),
        spinner = NSProgressIndicator(), plate = NSImageView()
    private let badge: NSView
    init(target: AnyObject?) {
        primary = PillButton(PT("New Machine…"), primary: true, target: target, action: #selector(PtolemyApp.primaryAction))
        dock = DockView([
            DockItem(PT("Settings…"), symbol: "gearshape", target: target, action: #selector(PtolemyApp.settings)),
            DockItem(PT("Show in Finder"), symbol: "folder", target: target, action: #selector(PtolemyApp.reveal)),
            DockItem(PT("Web Pages…"), symbol: "globe", target: target, action: #selector(PtolemyApp.aboutWeb)),
            DockItem(PT("Move to Trash…"), symbol: "trash", target: target, action: #selector(PtolemyApp.remove)),
        ])
        let word = NSTextField(labelWithString: PT("Drop to add a machine"))
        word.font = .systemFont(ofSize: 15, weight: .semibold)
        word.alignment = .center
        let holder = NSView(frame: NSRect(x: 0, y: 0, width: 320, height: 44))
        word.frame = NSRect(x: 0, y: 12, width: 320, height: 20)
        word.autoresizingMask = [.width]
        holder.addSubview(word)
        badge = GlassPanel.make(holder, radius: 22)
        super.init(frame: NSRect(x: 0, y: 0, width: 790, height: 680))
        wantsLayer = true
        primary.keyEquivalent = "\r"
        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.isDisplayedWhenStopped = false
        plate.imageScaling = .scaleProportionallyUpOrDown
        plate.setAccessibilityElement(false)
        hint.alignment = .center
        note.maximumNumberOfLines = 2
        specs.maximumNumberOfLines = 2
        sharedText.maximumNumberOfLines = 2
        [status, name, system, specs, note, sharedHead, sharedText, netHead, netText, hint].forEach {
            $0.lineBreakMode = $0 === note || $0 === hint || $0 === specs || $0 === sharedText ? .byWordWrapping : .byTruncatingTail
            addSubview($0)
        }
        [plate, primary, spinner, dock].forEach(addSubview)
        apply(animated: false)
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }
    override var isFlipped: Bool { true }
    var look: Look {
        Look(
            guest: (model.guest ?? .tiger).look, dark: effectiveAppearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua,
            contrast: Env.increaseContrast, opaque: Env.reduceTransparency)
    }
    func show(_ m: StageModel) {
        let changed = m.guest != model.guest
        model = m
        apply(animated: changed)
    }
    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        apply(animated: false)
    }
    private func apply(animated: Bool) {
        let k = look
        if animated && !Env.reduceMotion && window != nil {  // a short cross-fade when the system, and so the look, changes
            let t = CATransition()
            t.type = .fade
            t.duration = 0.18
            layer?.add(t, forKey: "look")
        }
        func set(_ l: NSTextField, _ s: String, _ size: CGFloat, _ bold: Bool, _ color: NSColor) {
            l.stringValue = s
            l.toolTip = s.isEmpty ? nil : s
            l.font = Art.font(size, bold: bold)
            l.textColor = color
        }
        set(status, model.status.uppercased(), 11, true, k.accent)
        set(name, model.name, 26, true, k.text)
        set(system, model.system, 13, false, k.text)
        set(specs, model.specs, 12, false, k.dim)
        set(note, model.note, 11, false, k.dim)
        set(sharedHead, sharedHead.stringValue, 10, true, k.dim)
        set(sharedText, model.snow ? model.snowSharing : model.shared, 12, false, k.text)
        set(netHead, netHead.stringValue, 10, true, k.dim)
        set(netText, model.snow ? model.snowNetwork : model.network, 12, false, k.text)
        set(hint, hint.stringValue, 12, false, k.dim)
        primary.title = model.primary
        primary.isEnabled = model.primaryEnabled
        primary.look = k
        dock.look = k
        dock.items.forEach { $0.isEnabled = model.actionsEnabled }
        let has = model.guest != nil
        plate.image = model.snow ? Art.snowTile : model.guest.flatMap(Art.tile)
        plate.isHidden = !has
        hint.isHidden = has
        dock.isHidden = !has
        [sharedHead, sharedText, netHead, netText].forEach { $0.isHidden = !has || (model.snow && model.snowNetwork.isEmpty) }
        dock.items.last?.title = model.snow ? PT("Remove…") : PT("Move to Trash…")
        if model.busy { spinner.startAnimation(nil) } else { spinner.stopAnimation(nil) }
        spinner.appearance = NSAppearance(named: .aqua)  // on the white well
        needsLayout = true
        needsDisplay = true
    }
    /* Under the toolbar the pane goes on (full-size content); its own content - the well and, below it, the dock - sits
     * in the middle of what is left under the safe area. */
    private var well: NSRect {
        let has = model.guest != nil, top = safeAreaInsets.top + (has ? Self.strip : 0), frame = has ? look.titleHeight + 12 : 0
        let h: CGFloat = has ? 286 : 204, group = h + (has ? frame + 12 + 24 + DockView.height : 0)
        return NSRect(
            x: 24, y: top + max(20, ((bounds.height - top - group) / 2).rounded() - 10) + frame, width: bounds.width - 48, height: h)
    }
    static let strip: CGFloat = 22  // the menu strip's height
    private var showsTile: Bool { well.width >= 594 }
    private var side: NSRect {  // the tile, or the place to drop an image
        let w = well
        return NSRect(x: w.maxX - 24 - 132, y: w.minY + 24, width: 132, height: 132)
    }
    override func draw(_ dirty: NSRect) {
        let k = look, w = well.insetBy(dx: 0.5, dy: 0.5)
        k.paintStage(bounds)
        var radius: CGFloat = 9
        if model.guest != nil {
            k.paintMenuStrip(NSRect(x: 0, y: safeAreaInsets.top, width: bounds.width, height: Self.strip), name: model.name, state: model.status)
            let t = k.titleHeight
            k.paintWindow(NSRect(x: w.minX - 12, y: w.minY - 12 - t, width: w.width + 24, height: w.height + 24 + t), title: model.name)
            radius = k.guest == .panther || k.guest == .tiger ? 4 : 0
        }
        let p = NSBezierPath(roundedRect: w, xRadius: radius, yRadius: radius)
        k.wellFill.setFill()
        p.fill()
        k.wellEdge.setStroke()
        p.lineWidth = k.contrast ? 1.5 : 1
        p.stroke()
        if model.guest != nil {
            k.rule.setFill()
            NSRect(x: w.minX + 24, y: w.minY + 218, width: w.width - 48, height: 1).fill(using: .sourceOver)
        } else if showsTile {
            let d = NSBezierPath(roundedRect: side.insetBy(dx: 0.5, dy: 0.5), xRadius: 14, yRadius: 14)
            d.setLineDash([5, 4], count: 2, phase: 0)
            k.dim.setStroke()
            d.lineWidth = 1.5
            d.stroke()
        }
        if dropTarget {
            let r = NSBezierPath(roundedRect: bounds.insetBy(dx: 6, dy: 6), xRadius: 12, yRadius: 12)
            NSColor.controlAccentColor.setStroke()
            r.lineWidth = 3
            r.stroke()
        }
    }
    override func layout() {
        super.layout()
        let w = well, s = side, x = w.minX + 24
        let wide = showsTile  // a narrow pane keeps the text and gives up the tile
        let tw = w.width - 48 - (wide ? s.width + 24 : 0)
        plate.frame = s
        plate.isHidden = !wide || model.guest == nil
        let hintSize = hint.cell?.cellSize(forBounds: s.insetBy(dx: 8, dy: 0)) ?? s.size
        let hintHeight = min(116, ceil(hintSize.height) + 2)
        hint.frame = NSRect(x: s.minX + 8, y: s.midY - hintHeight / 2, width: 116, height: hintHeight)
        hint.isHidden = !wide || model.guest != nil
        status.frame = NSRect(x: x, y: w.minY + 21, width: tw, height: 18)
        name.frame = NSRect(x: x, y: w.minY + 40, width: tw, height: 34)
        system.frame = NSRect(x: x, y: w.minY + 78, width: tw, height: 18)
        let empty = model.guest == nil && model.system.isEmpty
        let offset: CGFloat = empty ? 0 : 16
        specs.frame = NSRect(x: x, y: w.minY + (empty ? 78 : 98), width: tw, height: empty ? 46 : 38)
        let ps = primary.intrinsicContentSize
        primary.frame = NSRect(x: x, y: w.minY + 126 + offset, width: ps.width, height: ps.height)
        spinner.frame = NSRect(x: primary.frame.maxX + 12, y: w.minY + 133 + offset, width: 16, height: 16)
        note.frame = NSRect(x: x, y: w.minY + 162 + offset, width: w.width - 48, height: 36)
        let half = (w.width - 48) / 2
        sharedHead.frame = NSRect(x: x, y: w.minY + 230, width: half - 12, height: 17)
        sharedText.frame = NSRect(x: x, y: w.minY + 248, width: half - 12, height: 34)
        netHead.frame = NSRect(x: x + half, y: w.minY + 230, width: half - 12, height: 17)
        netText.frame = NSRect(x: x + half, y: w.minY + 249, width: half - 12, height: 22)
        let dw = min(dock.fittingWidth, bounds.width - 48)
        dock.frame = NSRect(x: ((bounds.width - dw) / 2).rounded(), y: w.maxY + 36, width: dw, height: DockView.height)
        badge.frame = NSRect(x: bounds.midX - 160, y: bounds.midY - 22, width: 320, height: 44)
    }
}

/* One machine in the sidebar: its system's tile, its name, the system's full name with the build, its state. */
final class MachineCell: NSTableCellView {
    private let tile = NSImageView(), name = NSTextField(labelWithString: ""), system = NSTextField(labelWithString: ""),
        state = NSTextField(labelWithString: ""), dot = NSImageView()
    override init(frame: NSRect) {
        super.init(frame: frame)
        name.font = .systemFont(ofSize: NSFont.systemFontSize, weight: .semibold)
        system.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        state.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        system.textColor = .secondaryLabelColor
        state.textColor = .secondaryLabelColor
        [name, system, state].forEach { $0.lineBreakMode = .byTruncatingTail }
        tile.imageScaling = .scaleProportionallyUpOrDown
        tile.setAccessibilityElement(false)
        dot.image = NSImage(systemSymbolName: "circle.fill", accessibilityDescription: PT("Running"))
        dot.contentTintColor = .systemGreen
        dot.symbolConfiguration = NSImage.SymbolConfiguration(pointSize: 8, weight: .regular)
        let text = NSStackView(views: [name, system, state])
        text.orientation = .vertical
        text.alignment = .leading
        text.spacing = 1
        let row = NSStackView(views: [tile, text, dot])
        row.spacing = 10
        row.translatesAutoresizingMaskIntoConstraints = false
        addSubview(row)
        textField = name
        imageView = tile
        text.setContentHuggingPriority(.defaultLow, for: .horizontal)
        text.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        NSLayoutConstraint.activate([
            tile.widthAnchor.constraint(equalToConstant: 40), tile.heightAnchor.constraint(equalToConstant: 40),
            row.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 4),
            row.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -6),
            row.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }
    func show(_ m: RowModel) {
        name.stringValue = m.name
        system.stringValue = m.system
        state.stringValue = m.state
        tile.image = m.snow ? Art.snowTile : (m.guest.flatMap(Art.tile) ?? NSImage(systemSymbolName: "questionmark.square.dashed", accessibilityDescription: nil))
        dot.isHidden = !m.running
    }
}

/* The sidebar: the machines in the system's source list (selection, arrow keys, VoiceOver are the table's own). */
final class SidebarController: NSViewController, NSTableViewDataSource, NSTableViewDelegate {
    private let table = NSTableView(), scroll = NSScrollView()
    private let foot = NSTextField(wrappingLabelWithString: NativeSnow.available
        ? PT("Drop an installer or a Snow Leopard disk (.qcow2) here to open it.")
        : PT("Drop a Mac OS 9, Jaguar, Panther, Tiger or Leopard install disc image onto the window to add a machine."))
    private var rows = [RowModel](), setting = false
    var selected: ((Int) -> Void)?
    var moved: ((Int, Int) -> Void)?  // a row dragged from one place to the gap before another
    /* Snapshots: no sidebar material and no vibrant rows - drawn off screen those come out as a hole in the window. */
    var flat = false
    var geometry: String { "\(table.numberOfRows) rows, table \(table.frame), drawn rows \(table.rows(in: table.visibleRect))" }
    override func loadView() {
        let v = NSView(frame: NSRect(x: 0, y: 0, width: 250, height: 680))
        let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("machine"))
        column.resizingMask = .autoresizingMask
        table.addTableColumn(column)
        table.headerView = nil
        table.style = flat ? .inset : .sourceList
        if flat { table.backgroundColor = .clear }
        table.rowHeight = 62
        table.allowsEmptySelection = false
        table.allowsMultipleSelection = false
        table.dataSource = self
        table.delegate = self
        table.setAccessibilityLabel(PT("Machines"))
        table.registerForDraggedTypes([.ptMachineRow])
        table.draggingDestinationFeedbackStyle = .gap
        scroll.documentView = table
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        scroll.automaticallyAdjustsContentInsets = true
        foot.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        foot.textColor = .secondaryLabelColor
        foot.alignment = .center
        [scroll, foot].forEach {
            $0.translatesAutoresizingMaskIntoConstraints = false
            v.addSubview($0)
        }
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: v.topAnchor), scroll.leadingAnchor.constraint(equalTo: v.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: v.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: foot.topAnchor, constant: -8),
            foot.leadingAnchor.constraint(equalTo: v.leadingAnchor, constant: 16),
            foot.trailingAnchor.constraint(equalTo: v.trailingAnchor, constant: -16),
            foot.bottomAnchor.constraint(equalTo: v.bottomAnchor, constant: -14),
        ])
        view = v
    }
    func set(_ list: [RowModel], selected index: Int) {
        _ = view
        setting = true
        rows = list
        table.reloadData()
        if list.indices.contains(index) { table.selectRowIndexes(IndexSet(integer: index), byExtendingSelection: false) }
        setting = false
    }
    func numberOfRows(in tableView: NSTableView) -> Int { rows.count }
    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        let id = NSUserInterfaceItemIdentifier("cell")
        let cell = tableView.makeView(withIdentifier: id, owner: self) as? MachineCell ?? MachineCell(frame: .zero)
        cell.identifier = id
        cell.show(rows[row])
        return cell
    }
    func tableViewSelectionDidChange(_ notification: Notification) {
        if !setting && table.selectedRow >= 0 { selected?(table.selectedRow) }
    }
    /* Rows are rearranged by dragging; a disc image dropped on the window is not a row and goes to the window. */
    func tableView(_ tableView: NSTableView, pasteboardWriterForRow row: Int) -> NSPasteboardWriting? {
        guard rows.indices.contains(row) else { return nil }
        let item = NSPasteboardItem()
        item.setString(String(row), forType: .ptMachineRow)
        return item
    }
    func tableView(
        _ tableView: NSTableView, validateDrop info: NSDraggingInfo, proposedRow row: Int,
        proposedDropOperation op: NSTableView.DropOperation
    ) -> NSDragOperation {
        guard info.draggingSource as? NSTableView === table else { return [] }
        guard let raw = info.draggingPasteboard.pasteboardItems?.first?.string(forType: .ptMachineRow),
              let from = Int(raw), rows.indices.contains(from), (0...rows.count).contains(row) else { return [] }
        let first = rows.firstIndex(where: { $0.snow }) ?? rows.count
        if rows[from].snow ? row < first : row > first { return [] }
        if op == .on { tableView.setDropRow(row, dropOperation: .above) }
        return .move
    }
    func tableView(
        _ tableView: NSTableView, acceptDrop info: NSDraggingInfo, row: Int, dropOperation: NSTableView.DropOperation
    ) -> Bool {
        guard let s = info.draggingPasteboard.pasteboardItems?.first?.string(forType: .ptMachineRow), let from = Int(s),
            row != from, row != from + 1
        else { return false }
        moved?(from, row)
        return true
    }
}
extension NSPasteboard.PasteboardType { static let ptMachineRow = NSPasteboard.PasteboardType("org.ptolemy.machine-row") }

/* A titled window that stays where it is put, off any screen: snapshots draw it without showing it (Snapshot.swift). */
final class OffscreenWindow: NSWindow {
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }
}

extension NSToolbarItem.Identifier {
    static let ptNew = NSToolbarItem.Identifier("ptolemy.new"), ptPrimary = NSToolbarItem.Identifier("ptolemy.primary"),
        ptSettings = NSToolbarItem.Identifier("ptolemy.settings"), ptReport = NSToolbarItem.Identifier("ptolemy.report")
}

/* The window: a toolbar, the sidebar of machines and the stage, in a split view. target: PtolemyApp (nil in snapshots). */
final class MainWindow: NSObject, NSToolbarDelegate {
    let window: NSWindow, sidebar = SidebarController(), stage: StageView, split = NSSplitViewController()
    private weak var target: AnyObject?
    private var primaryItem: NSToolbarItem?
    init(target: AnyObject?, offscreen: Bool = false) {
        self.target = target
        stage = StageView(target: target)
        let frame = NSRect(x: 0, y: 0, width: 1040, height: 680)
        let mask: NSWindow.StyleMask = [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView]
        window =
            offscreen
            ? OffscreenWindow(contentRect: frame, styleMask: mask, backing: .buffered, defer: false)
            : NSWindow(contentRect: frame, styleMask: mask, backing: .buffered, defer: false)
        super.init()
        let content = NSViewController()
        content.view = stage
        sidebar.flat = offscreen
        let side = offscreen ? NSSplitViewItem(viewController: sidebar) : NSSplitViewItem(sidebarWithViewController: sidebar)
        side.minimumThickness = 230
        side.maximumThickness = 340
        let main = NSSplitViewItem(viewController: content)
        main.minimumThickness = 520
        split.addSplitViewItem(side)
        split.addSplitViewItem(main)
        window.title = "Ptolemy"
        window.subtitle = Art.version
        window.toolbarStyle = .unified
        window.isReleasedWhenClosed = false
        window.contentViewController = split
        window.setContentSize(frame.size)
        window.minSize = NSSize(width: 900, height: 600)
        let bar = NSToolbar(identifier: "ptolemy.main")
        bar.delegate = self
        bar.displayMode = .iconOnly
        window.toolbar = bar
        window.registerForDraggedTypes([.fileURL])  // the window's delegate receives the drop (PtolemyApp)
    }
    func toolbarDefaultItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        [.toggleSidebar, .sidebarTrackingSeparator, .flexibleSpace, .ptNew, .ptPrimary, .ptSettings, .ptReport]
    }
    func toolbarAllowedItemIdentifiers(_ toolbar: NSToolbar) -> [NSToolbarItem.Identifier] {
        toolbarDefaultItemIdentifiers(toolbar) + [.space]
    }
    func toolbar(
        _ toolbar: NSToolbar, itemForItemIdentifier id: NSToolbarItem.Identifier, willBeInsertedIntoToolbar flag: Bool
    ) -> NSToolbarItem? {
        let spec: (label: String, symbol: String, action: Selector)
        switch id {
        case .ptNew: spec = (PT("New Machine"), "plus", #selector(PtolemyApp.newMachine))
        case .ptPrimary: spec = (PT("Start"), "play.fill", #selector(PtolemyApp.primaryAction))
        case .ptSettings: spec = (PT("Settings"), "gearshape", #selector(PtolemyApp.settings))
        case .ptReport: spec = (PT("Report a Problem"), "exclamationmark.bubble", #selector(PtolemyApp.report))
        default: return nil
        }
        let item = NSToolbarItem(itemIdentifier: id)
        item.label = spec.label
        item.paletteLabel = spec.label
        item.toolTip = spec.label
        item.image = NSImage(systemSymbolName: spec.symbol, accessibilityDescription: spec.label)
        item.isBordered = true
        item.target = target
        item.action = spec.action
        if id == .ptPrimary { primaryItem = item }
        return item
    }
    /* The toolbar's main item says what the stage's button says: Start Tiger, Show Tiger's Window, Continue Installation. */
    func setPrimary(_ title: String, showsWindow: Bool) {
        primaryItem?.label = title
        primaryItem?.toolTip = title
        primaryItem?.image = NSImage(systemSymbolName: showsWindow ? "macwindow" : "play.fill", accessibilityDescription: title)
    }
}

extension NetworkMode {
    var title: String {
        switch self {
        case .off: return PT("Off · No network adapter")
        case .direct: return PT("On · Web gateway off")
        case .gateway: return PT("On · Web gateway on")
        }
    }
}

private func networkPicker(_ mode: NetworkMode) -> NSPopUpButton {
    let picker = NSPopUpButton()
    picker.addItems(withTitles: NetworkMode.allCases.map { $0.title })
    picker.selectItem(at: mode.rawValue)
    picker.setAccessibilityLabel(PT("Network:"))
    picker.toolTip = PT("Off removes Ethernet and disables update offers. Both online modes allow network access. Only the web gateway adapts pages for old browsers. File transfers and the clipboard work independently.")
    return picker
}

/* The new machine's sheet: install image, name, disk size, in the system's controls. PtolemyApp sets the handlers. */
final class NewMachineForm: NSObject {
    let network = networkPicker(.gateway)
    let window: NSWindow
    let name = NSTextField(string: "Tiger"),
        chosen = NSTextField(wrappingLabelWithString: NativeSnow.available
            ? PT("Choose an installer or an existing Snow Leopard disk (.qcow2).")
            : PT("Choose a Mac OS 9, Jaguar, Panther, Tiger or Leopard install disc image, or drop it onto the window.")),
        diskLabel = NSTextField(labelWithString: PT("40 GB")),
        slider = NSSlider(value: 40, minValue: 8, maxValue: 2047, target: nil, action: nil)
    var choose: (() -> Void)?, create: (() -> Void)?, cancel: (() -> Void)?
    override init() {
        window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 500, height: 250), styleMask: [.titled], backing: .buffered, defer: false)
        super.init()
        let title = NSTextField(labelWithString: PT("New Machine"))
        title.font = .systemFont(ofSize: NSFont.systemFontSize, weight: .semibold)
        let pick = NSButton(title: NativeSnow.available ? PT("Choose Disk or Installer…") : PT("Choose Install DVD…"), target: self, action: #selector(pressChoose))
        let no = NSButton(title: PT("Cancel"), target: self, action: #selector(pressCancel))
        let yes = NSButton(title: PT("Create and Install"), target: self, action: #selector(pressCreate))
        yes.keyEquivalent = "\r"
        no.keyEquivalent = "\u{1b}"
        slider.target = self
        slider.action = #selector(slide)
        slider.setAccessibilityLabel(PT("Disk size"))
        chosen.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        chosen.textColor = .secondaryLabelColor
        chosen.preferredMaxLayoutWidth = 330
        diskLabel.font = .monospacedDigitSystemFont(ofSize: NSFont.systemFontSize, weight: .regular)
        func head(_ s: String) -> NSTextField {
            let l = NSTextField(labelWithString: s)
            l.alignment = .right
            return l
        }
        let disk = NSStackView(views: [slider, diskLabel])
        disk.spacing = 10
        let source = NSStackView(views: [pick, chosen])
        source.orientation = .vertical
        source.alignment = .leading
        source.spacing = 6
        let grid = NSGridView(views: [[head(NativeSnow.available ? PT("Image:") : PT("Install DVD:")), source], [head(PT("Name:")), name], [head(PT("Disk size:")), disk], [head(PT("Network:")), network]])
        grid.rowSpacing = 14
        grid.columnSpacing = 10
        grid.column(at: 0).xPlacement = .trailing
        grid.rowAlignment = .firstBaseline
        name.widthAnchor.constraint(equalToConstant: 240).isActive = true
        slider.widthAnchor.constraint(equalToConstant: 240).isActive = true
        let buttons = NSStackView(views: [no, yes])
        buttons.spacing = 10
        let stack = NSStackView(views: [title, grid, buttons])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 16
        stack.edgeInsets = NSEdgeInsets(top: 20, left: 24, bottom: 20, right: 24)
        stack.translatesAutoresizingMaskIntoConstraints = false
        let root = NSView()
        root.addSubview(stack)
        window.contentView = root
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            stack.topAnchor.constraint(equalTo: root.topAnchor), stack.bottomAnchor.constraint(equalTo: root.bottomAnchor),
            buttons.trailingAnchor.constraint(equalTo: stack.trailingAnchor, constant: -24),
        ])
        window.setContentSize(stack.fittingSize)
        window.initialFirstResponder = name
    }
    @objc private func pressChoose() { choose?() }
    @objc private func pressCreate() { create?() }
    @objc private func pressCancel() { cancel?() }
    @objc private func slide() {
        slider.doubleValue = slider.doubleValue.rounded()
        diskLabel.stringValue = PT("%@ GB", Int(slider.doubleValue))
    }
}

/* A machine without a system (owner 14.12): the hardware and, if wanted, a CD image to start from, in its own sheet.
 * Experimental, and the sheet says there is no support. PtolemyApp sets the handlers. */
final class BareMachineForm: NSObject {
    let network = networkPicker(.direct)
    let window: NSWindow
    let name = NSTextField(string: "PtolemyBIOS"), cpu = NSPopUpButton(), gpu = NSPopUpButton(), ram = NSPopUpButton(),
        chosen = NSTextField(labelWithString: PT("No CD: Open Firmware's prompt")),
        diskLabel = NSTextField(labelWithString: PT("16 GB")),
        slider = NSSlider(value: 16, minValue: 8, maxValue: 2047, target: nil, action: nil)
    let probe = Installation(installer: "", installerIdentity: InstallerIdentity(version: "bios", build: "experimental"))
    var cd: URL? { didSet { chosen.stringValue = cd.map { $0.lastPathComponent } ?? PT("No CD: Open Firmware's prompt") } }
    var choose: (() -> Void)?, create: (() -> Void)?, cancel: (() -> Void)?
    override init() {
        window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 520, height: 360), styleMask: [.titled], backing: .buffered, defer: false)
        super.init()
        let title = NSTextField(labelWithString: PT("New Machine Without a System"))
        title.font = .systemFont(ofSize: NSFont.systemFontSize, weight: .semibold)
        let warning = NSTextField(wrappingLabelWithString:
            PT("Experimental: Open Firmware (PtolemyBIOS) on the hardware below, and any bootable PowerPC CD - MorphOS, Linux and others. Ptolemy does not support systems started this way: no Ptolemy Tools, no tuning, no help."))
        warning.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        warning.textColor = .secondaryLabelColor
        warning.widthAnchor.constraint(equalToConstant: 448).isActive = true
        cpu.addItems(withTitles: cpuChoices(probe).map { "PowerPC " + $0.name })
        cpu.selectItem(at: cpuChoices(probe).firstIndex { $0.id == "7447a" } ?? 0)
        for c in offeredGPUs(probe) {
            gpu.addItem(withTitle: c.name)
            gpu.lastItem?.representedObject = c.id
        }
        ram.addItems(withTitles: ramChoices(nil).map(String.init))
        ram.selectItem(withTitle: "1024")
        let pick = NSButton(title: PT("Choose CD Image…"), target: self, action: #selector(pressChoose))
        let clear = NSButton(title: PT("No CD"), target: self, action: #selector(pressClear))
        let no = NSButton(title: PT("Cancel"), target: self, action: #selector(pressCancel))
        let yes = NSButton(title: PT("Create and Start"), target: self, action: #selector(pressCreate))
        yes.keyEquivalent = "\r"
        no.keyEquivalent = "\u{1b}"
        slider.target = self
        slider.action = #selector(slide)
        chosen.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        chosen.textColor = .secondaryLabelColor
        chosen.lineBreakMode = .byTruncatingMiddle
        diskLabel.font = .monospacedDigitSystemFont(ofSize: NSFont.systemFontSize, weight: .regular)
        func head(_ s: String) -> NSTextField {
            let l = NSTextField(labelWithString: s)
            l.alignment = .right
            return l
        }
        func row(_ views: [NSView]) -> NSStackView {
            let r = NSStackView(views: views)
            r.spacing = 8
            return r
        }
        let mb = NSTextField(labelWithString: PT("MB"))
        mb.textColor = .secondaryLabelColor
        let grid = NSGridView(views: [
            [head(PT("Name:")), name], [head(PT("Processor:")), cpu], [head(PT("Graphics:")), gpu], [head(PT("Memory:")), row([ram, mb])],
            [head(PT("Network:")), network], [head(PT("Disk size:")), row([slider, diskLabel])], [head(PT("CD:")), row([pick, clear])], [NSGridCell.emptyContentView, chosen],
        ])
        grid.rowSpacing = 10
        grid.columnSpacing = 10
        grid.column(at: 0).xPlacement = .trailing
        grid.rowAlignment = .firstBaseline
        name.widthAnchor.constraint(equalToConstant: 240).isActive = true
        slider.widthAnchor.constraint(equalToConstant: 200).isActive = true
        chosen.widthAnchor.constraint(equalToConstant: 300).isActive = true
        let buttons = NSStackView(views: [no, yes])
        buttons.spacing = 10
        let stack = NSStackView(views: [title, warning, grid, buttons])
        warning.trailingAnchor.constraint(lessThanOrEqualTo: stack.trailingAnchor, constant: -24).isActive = true
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 14
        stack.edgeInsets = NSEdgeInsets(top: 20, left: 24, bottom: 20, right: 24)
        stack.translatesAutoresizingMaskIntoConstraints = false
        let root = NSView()
        root.addSubview(stack)
        window.contentView = root
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            stack.topAnchor.constraint(equalTo: root.topAnchor), stack.bottomAnchor.constraint(equalTo: root.bottomAnchor),
            buttons.trailingAnchor.constraint(equalTo: stack.trailingAnchor, constant: -24),
        ])
        window.setContentSize(stack.fittingSize)
        window.initialFirstResponder = name
        cpu.setAccessibilityLabel(PT("Processor"))
        gpu.setAccessibilityLabel(PT("Graphics card"))
        ram.setAccessibilityLabel(PT("Memory in megabytes"))
        slider.setAccessibilityLabel(PT("Disk size"))
    }
    /* The record the sheet describes: a machine ready to start (it has no installer phase), the CD kept as its installer. */
    var item: Installation {
        var i = probe
        i.networkMode = NetworkMode(rawValue: network.indexOfSelectedItem) ?? .off
        i.installer = cd?.path ?? ""
        i.name = name.stringValue.isEmpty ? "PtolemyBIOS" : name.stringValue
        i.cpu = cpuChoices(probe)[max(0, cpu.indexOfSelectedItem)].id
        let card = gpu.selectedItem?.representedObject as? String
        i.gpu = card == gpuChoices(probe)[0].id ? nil : card
        i.ram = Int(ram.titleOfSelectedItem ?? "1024") ?? 1024
        i.diskGiB = Int(slider.doubleValue)
        i.phase = .ready
        return i
    }
    @objc private func pressChoose() { choose?() }
    @objc private func pressClear() { cd = nil }
    @objc private func pressCreate() { create?() }
    @objc private func pressCancel() { cancel?() }
    @objc private func slide() {
        slider.doubleValue = slider.doubleValue.rounded()
        diskLabel.stringValue = PT("%@ GB", Int(slider.doubleValue))
    }
}

/* A boot display mode as the settings name it: "1280 × 800 (16:10)"; "screen" fits the Mac's screen. */
func displayName(_ mode: String) -> String {
    let p = mode.split(separator: "x").compactMap { Int($0) }
    guard p.count == 2 else { return PT("Fit the Screen") }
    let ratio = p[0] * 3 == p[1] * 4 ? "4:3" : p[0] * 10 == p[1] * 16 ? "16:10" : "16:9"
    return "\(p[0]) × \(p[1]) (\(ratio))"
}

/* Settings: the display profile; the display mode counts only for Custom. */
final class ProfilePopUp: NSPopUpButton {
    var custom: NSControl?
    @objc func changed() { custom?.isEnabled = indexOfSelectedItem == displayProfiles.firstIndex(of: "custom") }
}

/* The Mac's screen for the display profiles (profileMode): the display of that name, else the main one; a titled
 * window's title bar on it. */
func hostScreen(_ name: String? = nil) -> HostScreen? {
    guard let s = NSScreen.screens.first(where: { $0.localizedName == name }) ?? NSScreen.main else { return nil }
    let f = s.frame, i = s.safeAreaInsets, v = s.visibleFrame, c = NSRect(x: 0, y: 0, width: 100, height: 100)
    let title = NSWindow.frameRect(forContentRect: c, styleMask: [.titled, .closable, .miniaturizable, .resizable]).height - 100
    return HostScreen(
        safeW: f.width - i.left - i.right, safeH: f.height - i.top - i.bottom, visibleX: v.minX, visibleY: v.minY,
        visibleW: v.width, visibleH: v.height, title: title, scale: s.backingScaleFactor)
}

/* The machine's settings: an alert with display profile, processor, graphics, memory, display, picture and disk. Returns
 * the alert and its controls. */
/// The CPU Speed row of Settings: its value as a percentage and this Mac's G4 equivalent.
final class SpeedSlider: NSSlider {  // CPU Speed's steps (cpuSpeedSteps): the processor at the knob in its label
    let label = NSTextField(labelWithString: "")
    var steps = [(percent: Int, name: String)]()
    var percent: Int { steps[Int(doubleValue.rounded())].percent }
    @objc func changed() { label.stringValue = steps[Int(doubleValue.rounded())].name }
}
func settingsAlert(_ item: Installation) -> (
    alert: NSAlert, profile: NSPopUpButton, screen: NSPopUpButton, cpu: NSPopUpButton, gpu: NSPopUpButton, vram: NSPopUpButton,
    ram: NSPopUpButton, disk: NSTextField,
    display: NSPopUpButton, upscale: NSButton, scale: NSPopUpButton, network: NSPopUpButton, speed: SpeedSlider
) {
    let alert = NSAlert()
    alert.messageText = PT("Settings for %@", item.name)
    alert.informativeText = Art.systemLabel(item.shownIdentity)
    alert.addButton(withTitle: PT("Save"))
    alert.addButton(withTitle: PT("Cancel"))
    if item.phase != .ready { alert.addButton(withTitle: PT("Resume Installer")) }
    let cpu = NSPopUpButton()
    cpu.addItems(withTitles: cpuChoices(item).map { "PowerPC " + $0.name })
    cpu.selectItem(at: cpuChoices(item).firstIndex(where: { $0.id == item.cpu }) ?? 0)
    /* The card is the system's (gpuChoices); with Option held, or a card taken that way before, the others too. */
    let gpu = NSPopUpButton()
    for c in offeredGPUs(item, all: NSEvent.modifierFlags.contains(.option) || item.gpu != nil) {
        gpu.addItem(withTitle: c.name)
        gpu.lastItem?.representedObject = c.id
    }
    gpu.selectItem(at: max(0, gpu.indexOfItem(withRepresentedObject: item.card)))
    gpu.isEnabled = gpu.numberOfItems > 1
    /* Tiger and Leopard: the card's memory (vramChoices); the row is hidden for the other systems. */
    let vram = NSPopUpButton()
    for v in vramChoices(item) {
        vram.addItem(withTitle: PT("%@ MB", v))
        vram.lastItem?.representedObject = v
    }
    if let v = item.videoMemory { vram.selectItem(at: max(0, vram.indexOfItem(withRepresentedObject: v))) }
    let ram = NSPopUpButton()
    let sizes = ramChoices(item.installerIdentity)
    ram.addItems(withTitles: sizes.map(String.init))
    ram.selectItem(withTitle: String(sizes.last { $0 <= item.ram } ?? sizes[0]))
    let display = NSPopUpButton()
    display.addItems(withTitles: displayModes.map(displayName))
    display.selectItem(at: displayModes.firstIndex(of: item.display ?? "screen") ?? 0)
    let profile = ProfilePopUp()
    profile.addItems(withTitles: [PT("Recommended (Window)"), PT("Recommended (Full Screen)"), PT("Custom")])
    profile.selectItem(at: displayProfiles.firstIndex(of: item.displayProfile) ?? 0)
    profile.toolTip = PT("Window: the widest window that fits this screen. Full Screen: its own desktop. Both pick the size and scale for the system and card, sharp at whole scales. Custom: the display mode below, full screen.")
    profile.custom = display
    profile.target = profile
    profile.action = #selector(ProfilePopUp.changed)
    profile.changed()
    /* With a second display connected: which one it shows on (the main one: where Ptolemy is). */
    let screen = NSPopUpButton()
    screen.addItems(withTitles: NSScreen.screens.map { $0.localizedName })
    screen.selectItem(withTitle: item.screenName ?? NSScreen.main?.localizedName ?? "")
    let upscale = NSButton(checkboxWithTitle: PT("Smooth Scaling (MetalFX)"), target: nil, action: nil)
    upscale.state = item.upscale ?? true ? .on : .off
    let scale = NSPopUpButton()
    scale.addItems(withTitles: renderScales.map { $0 == "1" ? PT("As the System Draws") : PT("%@× Sharper", $0.replacingOccurrences(of: ".", with: Locale.current.decimalSeparator ?? ".")) })
    scale.selectItem(at: renderScales.firstIndex(of: item.renderScale ?? defaultRenderScale) ?? 0)
    let network = networkPicker(item.networkMode)
    let speed = SpeedSlider()
    speed.steps = cpuSpeedSteps(item.cpu)
    speed.minValue = 0
    speed.maxValue = Double(speed.steps.count - 1)
    speed.numberOfTickMarks = speed.steps.count
    speed.allowsTickMarkValuesOnly = true
    speed.doubleValue = Double(speed.steps.firstIndex { $0.percent >= item.cpuSpeed ?? 100 } ?? speed.steps.count - 1)
    speed.isContinuous = true
    speed.target = speed
    speed.action = #selector(SpeedSlider.changed)
    speed.widthAnchor.constraint(equalToConstant: 180).isActive = true
    speed.changed()
    let pace = NSStackView(views: [speed, speed.label])
    pace.spacing = 8
    let disk = NSTextField(string: String(item.diskGiB))
    disk.widthAnchor.constraint(equalToConstant: 64).isActive = true
    func head(_ s: String) -> NSTextField {
        let l = NSTextField(labelWithString: s)
        l.alignment = .right
        return l
    }
    let note = NSTextField(labelWithString: PT("GB (it can only grow, up to %@)", max(maxDiskGiB(item.installerIdentity), item.diskGiB)))
    note.textColor = .secondaryLabelColor
    let size = NSStackView(views: [disk, note])
    size.spacing = 6
    let mb = NSTextField(labelWithString: PT("MB"))
    mb.textColor = .secondaryLabelColor
    let memory = NSStackView(views: [ram, mb])
    memory.spacing = 6
    let grid = NSGridView(views: [
        [head(PT("Profile:")), profile], [head(PT("Show On:")), screen], [head(PT("Processor:")), cpu],
        [head(PT("CPU Speed:")), pace], [head(PT("Graphics:")), gpu],
        [head(PT("Video Memory:")), vram], [head(PT("Memory:")), memory], [head(PT("Display:")), display], [head(PT("Picture:")), upscale],
        [head(PT("3D Graphics:")), scale], [head(PT("Network:")), network],
        [head(PT("Disk:")), size],
    ])
    grid.rowSpacing = 10
    grid.columnSpacing = 8
    grid.column(at: 0).xPlacement = .trailing
    grid.rowAlignment = .firstBaseline
    // By the control, not the row's index: rows above may come and go (c425 put CPU Speed above Video Memory).
    grid.cell(for: screen)?.row?.isHidden = NSScreen.screens.count < 2
    grid.cell(for: vram)?.row?.isHidden = vramChoices(item).isEmpty  // Video Memory: Tiger and Leopard
    grid.frame = NSRect(origin: .zero, size: grid.fittingSize)
    profile.setAccessibilityLabel(PT("Display profile"))
    screen.setAccessibilityLabel(PT("The Mac display the machine shows on"))
    cpu.setAccessibilityLabel(PT("Processor"))
    gpu.setAccessibilityLabel(PT("Graphics card"))
    vram.setAccessibilityLabel(PT("Video memory of the graphics card in megabytes"))
    ram.setAccessibilityLabel(PT("Memory in megabytes"))
    disk.setAccessibilityLabel(PT("Disk size in gigabytes"))
    display.setAccessibilityLabel(PT("Display mode at startup"))
    upscale.setAccessibilityLabel(PT("Smooth a picture shown larger than the guest draws it, with MetalFX"))
    scale.setAccessibilityLabel(PT("How much larger than the system asks its 3D graphics are drawn"))
    alert.accessoryView = grid
    return (alert, profile, screen, cpu, gpu, vram, ram, disk, display, upscale, scale, network, speed)
}

/* The menu bar: the commands of the window with their shortcuts, and the standard application, edit, view and window menus. */
func mainMenu(target: AnyObject) -> NSMenu {
    func item(_ title: String, _ action: Selector?, _ key: String = "", _ mask: NSEvent.ModifierFlags = .command, to: AnyObject? = nil)
        -> NSMenuItem
    {
        let i = NSMenuItem(title: title, action: action, keyEquivalent: key)
        i.keyEquivalentModifierMask = mask
        i.target = to
        return i
    }
    func menu(_ title: String, _ items: [NSMenuItem]) -> NSMenuItem {
        let top = NSMenuItem()
        top.title = title
        top.submenu = NSMenu(title: title)
        items.forEach { top.submenu?.addItem($0) }
        return top
    }
    func command(_ title: String, _ name: String) -> NSMenuItem {
        let i = item(title, #selector(PtolemyApp.machineCommand(_:)), to: target)
        i.representedObject = name
        return i
    }
    let languages = [("de", "Deutsch"), ("en", "English"), ("es", "Español"), ("pt-BR", "Português (Brasil)"),
                     ("ru", "Русский"), ("zh-Hans", "简体中文"), ("ja", "日本語")]
    // Only an app override counts as a choice. The global list is the system default.
    let domain = Bundle.main.bundleIdentifier.flatMap { UserDefaults.standard.persistentDomain(forName: $0) }
    let override = (domain?["AppleLanguages"] as? [String])?.first
    let selected = override.flatMap { Bundle.preferredLocalizations(from: languages.map { $0.0 }, forPreferences: [$0]).first } ?? ""
    func choice(_ code: String, _ name: String) -> NSMenuItem {
        let i = item(name, #selector(PtolemyApp.chooseLanguage(_:)), to: target)
        i.representedObject = code
        i.state = code == selected ? .on : .off
        return i
    }
    let language = menu(PT("Language"), [choice("", PT("System Default")), .separator()]
        + languages.map { choice($0.0, $0.1) }
        + [.separator(), item(PT("Changes take effect the next time you open Ptolemy."), nil)])
    let recent = NSMenuItem(title: PT("Recent Disk Images"), action: nil, keyEquivalent: "")
    recent.submenu = NSMenu(title: PT("Recent Disk Images"))
    recent.submenu?.delegate = target as? NSMenuDelegate  // PtolemyApp fills it as it opens
    let bar = NSMenu()
    bar.addItem(
        menu(
            "Ptolemy",
            [
                item(PT("About Ptolemy"), #selector(PtolemyApp.about), to: target), .separator(),
                item(PT("Settings…"), #selector(PtolemyApp.settings), ",", to: target), language, .separator(),
                item(PT("Hide Ptolemy"), #selector(NSApplication.hide(_:)), "h"),
                item(PT("Hide Others"), #selector(NSApplication.hideOtherApplications(_:)), "h", [.command, .option]),
                item(PT("Show All"), #selector(NSApplication.unhideAllApplications(_:))), .separator(),
                item(PT("Quit Ptolemy"), #selector(NSApplication.terminate(_:)), "q"),
            ]))
    #if SNOW_PRIMARY
    bar.items.first?.submenu?.insertItem(
        item(PT("Choose AppleSMC File…"), #selector(PtolemyApp.chooseSnowSMC), to: target), at: 3)
    #endif
    bar.addItem(
        menu(
            PT("File"),
            [
                item(PT("New Machine…"), #selector(PtolemyApp.newMachine), "n", to: target),
                item(PT("New Machine Without a System…"), #selector(PtolemyApp.newBareMachine), "n", [.command, .option], to: target),
                item(PT("Duplicate"), #selector(PtolemyApp.duplicate), "d", to: target), .separator(),
                item(PT("Show in Finder"), #selector(PtolemyApp.reveal), "r", [.command, .shift], to: target),
                item(PT("Machines Folder…"), #selector(PtolemyApp.machinesFolder), to: target),
                item(PT("Move to Trash…"), #selector(PtolemyApp.remove), "\u{8}", to: target), .separator(),
                item(PT("Close"), #selector(NSWindow.performClose(_:)), "w"),
            ]))
    bar.addItem(
        menu(
            PT("Edit"),
            [
                item(PT("Undo"), Selector(("undo:")), "z"), item(PT("Redo"), Selector(("redo:")), "z", [.command, .shift]),
                .separator(), item(PT("Cut"), #selector(NSText.cut(_:)), "x"), item(PT("Copy"), #selector(NSText.copy(_:)), "c"),
                item(PT("Paste"), #selector(NSText.paste(_:)), "v"),
                item(PT("Select All"), #selector(NSText.selectAll(_:)), "a"),
            ]))
    bar.addItem(
        menu(
            PT("Machine"),
            [
                item(PT("Start"), #selector(PtolemyApp.primaryAction), "r", to: target), .separator(),
                // The running machine's own commands (owner 6.12): its window may be in full screen on another desktop,
                // where the menu bar is the guest's. Each item carries the engine's command (guest_window_macos.m).
                command(PT("Show the Machine"), "show"), command(PT("Pause or Resume"), "pause"),
                command(PT("CPU Speed…"), "cpu-speed"), command(PT("Restart"), "reset"),
                command(PT("Shut Down"), "shutdown"), .separator(), command(PT("Insert Disk Image…"), "insert"), recent,
                command(PT("Eject CD/DVD"), "eject-cd"), command(PT("Eject Disk Image"), "eject-disk"), .separator(),
                command(PT("Send Files to the Machine…"), "files"), command(PT("Get Files from the Machine"), "export"),
                .separator(), command(PT("Full Screen On or Off"), "fullscreen"), command(PT("Move to Other Display"), "display"),
                command(PT("Take Screenshot"), "screenshot"), command(PT("Mute or Unmute Sound"), "mute"),
            ]))
    #if SNOW_PRIMARY
    let choices = (["auto"] + NativeSnow.panels).map { mode -> NSMenuItem in
        let title = mode == "auto" ? PT("Fit to Display") : mode.replacingOccurrences(of: "x", with: " × ")
        let entry = item(title, #selector(PtolemyApp.chooseSnowPanel(_:)), to: target)
        entry.representedObject = mode
        entry.state = NativeSnow.preference == mode ? .on : .off
        return entry
    }
    let machine = bar.item(withTitle: PT("Machine"))?.submenu
    if let machine, let at = machine.items.firstIndex(where: { $0.representedObject as? String == "shutdown" }) {
        machine.insertItem(command(PT("Force Quit Applications"), "forcequit"), at: at + 1)
    }
    machine?.insertItem(item(PT("Open Snow Leopard…"), #selector(PtolemyApp.openIntel), "", to: target), at: 1)
    machine?.insertItem(menu(PT("Snow Leopard Resolution"), choices), at: 2)
    machine?.insertItem(item(PT("Snow Leopard Setup…"), #selector(PtolemyApp.setupSnow), to: target), at: 2)
    let save = item(PT("Allow Snow Leopard Changes"), #selector(PtolemyApp.toggleSnowChanges(_:)), to: target)
    save.state = NativeSnow.keepChanges ? .on : .off
    machine?.insertItem(save, at: 4)
    let sharing = item(PT("Enable Snow Leopard Sharing Tools"), #selector(PtolemyApp.toggleSharing(_:)), to: target)
    sharing.state = NativeSnow.sharing ? .on : .off
    machine?.insertItem(sharing, at: 5)
    let cores = [1, 2].map { count -> NSMenuItem in
        let entry = item(count == 1 ? PT("1 Processor") : PT("2 Processors (Experimental)"),
                         #selector(PtolemyApp.chooseSnowProcessors(_:)), to: target)
        entry.tag = count
        entry.state = NativeSnow.processors == count ? .on : .off
        return entry
    }
    machine?.insertItem(menu(PT("Snow Leopard Processors"), cores), at: 4)
    let audio = item(PT("Adaptive Snow Leopard Audio (Experimental)"), #selector(PtolemyApp.toggleSnowAudio(_:)), to: target)
    audio.state = NativeSnow.adaptiveAudio ? .on : .off
    audio.toolTip = PT("Adjust playback timing to reduce crackling. May change how music sounds. Applies at next startup.")
    machine?.insertItem(audio, at: 7)
    machine?.insertItem(item(PT("Grow Snow Leopard Disk…"), #selector(PtolemyApp.growSnowDisk), to: target), at: 8)
    #endif
    bar.addItem(
        menu(
            PT("View"),
            [
                item(PT("Show Sidebar"), #selector(NSSplitViewController.toggleSidebar(_:)), "s", [.command, .control]),
                item(PT("Show Toolbar"), #selector(NSWindow.toggleToolbarShown(_:)), "t", [.command, .option]), .separator(),
                item(PT("Enter Full Screen"), #selector(NSWindow.toggleFullScreen(_:)), "f", [.command, .control]),
            ]))
    let windows = menu(
        PT("Window"),
        [item(PT("Minimize"), #selector(NSWindow.performMiniaturize(_:)), "m"), item(PT("Zoom"), #selector(NSWindow.performZoom(_:)))])
    bar.addItem(windows)
    NSApp.windowsMenu = windows.submenu
    let help = menu(
        PT("Help"),
        [
            item(PT("Web Pages in Older Systems"), #selector(PtolemyApp.aboutWeb), to: target), .separator(),
            item(PT("Report a Problem…"), #selector(PtolemyApp.report), to: target),
            item(PT("Show Session Logs"), #selector(PtolemyApp.logs), to: target),
        ])
    bar.addItem(help)
    NSApp.helpMenu = help.submenu
    return bar
}

// Keep Intel experiments separate from the PowerPC machine library and disks.
// The external test media live under VM-Tests. No guest binaries or
// secrets are copied into the application bundle.
enum SnowNetwork: String, CaseIterable {
    case off, isolated, nat
    var title: String {
        switch self {
        case .off: return PT("Off")
        case .isolated: return PT("Isolated (DHCP only)")
        case .nat: return PT("Shared (NAT)")
        }
    }
    static let preferenceKey = "SnowEthernetMode"
    /// What a new Snow Leopard machine starts with. One that exists keeps its own.
    static let standard = SnowNetwork.nat
    /// The saved choice. A machine from before there was one had no network.
    static func saved(in d: UserDefaults, hasDisk: Bool) -> SnowNetwork {
        guard let value = d.string(forKey: preferenceKey) else { return hasDisk ? .off : standard }
        return SnowNetwork(rawValue: value) ?? .off
    }
    static func remembered(for url: URL?) -> SnowNetwork {
        guard let url, url == NativeSnow.disk else { return standard }
        return saved(in: .standard, hasDisk: true)
    }
}

enum SnowWeb: String, CaseIterable {
    case modern, gateway, direct
    static let key = "NativeSnowWeb"
    var title: String {
        switch self {
        case .modern: return PT("Modern pages (WebKit)")
        case .gateway: return PT("HTTPS gateway only")
        case .direct: return PT("Direct connections")
        }
    }
    static func saved(in d: UserDefaults) -> SnowWeb {
        SnowWeb(rawValue: d.string(forKey: key) ?? "") ?? .modern
    }
    func environment(_ network: SnowNetwork) -> [String: String] {
        let enabled = network == .nat && self != .direct
        return ["PT_WEB": enabled ? "1" : "0", "PT_ANTIKYTHERA": enabled && self == .modern ? "1" : "0"]
    }
}

enum NativeSnow {
    /// Only a build made with PT_XNU_PRIMARY=1 has the Snow Leopard machines and their viewer.
    #if SNOW_PRIMARY
    static let available = true
    #else
    static let available = false
    #endif
    static let scaleKey = "NativeSnowRenderScale"
    static func scale(_ value: String?) -> String {
        guard let value, renderScales.contains(value) else { return "1" }
        return value
    }
    static var renderScale: String { scale(UserDefaults.standard.string(forKey: scaleKey)) }
    static let vramKey = "NativeSnowVRAM"
    static let vramChoices = [64, 128, 256]
    static func vram(_ value: Int) -> Int { vramChoices.contains(value) ? value : 256 }
    static var videoMemory: Int { vram(UserDefaults.standard.integer(forKey: vramKey)) }
    static let diskKey = "NativeSnowDisk"
    #if SNOW_PRIMARY
    static let panels = ["1024x768", "1280x800", "1440x900", "1600x900", "1680x1050", "1920x1080"]
    static let panelKey = "NativeSnowPanel"
    static var preference: String {
        let choice = UserDefaults.standard.string(forKey: panelKey) ?? "auto"
        return panels.contains(choice) ? choice : "auto"
    }
    static func panel(for screen: HostScreen?, choice: String) -> String {
        if panels.contains(choice) { return choice }
        guard let screen else { return "1600x900" }
        let area = profileMode(screen, classic: false, card: "X1600", fullScreen: false, fixed: false)
        return panels.last { mode in
            let size = mode.split(separator: "x").compactMap { Double($0) }
            return size[0] <= area.width && size[1] <= area.height
        } ?? panels[0]
    }
    static var resolution: String { panel(for: hostScreen(), choice: preference) }
    static let audioKey = "NativeSnowAdaptiveAudio"
    // Shut Down needs no helper: without one the viewer presses the power key.
    static let windowCommands: Set<String> = ["quit-shutdown", "show", "fullscreen", "display", "mute", "screenshot", "pause", "cpu-speed", "reset", "shutdown",
                                              "forcequit", "insert", "insert-disk", "eject-cd", "eject-disk"]
    static func canSend(_ command: String, to child: Process) -> Bool {
        windowCommands.contains(command) || (["files", "export", "tools"].contains(command) && child.environment?["PT_SNOW_TOOLS"] != nil)
    }
    static var adaptiveAudio: Bool { UserDefaults.standard.bool(forKey: audioKey) }
    static func audioEnvironment(enabled: Bool, check: Bool) -> [String: String] {
        enabled && !check ? ["PT_XNU_ADAPT_AUDIO": "1"] : [:]
    }
    // One processor is the default: it is the fastest and best tested. Two run
    // the guest's second core on its own host thread, with the hypervisor path.
    static let processorsKey = "NativeSnowProcessors"
    static func processors(choice: Int) -> Int { choice == 2 ? 2 : 1 }
    static var processors: Int { processors(choice: UserDefaults.standard.integer(forKey: processorsKey)) }
    static func processorEnvironment(_ count: Int) -> [String: String] {
        count == 2 ? ["PT_XNU_SMP": "2", "PT_XNU_SMP_HVF": "1"] : [:]
    }
    static func activeProcessors(_ selected: Int, network: SnowNetwork) -> Int {
        // Ethernet used to force one processor: saved desktops hit kernel
        // panics ("pmap_flush_tlbs() timeout") when one processor's host
        // thread stalled. The stall guard (x86_smp_beat) now keeps the guest
        // clock still for those, with or without Ethernet.
        _ = network
        return processors(choice: selected)
    }
    // Memory in GB: 1, 2 or 4. A new machine gets 2, the most a Mac with this
    // graphics card held: with 1 a present-day browser makes Snow Leopard swap,
    // and it stands still for seconds. Machines from before keep the 1 they had.
    static let newMachineMemory = 2
    static let memoryKey = "NativeSnowMemory"
    static let memoryChoices = [1, 2, 4]
    static func memory(choice: Int) -> Int { memoryChoices.contains(choice) ? choice : 1 }
    static var memory: Int { memory(choice: UserDefaults.standard.integer(forKey: memoryKey)) }
    static func memoryEnvironment(_ gigabytes: Int) -> [String: String] {
        memory(choice: gigabytes) == 1 ? [:] : ["PT_XNU_RAM": String(memory(choice: gigabytes))]
    }
    static let speedKey = "NativeSnowCPUSpeed"
    static let hostCore2MHz = [("M1", 1650), ("M2", 1850), ("M3", 2150), ("M4", 2600), ("M5", 2900)].first { hostChip.hasPrefix("Apple " + $0.0) }?.1 ?? 2600
    static var speedSteps: [(percent: Int, name: String)] {
        var steps = [(percent: Int, name: String)]()
        for mhz in [800, 1000, 1200, 1500, 1660, 1830, 2000, 2160, 2400] {
            let p = Int((Double(mhz) * 100 / Double(hostCore2MHz)).rounded())
            if p >= 1 && p <= 99 && p != steps.last?.percent {
                steps.append((p, (mhz < 1830 ? "Core Duo " : "Core 2 Duo ") + mhzText(mhz)))
            }
        }
        let top = steps.last?.percent ?? 0
        for p in [50, 75] where p > top + 10 { steps.append((p, "M · \(p)%")) }
        return steps + [(100, "M")]
    }
    static func speed(_ value: Int) -> Int { (1...100).contains(value) ? value : 100 }
    static var cpuSpeed: Int {
        let v = UserDefaults.standard.integer(forKey: speedKey)
        return v == 0 ? 100 : speed(v)
    }
    static func speedEnvironment(_ percent: Int, check: Bool = false) -> [String: String] {
        guard !check else { return [:] }
        var env = ["PT_CPU_STEPS": speedSteps.map { "\($0.percent):\($0.name)" }.joined(separator: "|")]
        let clamped = speed(percent)
        if clamped < 100 { env["PT_CPU_SPEED"] = String(clamped) }
        return env
    }
    static var specs: String { specs(for: activeProcessors(processors, network: SnowNetwork.remembered(for: disk))) }
    static func specs(for count: Int, memory gigabytes: Int = memory) -> String {
        return "Radeon X1600 · \(videoMemory) MB · Metal · \(count == 2 ? "2 CPUs" : "1 CPU") · \(gigabytes) GB · "
            + resolution.replacingOccurrences(of: "x", with: " × ")
    }
    #else
    static let specs = "Native ARM64 translation · 1 CPU · 1 GB · 1024 × 768"
    #endif
    static let saveKey = "NativeSnowKeepChanges"
    static let sharingKey = "SnowSharingTools"
    static var sharing: Bool { UserDefaults.standard.bool(forKey: sharingKey) }
    static func savesChanges(in defaults: UserDefaults) -> Bool {
        #if SNOW_PRIMARY
        return defaults.object(forKey: saveKey) as? Bool ?? true
        #else
        return false
        #endif
    }
    static var keepChanges: Bool { savesChanges(in: .standard) }
    static var note: String {
        keepChanges ? PT("Changes are saved automatically.") :
            PT("Starts from the original disk without loading saved changes. All changes in this session will be discarded.")
    }
    static let fm = FileManager.default
    // Only the explicit test environment may supply a development disk.
    static var testRoot: URL? {
        guard let path = ProcessInfo.processInfo.environment["PT_NATIVE_SNOW_ROOT"], !path.isEmpty else { return nil }
        return URL(fileURLWithPath: path, isDirectory: true)
    }

    static var disk: URL? {
        if let url = UserDefaults.standard.url(forKey: diskKey) { return url }
        guard let local = testRoot?.appendingPathComponent("targets/Snow-Desktop-02.qcow2") else { return nil }
        return fm.isReadableFile(atPath: local.path) ? local : nil
    }

    static var media: URL {
        UserDefaults.standard.url(forKey: "NativeSnowBootFiles") ?? testRoot?.appendingPathComponent("prior-runs")
            ?? fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/Ptolemy/Snow Leopard")
    }

    static func overlay(_ disk: URL) -> URL {
        disk.resolvingSymlinksInPath().appendingPathExtension("ptolemy.sqlite")
    }

    // A Mac OS X installer image for the machine's drive. A disk without a
    // system starts from it; an installed one finds it in the drive.
    static let installerKey = "NativeSnowInstaller"
    static var installer: URL? { UserDefaults.standard.url(forKey: installerKey) }
    static let installerTypes = ["dmg", "iso", "cdr", "toast", "sparseimage"]
    static let diskSizes = [20, 40, 80, 160]

    /// The bytes of a blank disk: an empty QCOW2 version 3 image of that size, with 64 KiB clusters. Nothing in it is
    /// allocated; everything Snow Leopard writes goes to the saved changes beside it.
    static func blankDisk(gigabytes: Int) -> Data {
        let cluster = 1 << 16, size = UInt64(gigabytes) << 30
        let l1 = UInt32((size + UInt64(cluster * cluster / 8) - 1) / UInt64(cluster * cluster / 8))
        var header = Data()
        func put32(_ v: UInt32) { withUnsafeBytes(of: v.bigEndian) { header.append(contentsOf: $0) } }
        func put64(_ v: UInt64) { withUnsafeBytes(of: v.bigEndian) { header.append(contentsOf: $0) } }
        header.append(contentsOf: [0x51, 0x46, 0x49, 0xfb])
        put32(3); put64(0); put32(0); put32(16); put64(size); put32(0)
        put32(l1); put64(UInt64(3 * cluster))            // the first-level table, all unallocated
        put64(UInt64(cluster)); put32(1)                 // the reference count table
        put32(0); put64(0)                               // no snapshots
        put64(0); put64(0); put64(0)                     // feature bits
        put32(4); put32(104)                             // 16-bit reference counts, header length
        var image = Data(count: 4 * cluster)
        image.replaceSubrange(0..<header.count, with: header)
        image.replaceSubrange(cluster..<cluster + 8, with: withUnsafeBytes(of: UInt64(2 * cluster).bigEndian) { Data($0) })
        for i in 0..<4 { image[2 * cluster + 2 * i + 1] = 1 } // the four clusters of this file are in use
        return image
    }

    /// Creates a blank disk; an existing file is never replaced.
    static func createDisk(at url: URL, gigabytes: Int) throws {
        guard diskSizes.contains(gigabytes) else { throw InstallError("Choose a disk size of 20, 40, 80 or 160 GB.") }
        guard url.pathExtension.lowercased() == "qcow2" else { throw InstallError("Name the new disk with the extension .qcow2.") }
        guard !fm.fileExists(atPath: url.path), !fm.fileExists(atPath: overlay(url).path) else {
            throw InstallError("A disk or saved changes with this name already exist. Choose another name.")
        }
        try blankDisk(gigabytes: gigabytes).write(to: url, options: .withoutOverwriting)
    }

    /// A disk nothing has been installed on: the blank image itself, with no saved changes to speak of.
    static func isBlank(_ disk: URL, includingSavedChanges: Bool = true) -> Bool {
        let size = { (url: URL) in ((try? fm.attributesOfItem(atPath: url.path))?[.size] as? NSNumber)?.intValue }
        guard let base = size(disk), base <= 4 << 16 else { return false }
        return !includingSavedChanges || (size(overlay(disk)) ?? 0) < 1 << 20
    }

    // A temporary session only sees the base QCOW2. On a new retail
    // installation the entire boot volume can live in the overlay.
    static func validateTemporarySession(_ disk: URL) throws {
        guard isBlank(disk, includingSavedChanges: false) else { return }
        throw InstallError(isBlank(disk) ? PT("Turn on “Allow changes” to install Snow Leopard.") :
            PT("Turn on “Allow changes” to start from the saved installation."))
    }

    static func validateSaveLocation(_ disk: URL) throws {
        let save = overlay(disk)
        guard fm.isWritableFile(atPath: save.deletingLastPathComponent().path),
              !fm.fileExists(atPath: save.path) || fm.isWritableFile(atPath: save.path) else {
            throw InstallError(PT("Ptolemy can’t save changes here. Choose a writable folder for the disk."))
        }
    }

    static func stopMessage(_ code: Int32, crashed: Bool) -> String {
        if crashed { return "The viewer quit unexpectedly (signal \(code)). Check the session log before restarting." }
        switch code {
        case 1: return "Check that the installed disk, mach_kernel and Extensions.mkext are from the same Snow Leopard installation."
        case 66: return "The installer image has no Mac OS X volume this machine can start from. Choose a Snow Leopard installer image in the machine’s settings."
        case 68: return "The installer image is already attached. Eject it in Finder on the Mac or in the other machine, then try again."
        case 69: return "This disk has no Mac OS X system to start. Choose a Snow Leopard installer image in the machine’s settings to install one."
        case 2, 7: return "The virtual processor stopped. Check the session log. If you selected two processors, try one."
        case 4: return "Snow Leopard reported a kernel panic. Check the session log before restarting."
        case 73: return "Couldn’t open saved changes. Close any other session and check the original disk and its .ptolemy.sqlite file."
        case 74: return "Snow Leopard requested unsupported sleep. Unsaved work may be lost. After restarting, set computer sleep to Never in Energy Saver."
        case 75: return "Couldn’t finish saving changes. Keep the disk and all its .ptolemy.sqlite files together. Check free space and permissions before reopening."
        case 77: return "Ethernet could not start. Open Snow Leopard Setup and select Off to start without networking."
        case 76: return "Metal graphics could not start. Check GPU availability and the session log."
        default: return "The viewer stopped (status \(code)). Check the session log for details."
        }
    }

    static func bootFiles(_ folder: URL) -> [URL] {
        let kernel = folder.appendingPathComponent("mach_kernel")
        return [fm.isReadableFile(atPath: kernel.path) ? kernel : folder.appendingPathComponent("esp/mach_kernel"),
                folder.appendingPathComponent("Extensions.mkext")]
    }

    // Shared by every machine. An environment override lasts only for this process.
    static let smcKey = "NativeSnowSMC"
    static let defaultSMC = fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/Ptolemy/AppleSMC.txt")
    static var smc: URL {
        resolveSMC(in: .standard, override: ProcessInfo.processInfo.environment["PT_OSK_FILE"], fallback: defaultSMC)
    }

    static func resolveSMC(in defaults: UserDefaults, override: String?, fallback: URL) -> URL {
        if let override, !override.isEmpty {
            let url = URL(fileURLWithPath: override)
            if validKey(url) { return url }
        }
        if let saved = defaults.url(forKey: smcKey), validKey(saved) { return saved }
        return fallback
    }

    static func validate(_ url: URL) throws {
        guard url.pathExtension.lowercased() == "qcow2" else {
            throw InstallError("Snow Leopard needs a .qcow2 disk. To install from a DVD image, make a new disk in the machine’s settings and choose the image as its installer.")
        }
        try SnowMedia.validateDisk(url)
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        guard try file.read(upToCount: 8)?.last == 3 else {
            throw InstallError("Choose a standalone QCOW2 version 3 disk for native Snow Leopard.")
        }
    }

    static func validKey(_ key: URL) -> Bool {
        guard let attributes = try? fm.attributesOfItem(atPath: key.path),
              attributes[.type] as? FileAttributeType == .typeRegular,
              (attributes[.ownerAccountID] as? NSNumber)?.uint32Value == getuid(),
              let mode = attributes[.posixPermissions] as? NSNumber,
              mode.intValue & 0o077 == 0 else { return false }
        return SnowMedia.validSMC(key)
    }

    static func offerSingleCPU(_ child: Process, code: Int32, crashed: Bool) -> Bool {
        child.environment?["PT_XNU_SMP"] == "2" && (crashed || [2, 4, 7].contains(code))
    }

    static func process(disk: URL, folder: URL, key: URL, check: Bool = false, save: Bool = keepChanges,
                        network: SnowNetwork = .off, processorOverride: Int? = nil, installer: URL? = nil) throws -> Process {
        try validate(disk)
        var files = bootFiles(folder)
        #if SNOW_PRIMARY
        // Separate boot files are optional: without them the viewer reads the kernel and driver cache from the disk's own
        // system, or from the installer image while the disk has none.
        if installer != nil || !files.allSatisfy({ fm.isReadableFile(atPath: $0.path) }) { files = [] }
        if let installer { try regular(installer) }
        if !check && !save { try validateTemporarySession(disk) }
        #endif
        for file in files { try regular(file) }
        guard validKey(key) else {
            throw InstallError("Choose your own 64-byte AppleSMC file with owner-only permissions.")
        }
        guard let viewer = Bundle.main.url(forAuxiliaryExecutable: "ptolemy-snow") else {
            throw InstallError("The native Snow Leopard viewer is missing from this build.")
        }
        let child = Process()
        child.executableURL = viewer
        child.arguments = [check ? "--check-desktop" : "--disk", disk.path] + files.map { $0.path }
        child.environment = ["PT_OSK_FILE": key.path, "PT_GUEST_SYSTEM": "Snow Leopard",
                             "PT_POINTER_V2": ProcessInfo.processInfo.environment["PT_POINTER_V2"] ?? "1",
                             "HOME": fm.homeDirectoryForCurrentUser.path,
                             "TMPDIR": fm.temporaryDirectory.path, "PATH": "/usr/bin:/bin:/usr/sbin:/sbin"]
        #if SNOW_PRIMARY
        if let installer, !check { child.environment?["PT_SNOW_INSTALLER"] = installer.path }
        child.environment?["PT_XNU_PANEL"] = resolution
        if !check {
            child.environment?["PT_XNU_VERBOSE"] = ProcessInfo.processInfo.environment["PT_XNU_VERBOSE"] == "1" ? "1" : "0"
        }
        child.environment?["PT_XNU_VRAM"] = String(videoMemory)
        child.environment?["OPTICS_INTERNAL"] = renderScale
        child.environment?.merge(SnowWeb.saved(in: .standard).environment(check ? .off : network)) { old, _ in old }
        if !check {
            child.environment?["PT_SNOW_WINDOW_ID"] = UUID().uuidString
            // This Mac's camera as a USB camera, as for the PowerPC machines:
            // it runs only while a Snow Leopard program has it open.
            child.environment?["PT_CAMERA"] = ProcessInfo.processInfo.environment["PT_CAMERA"] ?? "1"
        }
        child.environment?.merge(audioEnvironment(enabled: adaptiveAudio, check: check)) { _, new in new }
        let count = activeProcessors(processorOverride ?? processors, network: check ? .off : network)
        child.environment?.merge(processorEnvironment(count)) { _, new in new }
        child.environment?.merge(memoryEnvironment(memory)) { _, new in new }
        child.environment?.merge(speedEnvironment(cpuSpeed, check: check)) { _, new in new }
        if !check && network != .off {
            child.environment?["PT_SNOW_NET"] = network.rawValue
        }
        if sharing, let tool = Bundle.main.url(forResource: "guest-share", withExtension: nil) {
            child.environment?["PT_SNOW_TOOLS"] = tool.path
            // Wait for the desktop and an existing login agent before installing.
            if !check { child.environment?["PT_SNOW_TOOLS_AUTO"] = "1" }
        } else if sharing {
            throw InstallError("The Snow Leopard sharing helper is missing from this build.")
        }
        if !check && save {
            try validateSaveLocation(disk)
            child.environment?["PT_XNU_OVERLAY"] = overlay(disk).path
        }
        #endif
        return child
    }
}

enum SnowMedia {
    static func workspace(beside folder: URL) -> URL? {
        let fm = FileManager.default
        guard fm.isWritableFile(atPath: folder.path),
              let volume = try? folder.resourceValues(forKeys: [.volumeURLKey]).volume,
              volume.path != "/", volume.path != "/System/Volumes/Data",
              !folder.path.contains(","), !folder.path.contains("\n") else { return nil }
        return folder
    }

    static func isSnowInstaller(_ volume: URL) -> Bool {
        let path = volume.appendingPathComponent("System/Library/CoreServices/SystemVersion.plist")
        guard let data = try? Data(contentsOf: path),
              let info = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any],
              let version = info["ProductVersion"] as? String else { return false }
        return version == "10.6" || version.hasPrefix("10.6.")
    }

    static func validateDisk(_ url: URL) throws {
        try regular(url)
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        let bytes = try file.read(upToCount: 104) ?? Data()
        guard bytes.count == 104, bytes.prefix(7).elementsEqual([81, 70, 73, 251, 0, 0, 0]),
              [2, 3].contains(bytes[7]), bytes[8..<16].allSatisfy({ $0 == 0 }),
              bytes[7] == 2 || bytes[79] & 4 == 0 else {
            throw InstallError("Choose a standalone Snow Leopard .qcow2 disk.")
        }
    }

    static func validSMC(_ url: URL) -> Bool {
        guard (try? url.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true,
              let file = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? file.close() }
        guard var data = try? file.read(upToCount: 67) else { return false }
        if data.last == 10 {
            data.removeLast()
            if data.last == 13 { data.removeLast() }
        }
        return data.count == 64 && data.allSatisfy { (32...126).contains($0) && $0 != 34 && $0 != 92 }
    }
}

/// One Snow Leopard machine in the list: a disk and how it runs. The fields
/// mirror the NativeSnow settings, which always describe the active machine.
struct SnowMachine: Codable, Equatable {
    var id = UUID().uuidString
    var name = "Snow Leopard"
    var disk: String?
    var bootFiles: String?
    var installer: String?  // an installer image left in the machine's drive
    var smc: String?       // Legacy only. SnowLibrary migrates this on load.
    var panel = "auto"
    var processors = 1
    var cpuSpeed: Int?      // 1..100%; nil: 100 (unrestricted)
    var videoMemory: Int?
    var renderScale: String?
    var web: String?
    var memory: Int?        // GB; nil in a list from before the choice: 1
    var keepChanges: Bool?  // nil uses the default for this build
    var sharing = true
    var adaptiveAudio = false
    var network = SnowNetwork.standard.rawValue
    var diskURL: URL? { disk.map { URL(fileURLWithPath: $0) } }

    #if SNOW_PRIMARY
    // Reuse the hardware preferences without carrying over another system's media.
    func newMachine(for url: URL?) -> SnowMachine {
        var fresh = self
        fresh.id = UUID().uuidString
        fresh.name = url?.deletingPathExtension().lastPathComponent ?? "Snow Leopard"
        fresh.disk = nil
        fresh.network = SnowNetwork.standard.rawValue
        fresh.keepChanges = nil
        fresh.memory = max(memory ?? 1, NativeSnow.newMachineMemory)
        fresh.installer = nil
        fresh.bootFiles = SnowSetup.noFolder.path
        return fresh
    }
    #endif
}

/// The Snow Leopard machines, kept in the launcher's defaults. Selecting a
/// machine copies it into the NativeSnow settings (activate); a change made
/// through those settings is copied back (capture).
enum SnowLibrary {
    static let key = "SnowMachines", activeKey = "SnowMachineActive"

    static func capture(_ machine: inout SnowMachine, from d: UserDefaults) {
        machine.disk = d.url(forKey: NativeSnow.diskKey)?.path
        machine.bootFiles = d.url(forKey: "NativeSnowBootFiles")?.path
        machine.installer = d.url(forKey: NativeSnow.installerKey)?.path
        machine.panel = d.string(forKey: "NativeSnowPanel") ?? "auto"
        machine.processors = d.integer(forKey: "NativeSnowProcessors") == 2 ? 2 : 1
        let spd = d.integer(forKey: "NativeSnowCPUSpeed")
        machine.cpuSpeed = (1...99).contains(spd) ? spd : nil
        machine.memory = [2, 4].contains(d.integer(forKey: "NativeSnowMemory")) ? d.integer(forKey: "NativeSnowMemory") : 1
        machine.keepChanges = d.object(forKey: NativeSnow.saveKey) as? Bool
        machine.sharing = d.object(forKey: NativeSnow.sharingKey) as? Bool ?? true
        machine.adaptiveAudio = d.bool(forKey: "NativeSnowAdaptiveAudio")
        machine.videoMemory = NativeSnow.vram(d.integer(forKey: NativeSnow.vramKey))
        machine.renderScale = d.string(forKey: NativeSnow.scaleKey).map { NativeSnow.scale($0) }
        machine.web = SnowWeb.saved(in: d).rawValue
        machine.network = SnowNetwork.saved(in: d, hasDisk: machine.disk != nil).rawValue
    }

    static func activate(_ machine: SnowMachine, in d: UserDefaults) {
        func url(_ path: String?, _ key: String) {
            if let path { d.set(URL(fileURLWithPath: path), forKey: key) } else { d.removeObject(forKey: key) }
        }
        url(machine.disk, NativeSnow.diskKey)
        url(machine.bootFiles, "NativeSnowBootFiles")
        url(machine.installer, NativeSnow.installerKey)
        d.set(machine.panel, forKey: "NativeSnowPanel")
        d.set(machine.processors, forKey: "NativeSnowProcessors")
        if let spd = machine.cpuSpeed, (1...99).contains(spd) { d.set(spd, forKey: "NativeSnowCPUSpeed") } else { d.removeObject(forKey: "NativeSnowCPUSpeed") }
        d.set([2, 4].contains(machine.memory ?? 1) ? machine.memory ?? 1 : 1, forKey: "NativeSnowMemory")
        if let keep = machine.keepChanges { d.set(keep, forKey: NativeSnow.saveKey) } else { d.removeObject(forKey: NativeSnow.saveKey) }
        d.set(machine.sharing, forKey: NativeSnow.sharingKey)
        d.set(machine.adaptiveAudio, forKey: "NativeSnowAdaptiveAudio")
        d.set(NativeSnow.vram(machine.videoMemory ?? 256), forKey: NativeSnow.vramKey)
        d.set(machine.renderScale, forKey: NativeSnow.scaleKey)
        d.set(machine.web ?? SnowWeb.modern.rawValue, forKey: SnowWeb.key)
        d.set(machine.network, forKey: SnowNetwork.preferenceKey)
        d.set(machine.id, forKey: activeKey)
    }

    /// Never empty: the settings of a launcher from before there was a list
    /// become the first machine, with or without a disk.
    static func load(from d: UserDefaults) -> [SnowMachine] {
        if let data = d.data(forKey: key), var list = try? JSONDecoder().decode([SnowMachine].self, from: data), !list.isEmpty {
            // Older versions mirrored the active machine's path into NativeSnowSMC.
            // Recover a usable selection from the list if that path is missing or stale.
            if list.contains(where: { $0.smc != nil }) {
                let saved = d.url(forKey: NativeSnow.smcKey)
                if saved.map(NativeSnow.validKey) != true {
                    let paths = ([list[active(list, in: d)].smc] + list.map(\.smc))
                        .compactMap { $0 }.filter { !$0.isEmpty }.map { URL(fileURLWithPath: $0) }
                    if let url = paths.first(where: NativeSnow.validKey) ?? saved ?? paths.first {
                        d.set(url, forKey: NativeSnow.smcKey)
                    }
                }
                for i in list.indices { list[i].smc = nil }
                save(list, to: d)
            }
            return list
        }
        var first = SnowMachine()
        capture(&first, from: d)
        if let disk = first.diskURL { first.name = disk.deletingPathExtension().lastPathComponent }
        #if SNOW_PRIMARY
        if first.disk == nil, d.object(forKey: NativeSnow.memoryKey) == nil { first.memory = NativeSnow.newMachineMemory }
        #endif
        save([first], to: d)
        d.set(first.id, forKey: activeKey)
        return [first]
    }

    static func save(_ list: [SnowMachine], to d: UserDefaults) {
        if let data = try? JSONEncoder().encode(list) { d.set(data, forKey: key) }
    }

    static func active(_ list: [SnowMachine], in d: UserDefaults) -> Int {
        list.firstIndex { $0.id == d.string(forKey: activeKey) } ?? 0
    }

    /// "Name Copy", "Name Copy 2"…: unused among the machines and, for a disk, in its folder.
    static func copyName(_ name: String, taken: (String) -> Bool) -> String {
        var candidate = name + " Copy", n = 2
        while taken(candidate) {
            candidate = "\(name) Copy \(n)"
            n += 1
        }
        return candidate
    }

    static func capacity(_ disk: URL) throws -> UInt64 {
        try NativeSnow.validate(disk)
        let file = try FileHandle(forReadingFrom: disk)
        defer { try? file.close() }
        guard let bytes = try file.read(upToCount: 32), bytes.count == 32 else {
            throw InstallError("Cannot read the disk size.")
        }
        let size = bytes[24..<32].reduce(UInt64(0)) { $0 << 8 | UInt64($1) }
        guard size > 0, size % 512 == 0, size <= 1 << 40 else { throw InstallError("Unsupported disk size.") }
        return size
    }

    static let growthSizes = NativeSnow.diskSizes + [320, 640]

    /// Work on copies only. Publish the disk and its firmware together by
    /// renaming a directory on the same volume after checking the source again.
    static func growCopy(_ source: URL, to gigabytes: Int) throws -> URL {
        let fm = FileManager.default, disk = source.resolvingSymlinksInPath()
        let bytes = try capacity(disk)
        guard growthSizes.contains(gigabytes), UInt64(gigabytes) << 30 > bytes else {
            throw InstallError("Choose a larger disk size.")
        }
        guard let tool = Bundle.main.executableURL?.deletingLastPathComponent().appendingPathComponent("ptolemy-resize"),
              fm.isExecutableFile(atPath: tool.path) else { throw InstallError("Missing the disk resize helper.") }
        let folder = disk.deletingLastPathComponent(), changes = NativeSnow.overlay(disk)
        func stamp(_ url: URL) throws -> [NSNumber] {
            let a = try fm.attributesOfItem(atPath: url.path)
            guard a[.type] as? FileAttributeType == .typeRegular, let date = a[.modificationDate] as? Date,
                  let size = a[.size] as? NSNumber, let inode = a[.systemFileNumber] as? NSNumber else {
                throw InstallError("The disk and saved changes must be regular files.")
            }
            return [inode, size, NSNumber(value: date.timeIntervalSince1970)]
        }
        func snapshot() throws -> [NSNumber] {
            guard !["-wal", "-journal", "-shm"].contains(where: { fm.fileExists(atPath: changes.path + $0) }) else {
                throw InstallError("The disk has active or unfinished changes. Start the saved session and shut it down cleanly before resizing.")
            }
            var info = try stamp(disk)
            if fm.fileExists(atPath: changes.path) { info += try stamp(changes) }
            return info
        }
        let before = try snapshot()
        let work = folder.appendingPathComponent(".snow-grow-" + UUID().uuidString)
        let stage = work.appendingPathComponent("stage.sparsebundle")
        let result = work.appendingPathComponent("result")
        let target = result.appendingPathComponent(disk.lastPathComponent)
        let mode: [FileAttributeKey: Any] = [.posixPermissions: 0o700]
        try fm.createDirectory(at: work, withIntermediateDirectories: false, attributes: mode)
        defer { try? fm.removeItem(at: work) }
        try fm.createDirectory(at: result, withIntermediateDirectories: false, attributes: mode)
        let saved = work.appendingPathComponent("changes.sqlite")
        if before.count > 3 {
            try fm.copyItem(at: changes, to: saved)
            guard try snapshot() == before else { throw InstallError("The source disk changed during the copy.") }
        }
        let hdi = "/usr/bin/hdiutil"
        _ = try command(hdi, ["create", "-quiet", "-size", "\(bytes / 512)b", "-type", "SPARSEBUNDLE",
                              "-imagekey", "sparse-band-size=16384", "-layout", "NONE", stage.path])
        func stageBytes() throws -> UInt64 {
            let data = try Data(contentsOf: stage.appendingPathComponent("Info.plist"))
            guard let info = try PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any],
                  info["band-size"] as? Int == 8388608, let length = info["size"] as? NSNumber else {
                throw InstallError("Unsupported temporary disk format.")
            }
            return length.uint64Value
        }
        guard try stageBytes() == bytes else { throw InstallError("Unexpected temporary disk size.") }
        _ = try command(tool.path, ["export", disk.path, String(bytes), work.path])
        if fm.fileExists(atPath: saved.path) { try fm.removeItem(at: saved) }
        _ = try command(hdi, ["resize", "-size", "\(gigabytes)g", stage.path])
        let expanded = try stageBytes()
        guard expanded >= UInt64(gigabytes) << 30 else { throw InstallError("The disk did not reach the requested size.") }
        _ = try command(tool.path, ["import", target.path, String(expanded), work.path])
        try NativeSnow.validate(target)
        guard try snapshot() == before else { throw InstallError("The source disk changed while resizing. Try again after shutdown.") }
        let name = disk.deletingPathExtension().lastPathComponent + " \(gigabytes) GB"
        var destination = folder.appendingPathComponent(name)
        var i = 2
        while fm.fileExists(atPath: destination.path) {
            destination = folder.appendingPathComponent(name + " \(i)")
            i += 1
        }
        try fm.moveItem(at: result, to: destination)
        return destination.appendingPathComponent(target.lastPathComponent)
    }

    /// A machine of its own: the disk and its saved changes are copied (a
    /// clone where the volume can), so neither machine sees the other's writes.
    static func duplicate(_ machine: SnowMachine, among list: [SnowMachine]) throws -> SnowMachine {
        guard let disk = machine.diskURL else { throw InstallError("Choose a disk for this machine before duplicating it.") }
        let fm = FileManager.default, folder = disk.deletingLastPathComponent()
        guard fm.isWritableFile(atPath: folder.path) else {
            throw InstallError("Cannot duplicate: the disk's folder is not writable.")
        }
        let base = disk.deletingPathExtension().lastPathComponent
        let leaf = copyName(base) { fm.fileExists(atPath: folder.appendingPathComponent($0 + ".qcow2").path) }
        let target = folder.appendingPathComponent(leaf + ".qcow2")
        var copied = [URL]()
        do {
            for (from, to) in [(disk, target), (NativeSnow.overlay(disk), NativeSnow.overlay(target))]
            where fm.fileExists(atPath: from.path) {
                try fm.copyItem(at: from, to: to)  // clones on APFS
                copied.append(to)
            }
        } catch {
            copied.forEach { try? fm.removeItem(at: $0) }
            throw error
        }
        var copy = machine
        copy.id = UUID().uuidString
        copy.disk = target.path
        copy.name = copyName(machine.name) { name in list.contains { $0.name == name } }
        return copy
    }
}

#if SNOW_PRIMARY
/// Keep edits local until the user starts a session. A file picker never changes the running machine.
final class SnowSetup: NSObject {
    var disk: URL?
    var folder: URL
    var installer: URL?
    private let paths = (0..<3).map { _ in NSTextField(labelWithString: "") }
    private let video = NSPopUpButton(frame: .zero, pullsDown: false)
    private let graphics = NSPopUpButton(frame: .zero, pullsDown: false)
    private let webMode = NSPopUpButton(frame: .zero, pullsDown: false)
    var web: SnowWeb { SnowWeb.allCases[webMode.indexOfSelectedItem] }
    var videoMemory: Int { NativeSnow.vram(video.selectedTag()) }
    var renderScale: String { renderScales[max(0, graphics.indexOfSelectedItem)] }
    private let ethernet = NSPopUpButton(frame: .zero, pullsDown: false)
    private let netHint = NSTextField(wrappingLabelWithString: "")
    var network: SnowNetwork { SnowNetwork.allCases[ethernet.indexOfSelectedItem] }
    private let allowChanges = NSButton(checkboxWithTitle: PT("Allow changes"), target: nil, action: nil)
    private let advanced = NSAlert()
    private let detail = NSTextField(wrappingLabelWithString: "")
    private let alert = NSAlert()
    var save: Bool { allowChanges.state == .on }
    // The rest of the machine's settings, in the same sheet.
    private let nameField = NSTextField(string: "")
    private let panel = NSPopUpButton(frame: .zero, pullsDown: false)
    private let cores = NSPopUpButton(frame: .zero, pullsDown: false)
    private let speed = SpeedSlider()
    private let ram = NSPopUpButton(frame: .zero, pullsDown: false)
    private let tools = NSButton(checkboxWithTitle: PT("Sharing tools: clipboard, files, drag and drop"), target: nil, action: nil)
    private let audio = NSButton(checkboxWithTitle: PT("Adaptive audio (experimental)"), target: nil, action: nil)
    var hasName: Bool { !nameField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty }
    var name: String {
        let text = nameField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        return text.isEmpty ? (disk?.deletingPathExtension().lastPathComponent ?? "Snow Leopard") : text
    }
    var resolution: String { panel.selectedItem?.representedObject as? String ?? "auto" }
    var processors: Int { cores.indexOfSelectedItem == 1 ? 2 : 1 }
    var cpuSpeed: Int { speed.percent }
    var memory: Int { NativeSnow.memory(choice: ram.selectedTag()) }
    var sharing: Bool { tools.state == .on }
    var adaptiveAudio: Bool { audio.state == .on }
    /// Cancel, save the settings, or save them and start.
    enum Choice { case cancel, save, start }

    init(disk: URL?, folder: URL, installer: URL? = nil, machine: SnowMachine? = nil, canStart: Bool = true) {
        self.disk = disk
        self.folder = folder
        self.installer = installer
        super.init()
        alert.messageText = machine == nil ? PT("Set up Snow Leopard") : PT("Snow Leopard Settings")
        alert.informativeText = PT("Choose an existing disk or create a new disk and select a Snow Leopard installer.")
        alert.addButton(withTitle: PT("Start"))
        alert.addButton(withTitle: PT("Cancel"))
        alert.addButton(withTitle: PT("Save"))
        startable = canStart
        nameField.stringValue = machine?.name ?? ""
        nameField.placeholderString = "Snow Leopard"
        for mode in ["auto"] + NativeSnow.panels {
            panel.addItem(withTitle: mode == "auto" ? PT("Fit to Display") : mode.replacingOccurrences(of: "x", with: " × "))
            panel.lastItem?.representedObject = mode
        }
        let chosen = machine?.panel ?? NativeSnow.preference
        panel.selectItem(at: max(0, (["auto"] + NativeSnow.panels).firstIndex(of: chosen) ?? 0))
        cores.addItems(withTitles: [PT("1 processor"), PT("2 processors (experimental)")])
        cores.selectItem(at: (machine?.processors ?? NativeSnow.processors) == 2 ? 1 : 0)
        speed.steps = NativeSnow.speedSteps
        speed.minValue = 0
        speed.maxValue = Double(speed.steps.count - 1)
        speed.numberOfTickMarks = speed.steps.count
        speed.allowsTickMarkValuesOnly = true
        let savedSpeed = machine?.cpuSpeed ?? NativeSnow.cpuSpeed
        speed.doubleValue = Double(speed.steps.firstIndex { $0.percent >= savedSpeed } ?? speed.steps.count - 1)
        speed.isContinuous = true
        speed.target = speed
        speed.action = #selector(SpeedSlider.changed)
        speed.widthAnchor.constraint(equalToConstant: 145).isActive = true
        speed.setAccessibilityLabel(PT("CPU speed in percent"))
        speed.changed()
        for gigabytes in NativeSnow.memoryChoices {
            ram.addItem(withTitle: PT("%@ GB", gigabytes))
            ram.lastItem?.tag = gigabytes
        }
        ram.selectItem(withTag: NativeSnow.memory(choice: machine?.memory ?? NativeSnow.memory))
        ram.toolTip = PT("Takes effect at the next start.")
        tools.state = (machine?.sharing ?? NativeSnow.sharing) ? .on : .off
        tools.toolTip = PT("Adds a PTTOOLS disk and installs the sharing helper in Snow Leopard when its desktop first appears. Any guest application can read what you send.")
        audio.state = (machine?.adaptiveAudio ?? NativeSnow.adaptiveAudio) ? .on : .off
        audio.toolTip = PT("Adjust playback timing to reduce crackling. May change how music sounds.")
        var rows = [[NSView]]()
        rows.append([NSTextField(labelWithString: PT("Name")), nameField, NSGridCell.emptyContentView])
        func fileRow(_ i: Int, _ name: String) -> [NSView] {
            let button = NSButton(title: PT("Choose…"), target: self, action: #selector(pick(_:)))
            button.tag = i
            button.setAccessibilityLabel(PT("Choose %@", name))
            paths[i].lineBreakMode = .byTruncatingMiddle
            paths[i].setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
            // A second button: a new blank disk, or no boot files or installer image at all.
            let other = NSButton(title: i == 0 ? PT("New…") : PT("None"), target: self, action: i == 0 ? #selector(newDisk) : #selector(clear(_:)))
            other.tag = i
            other.setAccessibilityLabel(i == 0 ? PT("New Disk") : PT("No %@", name))
            let pair = NSStackView(views: [button, other])
            pair.spacing = 6
            return [NSTextField(labelWithString: name), paths[i], pair]
        }
        rows.append(fileRow(0, PT("Disk")))
        rows.append(fileRow(2, PT("Installer")))
        let advancedGrid = NSGridView(views: [fileRow(1, PT("Boot files"))])
        advancedGrid.column(at: 1).width = 245
        advancedGrid.rowAlignment = .firstBaseline
        advancedGrid.frame.size = advancedGrid.fittingSize
        advanced.accessoryView = advancedGrid
        advanced.messageText = PT("Advanced Settings")
        advanced.informativeText = PT("The kernel and driver cache are read from the disk’s own system, or from the installer image while it has none.")
        advanced.addButton(withTitle: PT("Done"))
        advanced.addButton(withTitle: PT("Cancel"))

        let keep = machine.map { $0.keepChanges ?? true } ?? NativeSnow.keepChanges
        allowChanges.state = keep ? .on : .off
        allowChanges.target = self
        allowChanges.action = #selector(update)
        let more = NSButton(title: PT("Advanced…"), target: self, action: #selector(showAdvanced))
        rows.append([NSTextField(labelWithString: PT("Session")), allowChanges, more])
        ethernet.addItems(withTitles: SnowNetwork.allCases.map { $0.title })
        ethernet.selectItem(withTitle: (machine.flatMap { SnowNetwork(rawValue: $0.network) } ?? SnowNetwork.remembered(for: disk)).title)
        webMode.addItems(withTitles: SnowWeb.allCases.map { $0.title })
        webMode.selectItem(withTitle: (SnowWeb(rawValue: machine?.web ?? "") ?? SnowWeb.saved(in: .standard)).title)
        webMode.target = self
        webMode.action = #selector(update)
        for mb in NativeSnow.vramChoices {
            video.addItem(withTitle: mb == 256 ? PT("256 MB (recommended for 1080p)") : PT("%@ MB", mb))
            video.lastItem?.tag = mb
        }
        video.selectItem(withTag: NativeSnow.vram(machine?.videoMemory ?? NativeSnow.videoMemory))
        graphics.addItems(withTitles: renderScales.map { $0 == "1" ? PT("As the System Draws") : PT("%@× Sharper", $0.replacingOccurrences(of: ".", with: Locale.current.decimalSeparator ?? ".")) })
        graphics.selectItem(at: renderScales.firstIndex(of: NativeSnow.scale(machine?.renderScale)) ?? 0)
        ethernet.target = self
        ethernet.action = #selector(update)
        rows.append([NSTextField(labelWithString: PT("Network")), ethernet, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Web pages")), webMode, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Display")), panel, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Graphics memory")), video, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("3D Graphics")), graphics, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Processors")), cores, NSGridCell.emptyContentView])
        let pace = NSStackView(views: [speed, speed.label])
        pace.spacing = 8
        rows.append([NSTextField(labelWithString: PT("CPU Speed")), pace, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Memory")), ram, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Sharing")), tools, NSGridCell.emptyContentView])
        rows.append([NSTextField(labelWithString: PT("Sound")), audio, NSGridCell.emptyContentView])
        let grid = NSGridView(views: rows)
        grid.rowSpacing = 5
        grid.rowAlignment = .firstBaseline
        grid.column(at: 1).width = 245
        detail.textColor = .secondaryLabelColor
        detail.font = .systemFont(ofSize: NSFont.smallSystemFontSize)
        netHint.font = detail.font
        netHint.widthAnchor.constraint(equalToConstant: 435).isActive = true
        netHint.heightAnchor.constraint(equalToConstant: 40).isActive = true
        let stack = NSStackView(views: [grid, netHint, detail])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 12
        detail.widthAnchor.constraint(equalToConstant: 435).isActive = true
        detail.heightAnchor.constraint(equalToConstant: 54).isActive = true
        update()
        stack.frame.size = stack.fittingSize
        alert.accessoryView = stack
    }

    @objc private func showAdvanced() {
        let originalFolder = folder
        if advanced.runModal() != .alertFirstButtonReturn {
            folder = originalFolder
        }
        update()
    }

    @objc private func pick(_ button: NSButton) {
        let picker = NSOpenPanel()
        picker.canChooseDirectories = button.tag == 1
        picker.canChooseFiles = button.tag != 1
        picker.message = [PT("Choose a Snow Leopard disk (.qcow2)."),
                          PT("Choose a folder with mach_kernel and Extensions.mkext, to start from those instead of the disk’s own."),
                          PT("Choose a Snow Leopard installer image (.dmg, .iso, .cdr or .toast).")][button.tag]
        guard picker.runModal() == .OK, let url = picker.url else { return }
        switch button.tag {
        case 0:
            disk = url
            ethernet.selectItem(withTitle: SnowNetwork.remembered(for: url).title)
        case 1: folder = url
        default: installer = url
        }
        update()
    }

    /// No separate boot files (the disk's own system starts), or no installer image in the drive.
    @objc private func clear(_ button: NSButton) {
        if button.tag == 1 { folder = Self.noFolder } else { installer = nil }
        update()
    }
    static let noFolder = URL(fileURLWithPath: "/var/empty", isDirectory: true)

    /// A blank disk for a new installation. It keeps its changes: there is nothing else on it.
    @objc private func newDisk() {
        let picker = NSSavePanel()
        picker.message = PT("Name the new disk. It only takes the space Snow Leopard uses.")
        picker.nameFieldStringValue = "Snow Leopard.qcow2"
        let sizes = NSPopUpButton(frame: .zero, pullsDown: false)
        for gigabytes in NativeSnow.diskSizes {
            sizes.addItem(withTitle: PT("%@ GB", gigabytes))
            sizes.lastItem?.tag = gigabytes
        }
        sizes.selectItem(withTag: 40)
        let row = NSStackView(views: [NSTextField(labelWithString: PT("Size:")), sizes])
        row.edgeInsets = NSEdgeInsets(top: 8, left: 12, bottom: 8, right: 12)
        picker.accessoryView = row
        guard picker.runModal() == .OK, var url = picker.url else { return }
        if url.pathExtension.lowercased() != "qcow2" { url.appendPathExtension("qcow2") }
        do {
            try NativeSnow.createDisk(at: url, gigabytes: sizes.selectedTag())
            disk = url
            allowChanges.state = .on
        } catch { detail.stringValue = error.localizedDescription; return }
        update()
    }

    @objc private func update() {
        let ownFiles = NativeSnow.bootFiles(folder).allSatisfy { FileManager.default.isReadableFile(atPath: $0.path) }
        for (i, (field, path)) in zip(paths, [disk, folder, installer]).enumerated() {
            field.stringValue = path?.path ?? (i == 0 ? PT("Choose or make a disk") : PT("None"))
            field.toolTip = path?.path
        }
        if !ownFiles {
            paths[1].stringValue = PT("From the disk")
            paths[1].toolTip = PT("The kernel and driver cache are read from the disk’s own system, or from the installer image while it has none.")
        }
        alert.buttons[0].isEnabled = false
        if alert.buttons.count > 2 { alert.buttons[2].isEnabled = false }
        detail.toolTip = nil
        webMode.isEnabled = network == .nat
        switch network {
        case .off: netHint.stringValue = PT("Snow Leopard will start without an Ethernet adapter.")
        case .isolated: netHint.stringValue = PT("Private address only. No internet or local network access.")
        case .nat: netHint.stringValue = web == .modern
            ? PT("Mac-rendered web pages, internet and local network access. On first use, apply USB Ethernet in Network preferences.")
            : PT("Allows internet and local network access. On first use, apply USB Ethernet in Network preferences.")
        }
        do {
            guard let disk else { throw InstallError(PT("Choose an installed disk to continue.")) }
            try NativeSnow.validate(disk)
            if let installer { try regular(installer) }
            let blank = NativeSnow.isBlank(disk)
            guard !blank || installer != nil else { throw InstallError(PT("This disk is blank. Choose a Snow Leopard installer image to install from.")) }
            if !save { try NativeSnow.validateTemporarySession(disk) }
            if save && blank {
                try NativeSnow.validateSaveLocation(disk)
                detail.stringValue = PT("Starts from the installer image. Format the disk with Disk Utility from the installer’s Utilities menu, then install. The installation is kept in %@.", NativeSnow.overlay(disk).lastPathComponent)
                detail.toolTip = NativeSnow.overlay(disk).path
            } else if save {
                try NativeSnow.validateSaveLocation(disk)
                detail.stringValue = PT("Changes are saved automatically.")
                detail.toolTip = NativeSnow.overlay(disk).path
            } else {
                detail.stringValue = PT("Starts from the original disk without loading saved changes. All changes in this session will be discarded.")
            }
            alert.buttons[0].isEnabled = startable
            if alert.buttons.count > 2 { alert.buttons[2].isEnabled = true }
        } catch { detail.stringValue = error.localizedDescription }
    }
    private var startable = true

    func choose() -> Choice {
        switch alert.runModal() {
        case .alertFirstButtonReturn: return .start
        case .alertThirdButtonReturn: return .save
        default: return .cancel
        }
    }
}
#endif
