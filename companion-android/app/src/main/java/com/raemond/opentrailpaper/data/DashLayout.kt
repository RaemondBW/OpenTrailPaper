package com.raemond.opentrailpaper.data

// Kotlin side of the device's dashboard layout (src/dash_layout.h).
//
// The wire format IS the config file's text — the same bytes that sit at
// /config/dashboard.cfg on the card. Keeping one representation means there is
// no third encoding to keep in step: what the rider edits here is literally what
// lands in the file, and what a hand-edited file says is exactly what this
// editor shows.
//
// The field ids and size names below MUST match dash_layout.cpp's tables (and
// companion-ios/Sources/DashLayout.swift). They are the contract; the labels are
// cosmetic.

data class DashField(
    val id: String,      // "power3s" — the config token
    val label: String,   // "Power (3s)" — what the rider picks from
    val detail: String,  // where the number comes from
) {
    companion object {
        // Ordered as they appear in the picker. Every one maps to something the
        // device already measures — a paired sensor, the recorder, the GPS, or
        // the elevation grid baked into the map tiles.
        val all = listOf(
            DashField("speed", "Speed", "GPS"),
            DashField("avgspeed", "Avg speed", "Distance / moving time"),
            DashField("power3s", "Power (3s)", "Power meter, 3s average"),
            DashField("power", "Power", "Power meter, instant"),
            DashField("hr", "Heart rate", "Heart-rate strap"),
            DashField("cadence", "Cadence", "Cadence sensor or power meter"),
            DashField("distance", "Distance", "This ride"),
            DashField("ridetime", "Ride time", "Elapsed"),
            DashField("movingtime", "Moving time", "Elapsed minus stops"),
            DashField("climb", "Climb", "From the map elevation grid"),
            DashField("grade", "Grade", "From the map elevation grid"),
            DashField("altitude", "Altitude", "From the map elevation grid"),
            DashField("battery", "Battery", "Fuel gauge"),
            DashField("sats", "Satellites", "GPS"),
            DashField("clock", "Clock", "Time of day"),
            DashField("routeleft", "Route left", "Distance to the end of the route"),
            DashField("sensors", "Sensors", "Battery levels of connected sensors"),
            DashField("radar", "Radar", "Varia rear traffic · vertical tile"),
        )

        fun named(id: String): DashField? = all.firstOrNull { it.id == id }
    }
}

enum class DashSize(val token: String, val label: String, val weight: Int) {
    // `weight` is the height share, matching kWeight in ui_render.cpp — the
    // preview is only honest if it divides the panel the same way the device
    // does.
    SMALL("small", "Small", 2),
    MEDIUM("medium", "Medium", 3),
    LARGE("large", "Large", 4),
    HERO("hero", "Hero", 8);

    companion object {
        fun fromToken(t: String): DashSize? = entries.firstOrNull { it.token == t }
    }
}

data class DashItem(
    val field: String,
    val size: DashSize,
    val half: Boolean,
    val vertical: Boolean = false,
    /** Stable across edits, so a reorder animates rather than rebuilding rows. */
    val key: Long = nextKey++,
    val heightPercent: Int = 100,
    val bottomAligned: Boolean = false,
) {
    // `this.` is load-bearing: inside a property accessor the bare name `field`
    // is Kotlin's backing-field keyword, not this class's `field` property, and
    // reading it there would demand a backing field that doesn't exist.
    val isVertical: Boolean get() = this.field == "radar"
    val fieldLabel: String get() = DashField.named(this.field)?.label ?: this.field

    /**
     * The caption the DEVICE draws above this field — kFields in
     * dash_layout.cpp. Uppercasing the picker label matches every entry except
     * the 3 s power average, whose panel caption uses a middot, and the layout
     * preview has to show what the panel will show.
     */
    val panelLabel: String
        get() = if (this.field == "power3s") "POWER · 3S" else fieldLabel.uppercase()

    companion object {
        private var nextKey = 1L
    }
}

data class DashLayout(val items: List<DashItem>) {
    val normalizedItems: List<DashItem>
        get() {
            var rail = false
            return items.take(MAX_ITEMS).mapNotNull { item ->
                if (item.field != "radar") {
                    item.copy(vertical = false, half = item.half && !item.vertical, heightPercent = 100, bottomAligned = false)
                } else if (rail) null
                else {
                    rail = true
                    item.copy(vertical = true, half = false,
                        heightPercent = if (item.heightPercent in listOf(50, 75, 100)) item.heightPercent else 100)
                }
            }
        }
    val verticalItem: DashItem? get() = normalizedItems.firstOrNull { it.vertical }

