import Foundation

// Swift side of the device's dashboard layout (src/dash_layout.h).
//
// The wire format IS the config file's text — the same bytes that sit at
// /config/dashboard.cfg on the card. Keeping one representation means there is
// no third encoding to keep in step: what the rider edits here is literally
// what lands in the file, and what a hand-edited file says is exactly what this
// editor shows.
//
// The field ids and size names below MUST match dash_layout.cpp's tables. They
// are the contract; the labels are cosmetic.

struct DashField: Identifiable, Hashable {
    let id: String        // "power3s" — the config token
    let label: String     // "Power (3s)" — what the rider picks from
    let detail: String    // where the number comes from

    // Ordered as they appear in the picker. Every one maps to something the
    // device already measures — a paired sensor, the recorder, the GPS, or the
    // elevation grid baked into the map tiles.
    static let all: [DashField] = [
        .init(id: "speed",      label: "Speed",        detail: "GPS"),
        .init(id: "avgspeed",   label: "Avg speed",    detail: "Distance / moving time"),
        .init(id: "power3s",    label: "Power (3s)",   detail: "Power meter, 3s average"),
        .init(id: "power",      label: "Power",        detail: "Power meter, instant"),
        .init(id: "hr",         label: "Heart rate",   detail: "Heart-rate strap"),
        .init(id: "cadence",    label: "Cadence",      detail: "Cadence sensor or power meter"),
        .init(id: "distance",   label: "Distance",     detail: "This ride"),
        .init(id: "ridetime",   label: "Ride time",    detail: "Elapsed"),
        .init(id: "movingtime", label: "Moving time",  detail: "Elapsed minus stops"),
        .init(id: "climb",      label: "Climb",        detail: "From the map elevation grid"),
        .init(id: "grade",      label: "Grade",        detail: "From the map elevation grid"),
        .init(id: "altitude",   label: "Altitude",     detail: "From the map elevation grid"),
        .init(id: "battery",    label: "Battery",      detail: "Fuel gauge"),
        .init(id: "sats",       label: "Satellites",   detail: "GPS"),
        .init(id: "clock",      label: "Clock",        detail: "Time of day"),
        .init(id: "routeleft",  label: "Route left",   detail: "Distance to the end of the route"),
        .init(id: "sensors", label: "Sensors", detail: "Battery levels of connected sensors"),
        .init(id: "radar", label: "Radar", detail: "Varia rear traffic · vertical tile"),
    ]

    static func named(_ id: String) -> DashField? { all.first { $0.id == id } }
}

enum DashSize: String, CaseIterable, Identifiable {
    case small, medium, large, hero
    var id: String { rawValue }

    var label: String {
        switch self {
        case .small:  return "Small"
        case .medium: return "Medium"
        case .large:  return "Large"
        case .hero:   return "Hero"
        }
    }

    /// Height share, matching kWeight in ui_render.cpp — the preview is only
    /// honest if it divides the panel the same way the device does.
    var weight: Int {
        switch self {
        case .small: return 2
        case .medium: return 3
        case .large: return 4
        case .hero: return 8
        }
    }
}

struct DashItem: Identifiable, Hashable {
    let id = UUID()
    var field: String
    var size: DashSize
    var half: Bool
    var vertical: Bool = false
    var heightPercent: Int = 100
    var bottomAligned: Bool = false
    var isVertical: Bool { field == "radar" }

    var fieldLabel: String { DashField.named(field)?.label ?? field }

    /// The caption the DEVICE draws above this field — kFields in
    /// dash_layout.cpp. Uppercasing the picker label matches every entry except
    /// the 3 s power average, whose panel caption uses a middot, and the layout
    /// preview has to show what the panel will show.
    var panelLabel: String {
        field == "power3s" ? "POWER · 3S" : fieldLabel.uppercased()
    }
}

struct DashLayout: Equatable {
    var items: [DashItem]

    static func == (a: DashLayout, b: DashLayout) -> Bool {
        a.configText == b.configText
    }

    /// At most 12, matching DASH_MAX_ITEMS — the device silently stops parsing
    /// past that, so the editor must not let a rider build a layout whose tail
    /// would vanish without explanation.
    static let maxItems = 12

    init(items: [DashItem]) { self.items = items }

