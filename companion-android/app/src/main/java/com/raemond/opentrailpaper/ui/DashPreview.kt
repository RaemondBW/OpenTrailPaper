package com.raemond.opentrailpaper.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material3.LocalTextStyle
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.PointMode
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.raemond.opentrailpaper.data.DashItem
import com.raemond.opentrailpaper.data.DashLayout
import com.raemond.opentrailpaper.data.DashSize
import com.raemond.opentrailpaper.data.RideSim
import com.raemond.opentrailpaper.data.Units
import kotlin.math.roundToInt

// A scaled likeness of the panel, drawn to the SAME rules ui_render.cpp uses.
//
// The rider is choosing a layout against this picture, so anywhere it differs
// from the panel it is actively misleading. It kept drifting on iOS because it
// was an impression of the device rather than a port of it — a value size guessed
// per cell from a character count, no hero treatment at all, no zone bar.
//
// So it runs the firmware's actual algorithm, in DEVICE PIXELS, and scales the
// result once at the end:
//   - the same type ladders, with the real font metrics baked in below;
//   - one value face per (size class, cell width), the smallest any cell of that
//     class needs, which is what stops two same-sized cells disagreeing;
//   - one caption face for the whole screen;
//   - the hero on its own ladder, caption centred, with the FTP zone bar.

/**
 * One face from the firmware's ladders. Sizes are device pixels: [cap] is the
 * digit height ui_render measures against, and the advances are what its
 * textWidth() returns. Printed straight out of the host build's font tables —
 * guessing these is how the preview drifted last time.
 */
internal class Face(val cap: Float, val w8: Float, val w1: Float, val wDot: Float, val wColon: Float) {
    fun width(s: String): Float = s.sumOf {
        when (it) {
            '.' -> wDot.toDouble()
            ':' -> wColon.toDouble()
            '1' -> w1.toDouble()
            else -> w8.toDouble()
        }
    }.toFloat()
}

/** kValueLadder, strictly descending — the firmware relies on that order and so
 *  does the "smallest face any cell needs" pass below. */
private val VALUE_LADDER = listOf(
    Face(158f, 103f, 73f, 35f, 39f),   // Impact_XL
    Face(120f, 78f, 56f, 27f, 30f),    // Impact_C
    Face(95f, 61f, 44f, 21f, 23f),     // Impact_H
    Face(81f, 53f, 38f, 18f, 20f),     // Impact_B
    Face(69f, 45f, 32f, 16f, 17f),     // Impact_M
    Face(58f, 38f, 27f, 13f, 14f),     // Impact_A
    Face(46f, 30f, 21f, 10f, 11f),     // Impact_V
    Face(30f, 20f, 14f, 7f, 8f),       // Impact_T
    Face(15f, 12f, 12f, 6f, 7f),       // Arial_B
)

/** The hero steps through its own ladder: XL, H, M, V. */
private val HERO_LADDER =
    listOf(VALUE_LADDER[0], VALUE_LADDER[2], VALUE_LADDER[4], VALUE_LADDER[6])

/** kLabelLadder. [perChar] is the tracked caption's average advance, taken from
 *  the width of "HEART RATE" in each face. */
internal class LabelFace(val cap: Float, val ascender: Float, val perChar: Float)

private val LABEL_LADDER = listOf(
    LabelFace(28f, 38f, 30.1f),   // ArialBold_20
    LabelFace(15f, 19f, 16.6f),   // Arial_B
    LabelFace(11f, 14f, 12.4f),   // Arial_L
)

/** Arial_B, the face the unit caption is set in. */
private val UNIT_FACE = LabelFace(15f, 19f, 13.5f)

// Device geometry (ui_render.h). Everything is computed in these units. Shared
// with the page editor, which lays its drop targets over the same grid.
internal const val PANEL_W = 540f
internal const val PANEL_H = 960f
internal const val MARGIN = 24f
internal const val GUTTER = 12f
internal const val PAD = 16f
internal const val STATUS_H = 64f
internal const val STEP = 12f
internal const val HALF_STEP = 6f
private const val RULE = 2f
internal const val CONTENT_W = PANEL_W - 2 * MARGIN
private const val BODY_H = PANEL_H - STATUS_H

/** Barlow's cap height is 0.72 em, so this converts a device cap height into the
 *  point size that draws the same-sized capital. */
private const val CAP_RATIO = 0.72f

/** The panel's own paper, a shade lighter than the app's. */
val PanelPaper = Color(0xFFF7F5EF)