    /** Match the device: fill every grid row touched by the requested height. */
    fun verticalHeight(rowHeights: List<Int>, gutter: Int): Int {
        if (rowHeights.isEmpty()) return 0
        val total = rowHeights.sum() + (rowHeights.size - 1) * gutter
        val percent = verticalItem?.heightPercent ?: 100
        if (percent >= 100) return total
        val wanted = total * percent / 100
        var bottom = 0
        val heights = if (verticalItem?.bottomAligned == true) rowHeights.reversed() else rowHeights
        for ((index, height) in heights.withIndex()) {
            val previous = if (index > 0) bottom - gutter else 0
            bottom += height
            if (bottom + gutter >= wanted || index == rowHeights.lastIndex) {
                if (verticalItem?.bottomAligned == true && previous >= 300 && wanted - previous < bottom - wanted) return previous
                return bottom
            }
            bottom += gutter
        }
        return total
    }


    /**
     * Serialize back to the config file's text, byte-compatible with
     * dashSerialize() so a round trip through the device changes nothing.
     */
    val configText: String
        get() = buildString {
            append("# OpenTrailPaper dashboard layout\n")
            append("# <field> <small|medium|large|hero> [half|vertical] [height=50|75|100]\n")
            append("# 'half' shares the row with the next 'half' field.\n")
            for (it in normalizedItems) {
                append(it.field.padEnd(10))
                append(' ')
                append(it.size.token.padEnd(6))
                if (it.isVertical) append(" vertical") else if (it.half) append(" half")
                if (it.heightPercent != 100) append(" height=${it.heightPercent}")
                if (it.bottomAligned) append(" position=bottom")
                append('\n')
            }
        }

    /**
     * Group items into rows the way ui_render.cpp packs them: a `half` item
     * pairs with the NEXT item only if that one is also `half`, otherwise it
     * spans. Duplicated here so the preview shows what the panel will actually
     * do — including the surprise that a lone `half` takes the full width.
     */
    val rows: List<List<DashItem>>
        get() {
            val items = normalizedItems.filter { !it.vertical }.ifEmpty { listOf(DashItem("speed", DashSize.HERO, false)) }
            val out = mutableListOf<List<DashItem>>()
            var i = 0
            while (i < items.size) {
                if (items[i].half && i + 1 < items.size && items[i + 1].half) {
                    out.add(listOf(items[i], items[i + 1]))
                    i += 2
                } else {
                    out.add(listOf(items[i]))
                    i += 1
                }
            }
            return out
        }

    /** Two layouts are the same when the bytes the device would store are. */
    override fun equals(other: Any?): Boolean =
        other is DashLayout && configText == other.configText

    override fun hashCode(): Int = configText.hashCode()

    companion object {
        /**
         * At most 12, matching DASH_MAX_ITEMS — the device silently stops parsing
         * past that, so the editor must not let a rider build a layout whose tail
         * would vanish without explanation.
         */
        const val MAX_ITEMS = 12

        /**
         * Parse the device's config text. Deliberately as forgiving as the
         * firmware's dashParse: unknown tokens are skipped, not fatal, so a
         * hand-edited file with one typo still opens in the editor.
         */
        fun parse(text: String): DashLayout {
            val out = mutableListOf<DashItem>()
            for (rawLine in text.split("\n")) {
                val line = rawLine.substringBefore('#')
                val tok = line.split(' ', '\t', '\r').filter { it.isNotEmpty() }
                val first = tok.firstOrNull() ?: continue
                if (DashField.named(first) == null) continue
                val size = tok.getOrNull(1)?.let { DashSize.fromToken(it) } ?: DashSize.MEDIUM
                val half = tok.drop(1).any { it == "half" }
                out.add(DashItem(first, size, half, vertical = tok.drop(1).contains("vertical"),
                    heightPercent = tok.drop(1).mapNotNull { mapOf("height=50" to 50, "height=75" to 75, "height=100" to 100)[it] }.lastOrNull() ?: 100,
                    bottomAligned = tok.drop(1).lastOrNull { it == "position=top" || it == "position=bottom" } == "position=bottom"))
                if (out.size >= MAX_ITEMS) break
            }
            return DashLayout(DashLayout(out).normalizedItems)
        }

        /** The device's built-in default, for the "reset" action. */
        val deviceDefault: DashLayout
            get() = DashLayout(
                listOf(
                    DashItem("power3s", DashSize.HERO, false),
                    DashItem("hr", DashSize.MEDIUM, true),
                    DashItem("cadence", DashSize.MEDIUM, true),
                    DashItem("ridetime", DashSize.MEDIUM, true),
                    DashItem("distance", DashSize.MEDIUM, true),
                ),
            )

        /**
         * The layout the tutorial's device arrives with — power up top with its
         * zone bar, then the four numbers the product shots show. It is the
         * device's own default with speed in place of cadence, because speed is
         * the field a newcomer looks for first and the one whose movement is
         * obvious without knowing what a good number is.
         */
        val tutorial: DashLayout
            get() = DashLayout(
                listOf(
                    DashItem("power3s", DashSize.HERO, false),
                    DashItem("hr", DashSize.MEDIUM, true),
                    DashItem("speed", DashSize.MEDIUM, true),
                    DashItem("ridetime", DashSize.MEDIUM, true),
                    DashItem("distance", DashSize.MEDIUM, true),
                ),
            )
    }
}