    /// Parse the device's config text. Deliberately as forgiving as the
    /// firmware's dashParse: unknown tokens are skipped, not fatal, so a
    /// hand-edited file with one typo still opens in the editor.
    init(text: String) {
        var out: [DashItem] = []
        for rawLine in text.split(separator: "\n", omittingEmptySubsequences: false) {
            let line = rawLine.split(separator: "#", maxSplits: 1,
                                     omittingEmptySubsequences: false)[0]
            let tok = line.split(whereSeparator: { $0 == " " || $0 == "\t" || $0 == "\r" })
            guard let first = tok.first, DashField.named(String(first)) != nil else { continue }
            let size = tok.count > 1 ? DashSize(rawValue: String(tok[1])) ?? .medium : .medium
            let half = tok.dropFirst().contains { $0 == "half" }
            out.append(DashItem(field: String(first), size: size, half: half,
                                vertical: tok.dropFirst().contains { $0 == "vertical" },
                                heightPercent: tok.dropFirst().compactMap { ["height=50": 50, "height=75": 75, "height=100": 100][String($0)] }.last ?? 100,
                                bottomAligned: tok.dropFirst().filter { $0 == "position=top" || $0 == "position=bottom" }.last == "position=bottom"))
            if out.count >= DashLayout.maxItems { break }
        }
        items = out
        items = normalizedItems
    }

    /// Serialize back to the config file's text, byte-compatible with
    /// dashSerialize() so a round trip through the device changes nothing.
    var configText: String {
        var s = "# OpenTrailPaper dashboard layout\n"
        s += "# <field> <small|medium|large|hero> [half|vertical] [height=50|75|100]\n"
        s += "# 'half' shares the row with the next 'half' field.\n"
        for it in normalizedItems {
            let field = it.field.padding(toLength: max(10, it.field.count),
                                         withPad: " ", startingAt: 0)
            let size = it.size.rawValue.padding(toLength: max(6, it.size.rawValue.count),
                                                withPad: " ", startingAt: 0)
            s += "\(field) \(size)\(it.isVertical ? " vertical" : it.half ? " half" : "")\(it.heightPercent == 100 ? "" : " height=\(it.heightPercent)")\(it.bottomAligned ? " position=bottom" : "")\n"
        }
        return s
    }

    // Mirrors dashNormalizeLayout: one vertical tile per page.
    var normalizedItems: [DashItem] {
        var rail = false
        var result: [DashItem] = []
        for var item in items.prefix(Self.maxItems) {
            if item.vertical { item.half = false }
            item.vertical = item.field == "radar"
            if item.vertical {
                if rail { continue }
                item.half = false
                rail = true
            }
            if !item.vertical || ![50, 75, 100].contains(item.heightPercent) { item.heightPercent = 100 }
            if !item.vertical { item.bottomAligned = false }
            result.append(item)
        }
        return result
    }
    var verticalItem: DashItem? { normalizedItems.first { $0.vertical } }

    /// Match the device: fill every grid row touched by the requested height.
    func verticalHeight(rowHeights: [Int], gutter: Int) -> Int {
        guard !rowHeights.isEmpty else { return 0 }
        let total = rowHeights.reduce(0, +) + (rowHeights.count - 1) * gutter
        let percent = verticalItem?.heightPercent ?? 100
        if percent >= 100 { return total }
        let wanted = total * percent / 100
        var bottom = 0
        let heights = verticalItem?.bottomAligned == true ? Array(rowHeights.reversed()) : rowHeights
        for (index, height) in heights.enumerated() {
            let previous = index > 0 ? bottom - gutter : 0
            bottom += height
            if bottom + gutter >= wanted || index == rowHeights.count - 1 {
                if verticalItem?.bottomAligned == true && previous >= 300 && wanted - previous < bottom - wanted { return previous }
                return bottom
            }
            bottom += gutter
        }
        return total
    }

    /// The device's built-in default, for the "reset" action.
    static var deviceDefault: DashLayout {
        DashLayout(items: [
            DashItem(field: "power3s", size: .hero,   half: false),
            DashItem(field: "hr",      size: .medium, half: true),
            DashItem(field: "cadence", size: .medium, half: true),
            DashItem(field: "ridetime", size: .medium, half: true),
            DashItem(field: "distance", size: .medium, half: true),
        ])
    }