/** Width : height of the area [DashPreview] draws — the panel minus its status
 *  bar. Callers apply it so the preview is always the shape of the real screen. */
const val DASH_PANEL_ASPECT = PANEL_W / BODY_H

/**
 * What a live panel shows in place of the samples: the Ride tab's copy of the
 * device fills its cells from the link. Sizing still runs off the samples and
 * worst-case hints, exactly like [DashPreview]'s `live`.
 */
interface DashFeed {
    /** The value as the panel prints it ("--" when the link doesn't carry it). */
    fun text(field: String): String
    /** The unit caption, or null for none. */
    fun unit(field: String): String?
    /** Power zone 1-7 to fill the bar to; 0 = no reading. */
    fun zone(field: String): Int
    /** Radar targets, metres behind, nearest first. */
    fun radar(): List<Int>
    fun sensorBatteries(): List<Int> = emptyList()
    fun lowBattery(field: String): Int? = null
    /** Is there a source for this field right now (the device's dashFieldAvailable)? */
    fun available(field: String): Boolean = true
    /** Fields without a source are left off the page (the device's "Show
     *  offline" off) rather than greyed. */
    val hidesUnavailable: Boolean get() = false
    /** Greyed out as the device greys a cell: its sensor is gone, or no value. */
    fun greyed(field: String): Boolean = false
}

internal class Placed(
    val x: Float,
    val y: Float,
    val w: Float,
    val h: Float,
    val item: DashItem,
    val hero: Boolean,
    internal var value: Face,
    internal var label: LabelFace,
) {
    val isRadar: Boolean get() = item.field == "radar"
}

/** One grid row as the packer built it: where it sits, how wide its cells are
 *  (narrower beside the radar rail) and which items it holds, by key. The editor
 *  reads these to decide what a dragged cell is being dropped onto. */
internal class RowBox(val y: Float, val h: Float, val mainW: Float, val keys: List<Long>, val weight: Int)

/** Everything [place] decided, for anyone who needs more than the cells. */
internal class Placement(
    val cells: List<Placed>,
    val rows: List<RowBox>,
    val totalWeight: Int,
    val railY: Float,
    val railH: Float,
) {
    /** A half-width item alone on its row spans it; the editor flags that. */
    fun isUnpaired(p: Placed): Boolean =
        !p.isRadar && p.item.half && rows.any { it.keys.size == 1 && it.keys[0] == p.item.key }
}

/**
 * @param live a ride to read the numbers off, for the tutorial's head unit. The
 * editor leaves it null and keeps the fixed samples: someone choosing a layout is
 * comparing box sizes, and numbers changing under them is noise.
 *
 * Only the DRAWN text comes from [live]. Type sizing still runs off the samples
 * and the worst-case hints below, so a live panel picks exactly the faces the
 * editor showed and no value can resize its own cell mid-ride — which is the
 * device's behaviour, and the whole reason this sizes in two passes.
 */
@Composable
fun DashPreview(
    layout: DashLayout,
    modifier: Modifier = Modifier,
    live: RideSim? = null,
    useMiles: Boolean = false,
    feed: DashFeed? = null,
) {
    BoxWithConstraints(
        modifier
            .background(PanelPaper)
            .clipToBounds(),
    ) {
        val k = maxWidth.value / PANEL_W
        val density = LocalDensity.current
        // Panel geometry is absolute: a phone-wide font scale would resize the
        // numbers without resizing their cells, which is precisely the mismatch
        // this preview exists to rule out.
        CompositionLocalProvider(
            LocalDensity provides Density(density.density, fontScale = 1f),
            LocalTextStyle provides LocalTextStyle.current.copy(color = Color.Black),
        ) {
            // With "Show offline" off the device drops a field whose sensor is
            // gone before packing, and its row partner widens (ui_render.cpp).
            val shown = if (feed?.hidesUnavailable == true) {
                DashLayout(layout.items.filter { it.vertical || feed.available(it.field) })
            } else {
                layout
            }
            for (p in place(shown).cells) {
                Box(
                    Modifier
                        .offset(x = (p.x * k).dp, y = ((p.y - STATUS_H) * k).dp)
                        .size(width = (p.w * k).dp, height = (p.h * k).dp),
                ) {
                    Cell(p, k, live, useMiles, feed)
                }
            }
        }
    }
}

/**
 * One cell as the device draws it, filling its parent. Shared with the page
 * editor, which puts its own chrome (selection, badge, drop targets) on top and
 * changes nothing inside — that is the point of editing on the panel.
 */