// MARK: - Pages

/**
 * The whole config: an ordered carousel of pages the device's Home key steps
 * through. A page is either a field layout, the MUSIC page (phone media
 * controls — its content comes over BLE, so it carries no items), or the map.
 * Mirrors DashPages in src/dash_layout.h and DashConfig in
 * companion-ios/Sources/DashLayout.swift; the `page` / `page music` separator
 * lines are the wire format, and text with no separators is exactly the old
 * one-page config.
 */
data class DashConfig(
    val pages: List<Page>,
    /** The map screen's 3-cell data strip (`map <f> <f> <f>` in the config). */
    val mapFields: List<String> = listOf("speed", "distance", "ridetime"),
) {
    enum class PageKind { FIELDS, MUSIC, MAP, WORKOUT, STOPWATCH, SEGMENT }

    data class Page(
        val kind: PageKind,
        val layout: DashLayout,
        /**
         * Stable identity across edits, so a carousel reorder animates the
         * SAME card rather than rebuilding neighbours — index-keyed cards made
         * a deletion reuse the wrong views on iOS, and Compose keys have the
         * identical failure mode.
         */
        val key: Long = nextKey++,
        /**
         * SEGMENT only: switch the panel to it when an effort starts
         * (`page segment`); false = `page segment manual`.
         */
        val autoShow: Boolean = true,
    ) {
        val isMusic: Boolean get() = kind == PageKind.MUSIC
        val isMap: Boolean get() = kind == PageKind.MAP
        val isWorkout: Boolean get() = kind == PageKind.WORKOUT
        val isStopwatch: Boolean get() = kind == PageKind.STOPWATCH
        val isSegment: Boolean get() = kind == PageKind.SEGMENT

        companion object {
            private var nextKey = 1L
            fun fields(layout: DashLayout = DashLayout(emptyList())) =
                Page(PageKind.FIELDS, layout)
            fun music() = Page(PageKind.MUSIC, DashLayout(emptyList()))
            fun map() = Page(PageKind.MAP, DashLayout(emptyList()))
            fun workout() = Page(PageKind.WORKOUT, DashLayout(emptyList()))
            fun stopwatch() = Page(PageKind.STOPWATCH, DashLayout(emptyList()))
            fun segment() = Page(PageKind.SEGMENT, DashLayout(emptyList()))
        }
    }

    /** Configurable (non-map) pages. How many the device accepts is
     * BleManager.dashMaxPages; the map page rides along on top. */
    val contentPages: Int get() = pages.count { !it.isMap }

    /** The first data page — what thumbnails show. */
    val firstFields: DashLayout? get() = pages.firstOrNull { it.kind == PageKind.FIELDS }?.layout

    val hasMusicPage: Boolean get() = pages.any { it.isMusic }
    val hasWorkoutPage: Boolean get() = pages.any { it.isWorkout }
    val hasStopwatchPage: Boolean get() = pages.any { it.isStopwatch }
    val hasSegmentPage: Boolean get() = pages.any { it.isSegment }

    /**
     * Serialize, byte-compatible with dashSerializePages(): the first field
     * page carries no `page` line, so a one-page config round-trips to the
     * pre-pages format. The header lines are byte-identical with
     * dash_layout.cpp's kHeader — `==` between the app's config and the
     * device's echo is a string comparison.
     */
    val configText: String
        get() = buildString {
            append("# OpenTrailPaper dashboard layout\n")
            append("# <field> <small|medium|large|hero> [half|vertical] [height=50|75|100]; 'page' or 'page music' starts a new page\n")
            append("map ${mapFields[0]} ${mapFields[1]} ${mapFields[2]}\n")
            pages.forEachIndexed { i, page ->
                when {
                    page.isMusic -> append("page music\n")
                    page.isMap -> append("page map\n")
                    page.isWorkout -> append("page workout\n")
                    // Firmware before v1.23 drops this line (an unknown page
                    // kind parses as an empty page), so the device echoes the
                    // layout back without it and the editor follows.
                    page.isStopwatch -> append("page stopwatch\n")
                    // Same story on firmware before segments.
                    page.isSegment -> append(if (page.autoShow) "page segment\n" else "page segment manual\n")
                    i > 0 -> append("page\n")
                }
                if (page.kind == PageKind.FIELDS) {
                    for (it in page.layout.normalizedItems) {
                        append(it.field.padEnd(10))
                        append(' ')
                        append(it.size.token.padEnd(6))
                        if (it.isVertical) append(" vertical") else if (it.half) append(" half")
                        if (it.heightPercent != 100) append(" height=${it.heightPercent}")
                        if (it.bottomAligned) append(" position=bottom")
                        append('\n')
                    }
                }
            }
        }

    /** Two configs are the same when the bytes the device would store are. */
    override fun equals(other: Any?): Boolean =
        other is DashConfig && configText == other.configText

    override fun hashCode(): Int = configText.hashCode()

    companion object {
        /** Content pages legacy firmware is offered (it says nothing about its limit). */
        const val MAX_PAGES = 4

        /** The most content pages a config is read with: the device's own
         *  DASH_MAX_PAGES (8) less the map. Link firmware states its limit in
         *  DeviceHello.dash_max_pages; a config the device sends is never cut
         *  below what it holds. */
        const val PARSE_MAX_PAGES = 7

        /**
         * Parse the device's text: split into per-page chunks on `page` lines,
         * reusing DashLayout's forgiving field parsing for each chunk.
         */
        fun parse(text: String): DashConfig {
            val out = mutableListOf<Page>()
            var chunk = StringBuilder()
            var kind = PageKind.FIELDS
            var autoShow = true
            var sawMap = false
            val strip = mutableListOf("speed", "distance", "ridetime")

            fun commit() {
                val layout = if (kind == PageKind.FIELDS) DashLayout.parse(chunk.toString())
                             else DashLayout(emptyList())
                var keep = kind != PageKind.FIELDS || layout.items.isNotEmpty()
                if (kind == PageKind.MAP) {
                    if (sawMap) keep = false else sawMap = true
                }
                if (keep) out.add(Page(kind, layout, autoShow = autoShow))
                chunk = StringBuilder()
                kind = PageKind.FIELDS
                autoShow = true
            }

            for (rawLine in text.split("\n")) {
                val line = rawLine.substringBefore('#')
                val tok = line.split(' ', '\t', '\r').filter { it.isNotEmpty() }
                when {
                    tok.firstOrNull() == "page" -> {
                        commit()
                        when (tok.getOrNull(1)) {
                            "music" -> kind = PageKind.MUSIC
                            "map" -> kind = PageKind.MAP
                            "workout" -> kind = PageKind.WORKOUT
                            "stopwatch" -> kind = PageKind.STOPWATCH
                            "segment" -> {
                                kind = PageKind.SEGMENT
                                autoShow = tok.getOrNull(2) != "manual"
                            }
                        }
                    }
                    tok.firstOrNull() == "map" -> {
                        for (i in 0 until 3) {
                            val f = tok.getOrNull(i + 1) ?: continue
                            if (f != "radar" && f != "sensors" && DashField.named(f) != null) strip[i] = f
                        }
                    }
                    else -> chunk.append(rawLine).append('\n')
                }
            }
            commit()
            // A pre-map-page config: the map belongs at the end, where the old
            // fixed cycle put it.
            if (!sawMap) out.add(Page.map())
            // Up to PARSE_MAX_PAGES content pages, plus the map wherever it sits.
            var content = 0
            var pages = out.filter { it.isMap || ++content <= PARSE_MAX_PAGES }
            if (pages.none { it.isMap }) pages = pages + Page.map()
            return DashConfig(pages, strip)
        }

        val deviceDefault: DashConfig
            get() = DashConfig(listOf(Page.fields(DashLayout.deviceDefault), Page.map()))
    }
}