    /// Group items into rows the way ui_render.cpp packs them: a `half` item
    /// pairs with the NEXT item only if that one is also `half`, otherwise it
    /// spans. Duplicated here so the preview shows what the panel will actually
    /// do — including the surprise that a lone `half` takes the full width.
    var rows: [[DashItem]] {
        var items = normalizedItems.filter { !$0.vertical }
        if items.isEmpty { items = [DashItem(field: "speed", size: .hero, half: false)] }
        var out: [[DashItem]] = []
        var i = 0
        while i < items.count {
            if items[i].half, i + 1 < items.count, items[i + 1].half {
                out.append([items[i], items[i + 1]])
                i += 2
            } else {
                out.append([items[i]])
                i += 1
            }
        }
        return out
    }
}

// MARK: - Pages

/// The whole config: an ordered carousel of pages the device's Home key steps
/// through. A page is either a field layout or the MUSIC page (phone media
/// controls — its content comes over BLE, so it carries no items). Mirrors
/// DashPages in src/dash_layout.h; the `page` / `page music` separator lines
/// are the wire format, and text with no separators is exactly the old
/// one-page config.
struct DashConfig: Equatable {
    struct Page: Identifiable {
        // Stable identity for SwiftUI. Index-keyed cards made a deletion reuse
        // the wrong views — the neighbour appeared duplicated and the map card
        // vanished until the next full re-render.
        let id = UUID()
        var kind: Kind
        var layout: DashLayout
        /// `.segment` only: switch the panel to it when an effort starts
        /// (`page segment`); false = `page segment manual`.
        var autoShow = true
        enum Kind { case fields, music, map, workout, stopwatch, segment }
        var isMusic: Bool { kind == .music }
        var isMap: Bool { kind == .map }
        var isWorkout: Bool { kind == .workout }
        var isStopwatch: Bool { kind == .stopwatch }
        var isSegment: Bool { kind == .segment }
        static var music: Page { Page(kind: .music, layout: DashLayout(items: [])) }
        static var fields: Page { Page(kind: .fields, layout: DashLayout(items: [])) }
        static var map: Page { Page(kind: .map, layout: DashLayout(items: [])) }
        static var workout: Page { Page(kind: .workout, layout: DashLayout(items: [])) }
        static var stopwatch: Page { Page(kind: .stopwatch, layout: DashLayout(items: [])) }
        static var segment: Page { Page(kind: .segment, layout: DashLayout(items: [])) }
    }

    var pages: [Page]
    /// The map screen's 3-cell data strip (`map <f> <f> <f>` in the config).
    var mapFields: [String] = ["speed", "distance", "ridetime"]

    /// The most configurable (non-map) pages any firmware holds; the map
    /// rides along on top (DASH_MAX_PAGES = 8). Parsing keeps this many.
    static let maxPages = 7
    /// What THIS device holds besides the map: DeviceHello.dash_max_pages on
    /// firmware with the phone link, else 4 — older firmware keeps the first
    /// 5 pages it is sent and could lose the map. Remembered across launches.
    static var devicePages: Int {
        let n = UserDefaults.standard.integer(forKey: linkPagesKey)
        return n > 0 ? min(n, maxPages) : 4
    }
    /// The layout text the device takes: DeviceHello.dash_max_text over the
    /// link; on the legacy characteristic one GATT read tops out at 512 bytes.
    static var maxTextBytes: Int {
        let n = UserDefaults.standard.integer(forKey: linkTextKey)
        return n > 0 ? n : 500
    }
    /// The connected device's limits from DeviceHello; nil, nil for firmware
    /// without the link.
    static func setDeviceLimits(pages: Int?, textBytes: Int?) {
        let d = UserDefaults.standard
        if let pages, pages > 0 { d.set(pages, forKey: linkPagesKey) } else { d.removeObject(forKey: linkPagesKey) }
        if let textBytes, textBytes > 0 { d.set(textBytes, forKey: linkTextKey) } else { d.removeObject(forKey: linkTextKey) }
    }
    private static let linkPagesKey = "dashDeviceMaxPages"
    private static let linkTextKey = "dashDeviceMaxText"

    var contentPages: Int { pages.filter { !$0.isMap }.count }

    static func == (a: DashConfig, b: DashConfig) -> Bool {
        a.configText == b.configText
    }

    init(pages: [Page]) { self.pages = pages }