@Composable
internal fun Cell(p: Placed, k: Float, live: RideSim?, useMiles: Boolean, feed: DashFeed? = null) {
    val greyed = p.item.field != "radar" && p.item.field != "sensors" && feed?.greyed(p.item.field) == true
    Box(
        Modifier
            .fillMaxSize()
            .then(if (greyed) Modifier.drawWithCache {
                // The panel's 25% dot tone: a 2 px dot on a 4 px pitch.
                val pitch = 4 * k * density
                val inset = RULE * k * density
                val area: androidx.compose.ui.geometry.Size = this.size
                val dots = buildList {
                    var y = inset + pitch / 4
                    while (y < area.height - inset) {
                        var x = inset + pitch / 4
                        while (x < area.width - inset) { add(Offset(x, y)); x += pitch }
                        y += pitch
                    }
                }
                onDrawBehind {
                    drawPoints(dots, PointMode.Points, Color.Black, strokeWidth = pitch / 2)
                }
            } else Modifier)
            .border((RULE * k).dp, Color.Black),
    ) {
        if (p.item.field == "radar") {
            RadarSample(k, p.h, useMiles, feed?.radar() ?: listOf(52, 118))
        } else if (p.item.field == "sensors") {
            SensorTile(p, k, feed)
        } else if (p.hero) {
            Column(
                Modifier
                    .fillMaxSize()
                    .padding(horizontal = (PAD * k).dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Caption(p, k, Modifier.padding(top = (PAD * k).dp).fillMaxWidth(), centre = true)
                Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) {
                    Value(p, k, live, feed)
                }
                if (isPower(p.item.field)) {
                    ZoneBar(k, p.w - 2 * PAD, filled = feed?.zone(p.item.field) ?: zone(p.item.field, live))
                    Spacer(Modifier.height((PAD * k).dp))
                }
            }
        } else {
            Caption(p, k, Modifier.padding(start = (PAD * k).dp, top = (PAD * k).dp))
            Box(
                Modifier
                    .fillMaxSize()
                    .padding(top = ((PAD + p.label.ascender) * k).dp),
                contentAlignment = Alignment.Center,
            ) {
                Value(p, k, live, feed)
            }
        }
        if (p.item.field != "sensors") feed?.lowBattery(p.item.field)?.let {
            val top = if (p.isRadar || (!p.hero && p.w < 210)) 4 else 19
            BatteryWarning(it, k, Modifier.align(Alignment.TopEnd).offset((-12 * k).dp, (top * k).dp))
        }
    }
}

@Composable
private fun BatteryWarning(pct: Int, k: Float, modifier: Modifier) {
    val critical = pct <= 5
    Canvas(modifier.size((32 * k).dp, (17 * k).dp),
        contentDescription = if (critical) "Critical sensor battery" else "Low sensor battery") {
        val scale = size.width / 32
        fun box(x: Int, y: Int, w: Int, h: Int, color: Color) {
            drawRect(color, Offset(x * scale, y * scale), androidx.compose.ui.geometry.Size(w * scale, h * scale))
        }
        box(0, 0, 28, 17, Color.Black)
        box(28, 5, 4, 7, Color.Black)
        if (!critical) {
            box(2, 2, 24, 13, Color.White)
            box(4, 4, 5, 9, Color.Black)
        }
        val ex = if (critical) 12 else 16
        val ink = if (critical) Color.White else Color.Black
        box(ex, 3, 4, 7, ink)
        box(ex, 11, 4, 3, ink)
    }
}