    /// Parse the device's text: split into per-page chunks on `page` lines,
    /// reusing DashLayout's forgiving field parsing for each chunk.
    init(text: String) {
        var out: [Page] = []
        var chunk = ""
        var kind = Page.Kind.fields
        var autoShow = true
        var sawMap = false
        func commit() {
            let layout = kind == .fields ? DashLayout(text: chunk) : DashLayout(items: [])
            var keep = kind != .fields || !layout.items.isEmpty
            if kind == .map {
                if sawMap { keep = false } else { sawMap = true }
            }
            if keep { out.append(Page(kind: kind, layout: layout, autoShow: autoShow)) }
            chunk = ""
            kind = .fields
            autoShow = true
        }
        var strip = ["speed", "distance", "ridetime"]
        for rawLine in text.split(separator: "\n", omittingEmptySubsequences: false) {
            let line = rawLine.split(separator: "#", maxSplits: 1,
                                     omittingEmptySubsequences: false)[0]
            let tok = line.split(whereSeparator: { $0 == " " || $0 == "\t" || $0 == "\r" })
            if tok.first == "page" {
                commit()
                if tok.count > 1, tok[1] == "music" { kind = .music }
                else if tok.count > 1, tok[1] == "map" { kind = .map }
                else if tok.count > 1, tok[1] == "workout" { kind = .workout }
                else if tok.count > 1, tok[1] == "stopwatch" { kind = .stopwatch }
                else if tok.count > 1, tok[1] == "segment" {
                    kind = .segment
                    autoShow = !(tok.count > 2 && tok[2] == "manual")
                }
            } else if tok.first == "map" {
                for i in 0..<3 where tok.count > i + 1 {
                    if tok[i + 1] != "radar", tok[i + 1] != "sensors", DashField.named(String(tok[i + 1])) != nil {
                        strip[i] = String(tok[i + 1])
                    }
                }
            } else {
                chunk += rawLine + "\n"
            }
        }
        commit()
        // A pre-map-page config: the map belongs at the end, where the old
        // fixed cycle put it.
        if !sawMap { out.append(.map) }
        pages = Array(out.prefix(DashConfig.maxPages + 1))
        if !pages.contains(where: { $0.isMap }) { pages.append(.map) }
        mapFields = strip
    }

    /// Serialize, byte-compatible with dashSerializePages(): the first field
    /// page carries no `page` line, so a one-page config round-trips to the
    /// pre-pages format.
    var configText: String {
        // Byte-identical with dash_layout.cpp's kHeader — `==` between the
        // app's config and the device's echo is a string comparison.
        var s = "# OpenTrailPaper dashboard layout\n"
        s += "# <field> <small|medium|large|hero> [half|vertical] [height=50|75|100]; 'page' or 'page music' starts a new page\n"
        s += "map \(mapFields[0]) \(mapFields[1]) \(mapFields[2])\n"
        for (i, page) in pages.enumerated() {
            if page.isMusic {
                s += "page music\n"
            } else if page.isMap {
                s += "page map\n"
            } else if page.isWorkout {
                s += "page workout\n"
            } else if page.isStopwatch {
                // Firmware before v1.23 drops this line (an unknown page kind
                // parses as an empty page), so the device echoes the layout
                // back without it and the editor follows.
                s += "page stopwatch\n"
            } else if page.isSegment {
                // Same story on firmware before segments.
                s += page.autoShow ? "page segment\n" : "page segment manual\n"
            } else if i > 0 {
                s += "page\n"
            }
            if page.kind == .fields {
                for it in page.layout.normalizedItems {
                    let field = it.field.padding(toLength: max(10, it.field.count),
                                                 withPad: " ", startingAt: 0)
                    let size = it.size.rawValue.padding(toLength: max(6, it.size.rawValue.count),
                                                        withPad: " ", startingAt: 0)
                    s += "\(field) \(size)\(it.isVertical ? " vertical" : it.half ? " half" : "")\(it.heightPercent == 100 ? "" : " height=\(it.heightPercent)")\(it.bottomAligned ? " position=bottom" : "")\n"
                }
            }
        }
        return s
    }

    /// The first data page — what thumbnails show.
    var firstFields: DashLayout? {
        pages.first(where: { $0.kind == .fields })?.layout
    }

    var hasMusicPage: Bool { pages.contains { $0.isMusic } }
    var hasWorkoutPage: Bool { pages.contains { $0.isWorkout } }
    var hasStopwatchPage: Bool { pages.contains { $0.isStopwatch } }
    var hasSegmentPage: Bool { pages.contains { $0.isSegment } }

    static var deviceDefault: DashConfig {
        DashConfig(pages: [Page(kind: .fields, layout: .deviceDefault), .map])
    }
}