@Composable
private fun SensorTile(p: Placed, k: Float, feed: DashFeed?) {
    // Only the layout editor uses samples. With an older device the live
    // panel has no percentages to show.
    val levels = feed?.sensorBatteries() ?: listOf(87, 64)
    val slots = listOf("HR", "PWR", "CAD", "RDR", "SPD").zip(levels).filter { it.second != 254 }
    val cols = minOf(slots.size, ((p.w - 12) / 90).toInt()).coerceAtLeast(1)
    val rows = maxOf(1, (slots.size + cols - 1) / cols)
    val header = if (p.h >= rows * 25 + 50) 36f else 0f
    val h = (p.h - header - 12) / rows
    val w = (p.w - 12) / cols
    val summary = h < 25
    val visible = if (summary) slots.sortedBy { it.second }.take(1) else slots
    Column(
        Modifier.fillMaxSize().clipToBounds().padding(vertical = (6 * k).dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        if (header > 0) {
            Box(Modifier.fillMaxWidth().height((header * k).dp).padding(start = (16 * k).dp),
                contentAlignment = Alignment.CenterStart) {
                Text("SENSORS", style = barlow(((if (p.w >= 210 && p.h >= 130) 20 else 15) * k).sp,
                    FontWeight.SemiBold).copy(letterSpacing = (2 * k).sp))
                feed?.lowBattery("sensors")?.let {
                    BatteryWarning(it, k, Modifier.align(Alignment.CenterEnd).offset((-12 * k).dp))
                }
            }
        }
        if (visible.isEmpty()) {
            Box(Modifier.weight(1f), contentAlignment = Alignment.Center) {
                Text("NO SENSORS", style = barlow((14 * k).sp, FontWeight.Bold))
            }
        }
        visible.chunked(cols).forEach { row ->
            Row {
                row.forEach { (name, pct) ->
                    val value = if (pct > 100) "--" else "$pct%" + if (pct <= 5) "!" else ""
                    val fg = if (pct <= 20) Color.White else Color.Black
                    Column(
                        Modifier.size((w * k).dp, ((if (summary) p.h - 12 else h).coerceAtLeast(1f) * k).dp)
                            .padding(horizontal = (3 * k).dp, vertical = (2 * k).dp)
                            .background(if (h < 70 && pct <= 20) Color.Black else Color.Transparent),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.Center,
                    ) {
                        if (h >= 70) {
                            Text(name, style = barlow((14 * k).sp, FontWeight.Bold), color = fg,
                                modifier = Modifier.background(if (pct <= 20) Color.Black else Color.Transparent)
                                    .padding(horizontal = (5 * k).dp))
                            Text(value, style = condensed((minOf(h - 30, w * .53f) * k).sp, FontWeight.Bold),
                                maxLines = 1, color = Color.Black)
                        } else {
                            val extra = if (summary && slots.size > 1) " +${slots.size - 1}" else ""
                            Text("$name $value$extra", maxLines = 1, color = fg,
                                style = barlow(((if (w >= 134 && h >= 32) 20 else 14) * k).sp, FontWeight.Bold))
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun Caption(p: Placed, k: Float, modifier: Modifier = Modifier, centre: Boolean = false) {
    Text(
        p.item.panelLabel,
        modifier = modifier,
        style = barlow((p.label.cap / CAP_RATIO * k).sp, FontWeight.SemiBold)
            .copy(letterSpacing = (p.label.cap * 0.18f * k).sp),
        maxLines = 1,
        textAlign = if (centre) TextAlign.Center else TextAlign.Start,
    )
}

/**
 * Value and unit are ONE object, centred as a pair — centring the number alone
 * pushes it off-axis by half the unit's width.
 */
@Composable
private fun Value(p: Placed, k: Float, live: RideSim?, feed: DashFeed? = null) {
    Row(
        verticalAlignment = Alignment.Bottom,
        horizontalArrangement = Arrangement.spacedBy((5 * k).dp),
    ) {
        Text(
            feed?.text(p.item.field) ?: live?.text(p.item.field) ?: sample(p.item.field),
            style = condensed((p.value.cap / CAP_RATIO * k).sp, FontWeight.Bold),
            maxLines = 1,
        )
        (if (feed != null) feed.unit(p.item.field) else unitFor(p.item.field))?.let {
            Text(
                it,
                style = barlow((UNIT_FACE.cap / CAP_RATIO * k).sp, FontWeight.SemiBold),
                maxLines = 1,
            )
        }
    }
}

/** Seven FTP zone segments, filled to the current zone. */
@Composable
private fun ZoneBar(k: Float, width: Float, filled: Int) {
    val segW = (width - 6 * HALF_STEP) / 7
    Row(horizontalArrangement = Arrangement.spacedBy((HALF_STEP * k).dp)) {
        for (i in 0 until 7) {
            Box(
                Modifier
                    .size(width = (segW * k).dp, height = (18 * k).dp)
                    .background(if (i < filled) Color.Black else Color.Transparent)
                    .border((1 * k).dp, Color.Black),
            )
        }
    }
}

@Composable
private fun RadarSample(k: Float, height: Float, useMiles: Boolean, distances: List<Int>) {
    val riderBottom = if (height < 600) 120f else 130f
    val laneTop = riderBottom + 34
    val laneHeight = height - 78 - laneTop
    Text("BEHIND · ${distances.size}", fontSize = (17 * k).sp, fontWeight = FontWeight.Bold,
        modifier = Modifier.offset((16 * k).dp, (25 * k).dp))
    Text("▲  YOU", fontSize = (20 * k).sp, fontWeight = FontWeight.Bold,
        modifier = Modifier.offset((20 * k).dp, ((riderBottom - 36) * k).dp))
    Box(Modifier.offset((13 * k).dp, (laneTop * k).dp)
        .size((2 * k).dp, (laneHeight * k).dp).background(Color.Black))
    for ((i, distance) in distances.filter { it in 0..150 }.withIndex()) {
        val y = laneTop + laneHeight * distance / 150
        Box(Modifier.offset((24 * k).dp, ((y - 11) * k).dp)
            .size((44 * k).dp, (22 * k).dp).border((2 * k).dp, Color.Black))
        if (i == 0 || laneHeight * 66 / 150 > 66) {
            Text("${Units.elevation(distance.toDouble(), useMiles).roundToInt()}", fontSize = (30 * k).sp, fontWeight = FontWeight.Bold, textAlign = TextAlign.Center,
                modifier = Modifier.offset((80 * k).dp, ((y - 22) * k).dp).width((72 * k).dp))
            Text(if (useMiles) "ft" else "m", fontSize = (14 * k).sp, textAlign = TextAlign.Center,
                modifier = Modifier.offset((80 * k).dp, ((y + 15) * k).dp).width((72 * k).dp))
        }
    }
    Text(if (useMiles) "492 FT+" else "150 M+", fontSize = (14 * k).sp, fontWeight = FontWeight.Bold,
        modifier = Modifier.offset((42 * k).dp, ((height - 31) * k).dp))
}

// MARK: layout — ui_render.cpp's packer, verbatim in device pixels

internal fun place(layout: DashLayout): Placement {
    val rows = layout.rows
    if (rows.isEmpty()) return Placement(emptyList(), emptyList(), 1, 0f, 0f)
    val weights = rows.map { row -> row.maxOfOrNull { it.size.weight } ?: 1 }
    val total = maxOf(weights.sum(), 1)
    val gutters = (rows.size - 1) * GUTTER
    val availH = (PANEL_H - STATUS_H - MARGIN) - gutters
    var gridY = STATUS_H + MARGIN - STEP
    val rowHeights = rows.indices.map { r ->
        val height = if (r == rows.lastIndex) PANEL_H - MARGIN - gridY
                     else (availH * weights[r] / total).toInt().toFloat()
        gridY += height + GUTTER
        height.toInt()
    }
    val railH = layout.verticalHeight(rowHeights, GUTTER.toInt()).toFloat()
    val railY = if (layout.verticalItem?.bottomAligned == true) PANEL_H - MARGIN - railH else STATUS_H + MARGIN - STEP

    val out = ArrayList<Placed>()
    val boxes = ArrayList<RowBox>()
    var y = STATUS_H + MARGIN - STEP
    for ((r, row) in rows.withIndex()) {
        val rowH = rowHeights[r].toFloat()
        val mainW = if (layout.verticalItem != null && y + rowH > railY && y < railY + railH) 316f else CONTENT_W
        val halfW = ((mainW - GUTTER) / 2).toInt().toFloat()
        boxes.add(RowBox(y, rowH, mainW, row.map { it.key }, weights[r]))
        for ((c, item) in row.withIndex()) {
            val w = if (row.size == 2) halfW else mainW
            val x = if (row.size == 2) {
                if (c == 0) MARGIN else MARGIN + halfW + GUTTER
            } else {
                MARGIN
            }
            // The hero only gets hero treatment when it is alone on a row with
            // the height to carry it, exactly as the device decides.
            val hero = item.size == DashSize.HERO && row.size == 1 && rowH >= 200
            out.add(
                Placed(
                    x, y, w, rowH, item, hero,
                    VALUE_LADDER.last(),
                    LABEL_LADDER.last(),
                ),
            )
        }
        y += rowH + GUTTER
    }
    layout.verticalItem?.let { item ->
        out.add(Placed(352f, railY, 160f, railH, item, false, VALUE_LADDER.last(), LABEL_LADDER.last()))
    }
    return Placement(sized(out), boxes, total, railY, railH)
}

/**
 * Second pass: equalise type across each size class, as the device does. A cell
 * that sizes itself independently makes identical boxes disagree.
 */
private fun sized(out: List<Placed>): List<Placed> {
    val classIdx = HashMap<String, Int>()
    var labelIdx = 0

    for (p in out) {
        if (p.hero || p.item.field == "radar" || p.item.field == "sensors") continue
        val availW = p.w - 2 * PAD
        val unitW = unitFor(p.item.field)?.let { UNIT_FACE.perChar * it.length + 6 } ?: 0f
        val valH = p.h - PAD * 2 - LABEL_LADDER[1].ascender - HALF_STEP
        val idx = valueFaceIndex(VALUE_LADDER, hint(p.item.field), availW, valH, unitW)
        val key = "${p.item.size.token}-${bucket(p.w)}"
        classIdx[key] = maxOf(classIdx[key] ?: 0, idx)

        val li = LABEL_LADDER.indexOfFirst { it.perChar * p.item.panelLabel.length <= availW }
        labelIdx = maxOf(labelIdx, if (li >= 0) li else LABEL_LADDER.size - 1)
    }

    for (p in out) {
        p.label = LABEL_LADDER[labelIdx]
        p.value = if (p.hero) {
            heroFace(p)
        } else {
            VALUE_LADDER[classIdx["${p.item.size.token}-${bucket(p.w)}"] ?: 0]
        }
    }
    return out
}

private fun bucket(w: Float) = if (w > CONTENT_W * 3 / 4) "wide" else "narrow"

private fun valueFaceIndex(
    ladder: List<Face>,
    text: String,
    availW: Float,
    availH: Float,
    unitW: Float,
): Int {
    val i = ladder.indexOfFirst { it.cap <= availH && it.width(text) + unitW <= availW }
    return if (i >= 0) i else ladder.size - 1
}

private fun heroFace(p: Placed): Face {
    val innerW = p.w - 2 * PAD
    val unitW = unitFor(p.item.field)?.let { UNIT_FACE.perChar * it.length + 10 } ?: 0f
    val barH = if (isPower(p.item.field)) 18 + STEP else 0f
    val top = PAD + LABEL_LADDER[1].ascender + HALF_STEP
    val bot = p.h - PAD - barH
    return HERO_LADDER.firstOrNull {
        it.width(sample(p.item.field)) + unitW <= innerW && it.cap <= bot - top
    } ?: HERO_LADDER.last()
}

// MARK: field data

private fun isPower(f: String) = f == "power3s" || f == "power"

private fun unitFor(f: String): String? = when (f) {
    "speed" -> "KM/H"
    "power3s", "power" -> "W"
    "hr" -> "BPM"
    "cadence" -> "RPM"
    "distance", "routeleft" -> "KM"
    "climb", "altitude" -> "M"
    "grade", "battery" -> "%"
    else -> null
}

/**
 * dashSizingHint(): the WIDEST string a field can produce. The device sizes type
 * for the worst case so the number never resizes mid-ride, and the preview has to
 * size for the same string or it shows the wrong face.
 */
private fun hint(f: String): String = when (f) {
    "speed", "grade" -> "88.8"
    "distance", "routeleft" -> "888.8"
    "ridetime", "movingtime" -> "88:88:88"
    "climb", "altitude" -> "8888"
    "sats" -> "88"
    "clock" -> "88:88"
    else -> "888"
}

/** Plausible live values, so the preview reads like a ride in progress. */
private fun sample(field: String): String = when (field) {
    "speed" -> "32.4"
    "power3s", "power" -> "247"
    "hr" -> "156"
    "cadence" -> "88"
    "distance" -> "54.8"
    "ridetime", "movingtime" -> "1:47:12"
    "climb" -> "918"
    "grade" -> "4.2"
    "altitude" -> "112"
    "battery" -> "76"
    "sats" -> "11"
    "clock" -> "14:25"
    "routeleft" -> "12.4"
    else -> "--"
}

/**
 * Which zone the power field is in, against the device's default 250 W FTP —
 * Coggan's boundaries, the ones ui_render.cpp fills the bar by. The fixed sample
 * of 247 W sits at 99% of FTP, which is zone 4, so a static preview looks exactly
 * as it always did.
 */
private fun zone(field: String, live: RideSim?): Int {
    val watts = live?.let { if (field == "power") it.power else it.power3s } ?: 247.0
    val pct = watts / 250 * 100
    return when {
        pct < 55 -> 1
        pct < 75 -> 2
        pct < 90 -> 3
        pct < 105 -> 4
        pct < 120 -> 5
        pct < 150 -> 6
        else -> 7
    }
}
