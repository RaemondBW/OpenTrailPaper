package com.raemond.opentrailpaper.ui

import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.geometry.Offset
import androidx.compose.material.icons.filled.Sync
import androidx.compose.material.icons.filled.Check
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.animation.animateContentSize
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Bluetooth
import androidx.compose.material.icons.filled.CalendarMonth
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.ChevronRight
import androidx.compose.material.icons.filled.Description
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.automirrored.filled.HelpOutline
import androidx.compose.material.icons.filled.LocationOn
import androidx.compose.material.icons.automirrored.filled.OpenInNew
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.RectangleShape
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.raemond.opentrailpaper.ble.BleManager
import com.raemond.opentrailpaper.ble.PermissionState
import com.raemond.opentrailpaper.ble.WheelSize
import com.raemond.opentrailpaper.data.Prefs
import com.raemond.opentrailpaper.data.FirmwareRelease
import com.raemond.opentrailpaper.data.SettingField
import com.raemond.opentrailpaper.data.SyncAccounts
import com.raemond.opentrailpaper.data.CloudRoutes
import com.raemond.opentrailpaper.data.SegmentSync
import kotlinx.coroutines.launch
import java.text.SimpleDateFormat
import java.util.Locale

/** Edit device settings and push them over BLE. */
@Composable
fun SettingsScreen(ble: BleManager, host: HostActions, onShowTutorial: () -> Unit) {
    var showSensors by remember { mutableStateOf(false) }
    var showMaps by remember { mutableStateOf(false) }
    var confirmUpdate by remember { mutableStateOf(false) }
    var confirmForget by remember { mutableStateOf(false) }
    val connected = ble.state == BleManager.ConnState.CONNECTED

    LaunchedEffect(Unit) { FirmwareRelease.check() }

    Column(Modifier.fillMaxSize().background(Palette.paper)) {
        // The sync state lives in the header, one line whose text changes in
        // place, so editing a setting never shoves the page down and back.
        ScreenHeader(
            "Settings",
            subtitle = {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Icon(
                        if (ble.hasPendingSync) Icons.Filled.Sync else Icons.Filled.Check,
                        contentDescription = null, tint = Palette.ink, modifier = Modifier.size(12.dp),
                    )
                    Text(
                        when {
                            ble.hasPendingSync && connected -> "SYNCING WITH DEVICE…"
                            ble.hasPendingSync -> "WILL SYNC WHEN CONNECTED"
                            connected -> "IN SYNC WITH DEVICE"
                            else -> "OFFLINE · CHANGES SYNC ON CONNECT"
                        },
                        style = caps(11.sp, 1.5.sp), color = Palette.ink, maxLines = 1,
                    )
                }
            },
        )
        Column(
            Modifier
                .weight(1f)
                .verticalScroll(rememberScrollState())
                .padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            ble.settingsSyncNote?.let { Text(it, style = barlow(12.sp), color = Palette.muted) }

            PairedDeviceCard(ble, connected) { confirmForget = true }

            // Keep the firmware card visible through the reboot/disconnect of an
            // in-progress (or just-finished) update so its status doesn't vanish.
            if (connected || ble.otaInProgress ||
                ble.otaPhase == BleManager.OtaPhase.FAILED ||
                ble.otaPhase == BleManager.OtaPhase.DONE
            ) {
                FirmwareCard(ble) { confirmUpdate = true }
            }

            if (!connected) ConnectOnlyCard()

            AccountsCard(ble)

            DeviceSection(ble, connected, onSensors = { showSensors = true }, onMaps = { showMaps = true })

            val wheelMm = ble.wheelCircMm
            if (connected && wheelMm != null) WheelSizeCard(ble, wheelMm)

            if (connected) DiagnosticsCard(ble)

            PermissionsCard(ble, host)
            NavCard("How it works", "Replay the intro tutorial", icon = Icons.AutoMirrored.Filled.HelpOutline) {
                onShowTutorial()
            }

            Text(
                when {
                    connected -> "Settings sync automatically with your OpenTrailPaper, both ways."
                    ble.settingsCache.device == null ->
                        "Changes you make here are sent to your OpenTrailPaper when it first connects."
                    else -> "Showing your OpenTrailPaper's settings from the last connection. " +
                        "Changes sync when it reconnects."
                },
                style = barlow(13.sp),
                color = Palette.muted,
                textAlign = TextAlign.Center,
                modifier = Modifier.fillMaxWidth().padding(top = 4.dp),
            )
            Spacer(Modifier.size(8.dp))
        }
    }

    if (showSensors) SensorsSheet(ble) { showSensors = false }
    if (showMaps) MapsSheet(ble) { showMaps = false }
    ble.logFile?.let { file ->
        DiagnosticsSheet(file) { ble.logFile = null }
    }

    if (confirmForget) {
        AlertDialog(
            onDismissRequest = { confirmForget = false },
            title = { Text(if (connected) "Unpair this OpenTrailPaper?" else "Forget this OpenTrailPaper?") },
            text = { Text(if (connected) PairingCopy.UNPAIR_MESSAGE else PairingCopy.FORGET_MESSAGE) },
            confirmButton = {
                TextButton(onClick = {
                    confirmForget = false
                    if (connected) ble.unpairDevice() else ble.forgetDevice()
                }) { Text(if (connected) "Unpair" else "Forget device", color = Palette.accent) }
            },
            dismissButton = {
                TextButton(onClick = { confirmForget = false }) { Text("Cancel") }
            },
            containerColor = Palette.surface,
        )
    }

    if (confirmUpdate) {
        AlertDialog(
            onDismissRequest = { confirmUpdate = false },
            title = { Text("Install firmware ${FirmwareRelease.latest?.tag ?: ""}?") },
            text = {
                Text(
                    "The app downloads this release from GitHub, sends it to your " +
                        "OpenTrailPaper and restarts it. It takes a few minutes — keep the " +
                        "app open and the device close. If anything goes wrong, the device " +
                        "keeps running its current firmware.",
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    confirmUpdate = false
                    ble.startFirmwareUpdate()
                }) { Text("Install") }
            },
            dismissButton = {
                TextButton(onClick = { confirmUpdate = false }) { Text("Cancel") }
            },
            containerColor = Palette.surface,
        )
    }
}

// MARK: cards

/**
 * DEVICE: the head unit's own settings as one bordered list, binary ones as
 * segmented switches, FTP and timezone as steppers, and the ways into
 * sensors and maps.
 */
@Composable
private fun DeviceSection(ble: BleManager, connected: Boolean, onSensors: () -> Unit, onMaps: () -> Unit) {
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        SettingsSectionHeader("Device")
        GroupedRows {
            SettingRow("Units") {
                SegmentedSwitch(listOf("km" to false, "mi" to true), ble.useMiles, accessibilityName = "Units") {
                    ble.updateUseMiles(it)
                }
            }
            // Shown offline too; hidden only for firmware known to lack them.
            if (ble.supportsSetting(SettingField.CLOCK_24H)) {
                GroupedDivider()
                SettingRow("Clock") {
                    SegmentedSwitch(listOf("24h" to true, "12h" to false), ble.clock24h, accessibilityName = "Clock") {
                        ble.updateClock24h(it)
                    }
                }
            }
            GroupedDivider()
            SettingRow("Backlight") {
                SegmentedSwitch(
                    listOf("Off" to 0, "Lo" to 1, "Med" to 2, "Max" to 3),
                    ble.backlight.coerceIn(0, 3), accessibilityName = "Backlight",
                ) { ble.updateBacklight(it) }
            }
            if (ble.supportsSetting(SettingField.USB_DRIVE)) {
                GroupedDivider()
                Column(Modifier.padding(horizontal = 12.dp, vertical = 10.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text("USB drive", style = barlow(15.sp, FontWeight.Bold), color = Palette.ink, modifier = Modifier.weight(1f))
                        EinkSwitch(checked = ble.usbDrive, onCheckedChange = { ble.updateUsbDrive(it) })
                    }
                    Text(
                        if (ble.usbDrive) {
                            "The SD mounts on a computer when plugged in. Turn off to keep the SD " +
                                "with the device (record/maps keep working while plugged in for " +
                                "power or serial)."
                        } else {
                            "The SD stays with the device when plugged in. Turn on to copy maps, " +
                                "firmware, or logs from a computer."
                        },
                        style = barlow(12.sp),
                        color = Palette.muted,
                    )
                }
            }
            GroupedDivider()
            SettingRow("FTP") {
                Stepper(
                    value = "${ble.ftpWatts} W",
                    onDecrease = { ble.updateFtp((ble.ftpWatts - 5).coerceAtLeast(50)) },
                    onIncrease = { ble.updateFtp((ble.ftpWatts + 5).coerceAtMost(500)) },
                )
            }
            GroupedDivider()
            SettingRow("Timezone") {
                Stepper(
                    value = tzLabel(ble.tzMinutes),
                    onDecrease = { ble.updateTz((ble.tzMinutes - 30).coerceAtLeast(-12 * 60)) },
                    onIncrease = { ble.updateTz((ble.tzMinutes + 30).coerceAtMost(14 * 60)) },
                )
            }
            if (connected) {
                GroupedDivider()
                LinkRow("Sensors", sensorShort(ble), onSensors)
            }
            GroupedDivider()
            // Not gated on the connection: picking an area and fetching OSM works
            // offline; only the upload needs the link.
            LinkRow("Maps on SD card", mapsShort(ble), onMaps)
        }
    }
}

@Composable
private fun SettingRow(title: String, control: @Composable () -> Unit) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = 50.dp).padding(horizontal = 12.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(title, style = barlow(15.sp, FontWeight.Bold), color = Palette.ink, modifier = Modifier.weight(1f))
        control()
    }
}

@Composable
private fun LinkRow(title: String, detail: String, onClick: () -> Unit) {
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 50.dp)
            .clickable(role = Role.Button, onClick = onClick)
            .padding(horizontal = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(title, style = barlow(15.sp, FontWeight.Bold), color = Palette.ink, modifier = Modifier.weight(1f))
        Text("$detail ›", style = barlow(13.sp, FontWeight.SemiBold), color = Palette.ink, maxLines = 1)
    }
}

private fun sensorShort(ble: BleManager): String {
    val connected = ble.sensors.filter { it.connected }
    if (connected.isNotEmpty()) return connected.joinToString(" · ") { it.name }
    val paired = ble.sensors.filter { it.paired }
    return if (paired.isEmpty()) "Scan & pair" else "${paired.size} saved"
}

private fun mapsShort(ble: BleManager): String {
    val n = ble.deviceTileIds.size
    return if (n == 0) "Download" else "$n area${if (n == 1) "" else "s"}"
}

/**
 * What needs the device's live answer and so waits for a connection: sensor
 * scan/pairing, firmware updates and logs. (Mesh/LoRa says the same on its tab.)
 */
@Composable
private fun ConnectOnlyCard() {
    Card {
        Text("Connect to your OpenTrailPaper", style = barlow(15.sp, FontWeight.SemiBold),
            color = Palette.ink)
        Text(
            "for sensors, firmware updates and diagnostic logs. The settings below work " +
                "offline and sync when it connects.",
            style = barlow(12.sp),
            color = Palette.muted,
        )
    }
}

/**
 * Strava / intervals.icu / RideWithGPS. Connect opens the provider's consent
 * page in a Custom Tab; the tokens come back through the app's URL scheme
 * (SyncAccounts). Each row shows the account name the provider reported.
 */
@Composable
private fun AccountsCard(ble: BleManager) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        SettingsSectionHeader("Accounts")
        if (!SyncAccounts.isConfigured) {
            Card(padding = 12.dp) {
                Text(
                    "Strava and RideWithGPS uploads need the sync service, which this build was " +
                        "not pointed at. The share button still works.",
                    style = barlow(13.sp), color = Palette.muted,
                )
            }
            return@Column
        }
        GroupedRows {
            SyncAccounts.Provider.entries.forEachIndexed { i, p ->
                if (i > 0) GroupedDivider()
                Row(
                    Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    ProviderLogo(p, 32.dp)
                    Column(Modifier.weight(1f)) {
                        Text(p.title, style = barlow(15.sp, FontWeight.Bold), color = Palette.ink)
                        val t = SyncAccounts.tokens[p]
                        Text(
                            when {
                                t == null -> "Not connected"
                                t.athleteName != null -> "Connected as ${t.athleteName}"
                                else -> "Connected"
                            },
                            style = barlow(12.sp), color = Palette.muted, maxLines = 2,
                        )
                    }
                    when {
                        SyncAccounts.busy == p -> BlockSpinner()
                        SyncAccounts.isConnected(p) -> Text(
                            "✓ ON · DISCONNECT", style = caps(11.sp, 1.5.sp), color = Palette.ink,
                            modifier = Modifier
                                .clickable(role = Role.Button, onClickLabel = "Disconnect ${p.title}") {
                                    scope.launch { SyncAccounts.disconnect(p) }
                                }
                                .padding(vertical = 12.dp),
                        )
                        else -> Text(
                            "CONNECT", style = caps(11.sp, 1.5.sp), color = Palette.ink,
                            modifier = Modifier
                                .einkBorder()
                                .clickable(role = Role.Button, onClickLabel = "Connect ${p.title}") {
                                    scope.launch { SyncAccounts.connect(context, p) }
                                }
                                .padding(horizontal = 10.dp, vertical = 6.dp),
                        )
                    }
                }
                if (p == SyncAccounts.Provider.STRAVA && SyncAccounts.isConnected(p)) {
                    GroupedDivider()
                    StravaSegmentsRow(ble)
                }
            }
        }
        Text("POWERED BY STRAVA", style = caps(10.sp), color = Palette.ink)
        Text(
            "Connect once, then upload rides from a ride's page. Only your own sign-in is " +
                "kept, on this phone.",
            style = barlow(12.sp), color = Palette.muted,
        )
        SyncAccounts.lastError?.let { WarningBanner("Account error", message = it) }
        if (!SyncAccounts.attested) {
            WarningBanner(
                "No App Check identity",
                message = "This build has no App Check identity, so the service will refuse it.",
            )
        }
    }
}

/**
 * The Strava row's segments line: how many starred segments the device holds
 * and the sync that sends them (SegmentSync). Shown only while Strava is
 * connected.
 */
@Composable
private fun StravaSegmentsRow(ble: BleManager) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val connected = ble.state == BleManager.ConnState.CONNECTED
    LaunchedEffect(connected) {
        SegmentSync.load(context)
        if (connected) ble.querySegments()
    }
    val canSync = connected && ble.segmentsSupported != false
    Column(
        Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 10.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                TrackedLabel("Starred segments")
                val summary = when {
                    !connected -> "Connect the device to sync them to its SEGMENT page."
                    ble.segmentsSupported == false -> "Needs device firmware v1.23 or newer."
                    ble.deviceSegmentCount == null -> "None on the device yet."
                    else -> buildString {
                        append("${ble.deviceSegmentCount} on the device")
                        if (SegmentSync.lastSyncMs > 0) {
                            append(" · synced ")
                            append(
                                android.text.format.DateUtils.getRelativeTimeSpanString(
                                    SegmentSync.lastSyncMs, System.currentTimeMillis(),
                                    android.text.format.DateUtils.MINUTE_IN_MILLIS,
                                ),
                            )
                        }
                    }
                }
                Text(summary, style = barlow(12.sp), color = Palette.muted)
            }
            if (SegmentSync.busy) {
                BlockSpinner()
            } else {
                BlockButton("Sync", filled = true, enabled = canSync) {
                    scope.launch { SegmentSync.sync(context, ble) }
                }
            }
        }
        SegmentSync.status?.takeIf { SegmentSync.busy || SegmentSync.failed || connected }?.let {
            if (SegmentSync.failed) {
                WarningBanner("Segment sync failed", message = it)
            } else {
                Text(it, style = barlow(12.sp), color = Palette.muted)
            }
        }
        if (!CloudRoutes.stravaSeesPrivateRoutes(SyncAccounts.tokens[SyncAccounts.Provider.STRAVA]?.scope)) {
            Text(
                "Private segments need a fresh sign-in: disconnect and connect Strava again.",
                style = barlow(12.sp), color = Palette.muted,
            )
        }
    }
}

/** Fixed pairing: which OpenTrailPaper this phone owns, and the way out. */
@Composable
private fun PairedDeviceCard(ble: BleManager, connected: Boolean, onForget: () -> Unit) {
    val paired = ble.pairedDeviceAddress != null
    Column(Modifier.fillMaxWidth().background(Palette.surface).einkBorder()) {
        Row(
            Modifier.padding(horizontal = 14.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            DeviceGlyph(Modifier.size(40.dp, 56.dp))
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(
                    (ble.pairedDeviceName ?: "OpenTrailPaper").uppercase(),
                    style = caps(15.sp), color = Palette.ink, maxLines = 1,
                )
                Text(
                    when {
                        connected -> {
                            val fw = if (ble.deviceFirmware.isEmpty()) "" else "Firmware ${ble.deviceFirmware} · "
                            fw + "battery ${ble.status.battery}%"
                        }
                        !paired -> "Not paired"
                        else -> "Not connected"
                    },
                    style = barlow(13.sp), color = Palette.ink,
                )
            }
            Tag(
                if (connected) "Connected" else if (!paired) "No device" else "Offline",
                inverted = connected,
            )
        }
        GroupedDivider()
        Column(Modifier.padding(horizontal = 14.dp, vertical = 10.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            if (paired) {
                Text(
                    "The app only connects to this device, and the device only accepts this " +
                        "phone until it is unpaired on the device (Menu › Paired Devices › Phone).",
                    style = barlow(12.sp),
                    color = Palette.muted,
                )
                Text(
                    (if (connected) "Unpair this device" else "Forget this device").uppercase(),
                    style = caps(12.sp, 1.5.sp),
                    color = Palette.ink,
                    modifier = Modifier
                        .clickable(role = Role.Button, onClick = onForget)
                        .padding(vertical = 8.dp),
                )
            } else {
                Text(
                    if (connected) {
                        "Pairing with this OpenTrailPaper…"
                    } else {
                        "No device yet. Turn your OpenTrailPaper on nearby — the first one that " +
                            "isn't paired with another phone connects. Type the 6-digit code from " +
                            "its screen into the pairing prompt."
                    },
                    style = barlow(12.sp),
                    color = Palette.muted,
                )
            }
        }
    }
}

/** The head unit, drawn the way the mockup draws it: a tall frame, a screen, a key. */
@Composable
private fun DeviceGlyph(modifier: Modifier = Modifier) {
    Canvas(modifier) {
        val w = size.width
        val h = size.height
        val t = 3.dp.toPx()
        drawRect(Palette.ink, Offset(t / 2, t / 2), Size(w - t, h - t), style = Stroke(t))
        drawRect(Palette.ink, Offset(w * 0.175f, h * 0.14f), Size(w * 0.65f, h * 0.54f), style = Stroke(1.5.dp.toPx()))
        drawRect(Palette.ink, Offset(w * 0.175f, h * 0.75f), Size(w * 0.3f, h * 0.125f))
    }
}

/** Words for fixed pairing (firmware ble_server.cpp). */
object PairingCopy {
    const val DEVICE_UNPAIR_STEPS = "On the device: Menu › Paired Devices › Phone › Unpair."

    fun title(issue: BleManager.PairingIssue): String = when (issue) {
        BleManager.PairingIssue.PAIRED_ELSEWHERE -> "Paired with another phone"
        BleManager.PairingIssue.NOT_RECOGNISED -> "OpenTrailPaper isn't accepting this phone"
        BleManager.PairingIssue.REFUSED -> "OpenTrailPaper refused this phone"
        BleManager.PairingIssue.PAIRING_FAILED -> "Pairing didn't finish"
    }

    fun message(issue: BleManager.PairingIssue): String = when (issue) {
        BleManager.PairingIssue.PAIRED_ELSEWHERE ->
            "This OpenTrailPaper is paired with another phone, so it won't connect to " +
                "this one.\n\nTo use it here, unpair it first. $DEVICE_UNPAIR_STEPS It then " +
                "shows a pairing code when this phone connects."
        BleManager.PairingIssue.NOT_RECOGNISED ->
            "The device no longer recognises this phone — it was unpaired on the device, " +
                "or it's now paired with another phone.\n\nIf another phone owns it: " +
                "$DEVICE_UNPAIR_STEPS Then tap Re-pair: the app removes this phone's old " +
                "pairing and connects again, and the device shows a code to type in."
        // The device turned the link away before any pairing (firmware: refuse
        // until unpaired). The app has stopped reconnecting; the device
        // advertising that it is unpaired brings it back on its own.
        BleManager.PairingIssue.REFUSED ->
            "This OpenTrailPaper is paired with another phone (or forgot this one). " +
                "On the device: Paired Devices › Phone › Unpair, then connect again.\n\n" +
                "If you removed it in Android's Bluetooth settings, that's expected — " +
                "unpair it on the device too."
        BleManager.PairingIssue.PAIRING_FAILED ->
            "Pairing was cancelled or the code didn't match. The app has stopped " +
                "trying so the pairing request doesn't keep coming back.\n\nTap Try again, " +
                "then type the 6-digit code shown on the device's screen."
    }

    const val UNPAIR_MESSAGE =
        "The device forgets this phone and opens pairing to the next phone. The app " +
            "removes its pairing too and stops connecting to it."

    const val FORGET_MESSAGE =
        "The app stops connecting to this device, removes this phone's Bluetooth pairing " +
            "with it, and looks for a device to pair with.\n\nTo pair the device with a " +
            "different phone, also unpair it on the device: Menu › Paired Devices › Phone › Unpair."
}

/** The one pairing dialog, shown from anywhere in the app. */
@Composable
fun PairingIssueDialog(ble: BleManager) {
    val issue = ble.pairingIssue ?: return
    AlertDialog(
        onDismissRequest = { ble.pairingIssue = null },
        title = { Text(PairingCopy.title(issue)) },
        text = { Text(PairingCopy.message(issue)) },
        confirmButton = {
            if (issue == BleManager.PairingIssue.REFUSED ||
                issue == BleManager.PairingIssue.PAIRING_FAILED
            ) {
                TextButton(onClick = { ble.retryConnection() }) {
                    Text("Try again", color = Palette.accent)
                }
            } else if (issue == BleManager.PairingIssue.NOT_RECOGNISED && ble.pairedDeviceAddress != null) {
                TextButton(onClick = { ble.forgetDevice() }) {
                    Text("Re-pair", color = Palette.accent)
                }
            } else {
                TextButton(onClick = { ble.pairingIssue = null }) { Text("OK") }
            }
        },
        dismissButton = if (issue == BleManager.PairingIssue.REFUSED ||
            issue == BleManager.PairingIssue.PAIRING_FAILED ||
            (issue == BleManager.PairingIssue.NOT_RECOGNISED && ble.pairedDeviceAddress != null)
        ) {
            { TextButton(onClick = { ble.pairingIssue = null }) { Text("Not now") } }
        } else {
            null
        },
        containerColor = Palette.surface,
    )
}

@Composable
private fun NavCard(
    title: String,
    summary: String,
    icon: ImageVector? = null,
    onClick: () -> Unit,
) {
    Card(Modifier.clickable(onClick = onClick)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            if (icon != null) {
                Icon(icon, contentDescription = null, tint = Palette.accent)
                Spacer(Modifier.size(12.dp))
            }
            Column(Modifier.weight(1f)) {
                TrackedLabel(title)
                Text(summary, style = barlow(15.sp, FontWeight.SemiBold), color = Palette.ink)
            }
            Icon(Icons.Filled.ChevronRight, contentDescription = null, tint = Palette.muted)
        }
    }
}

/**
 * Speed-sensor wheel size, worked out from the rim and the tyre width
 * ([WheelSize.circumference]); the device stores the result in mm. A size no
 * rim and tyre gives (set over serial) shows as custom until one is chosen.
 */
@Composable
private fun WheelSizeCard(ble: BleManager, mm: Int) {
    var rimOpen by remember { mutableStateOf(false) }
    var rimBsd by remember { mutableStateOf(Prefs.wheelRimBsd) }
    val decoded = WheelSize.decode(mm, rimBsd)
    val rim = WheelSize.rim(decoded?.first ?: rimBsd)
    val tyre = decoded?.second
        ?: Math.round((mm / Math.PI - rim.bsd) / 2).toInt()
            .coerceIn(WheelSize.MIN_TYRE_MM, WheelSize.MAX_TYRE_MM)
    fun set(bsd: Int, width: Int) {
        rimBsd = bsd
        Prefs.wheelRimBsd = bsd
        ble.updateWheelCircMm(WheelSize.circumference(bsd, width.coerceIn(WheelSize.MIN_TYRE_MM, WheelSize.MAX_TYRE_MM)))
    }
    Card {
        TrackedLabel("Wheel size")
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Rim", style = barlow(15.sp), color = Palette.ink, modifier = Modifier.weight(1f))
            Box {
                TextButton(onClick = { rimOpen = true }) {
                    Text(rim.name, style = barlow(15.sp, FontWeight.SemiBold))
                }
                DropdownMenu(expanded = rimOpen, onDismissRequest = { rimOpen = false }) {
                    WheelSize.rims.forEach { r ->
                        DropdownMenuItem(
                            text = { Text("${r.name} · ${r.bsd} mm bead seat") },
                            onClick = {
                                rimOpen = false
                                set(r.bsd, tyre)
                            },
                        )
                    }
                }
            }
        }
        TrackedLabel("Tyre width")
        Stepper(
            value = WheelSize.tyreLabel(tyre),
            onDecrease = { set(rim.bsd, tyre - 1) },
            onIncrease = { set(rim.bsd, tyre + 1) },
        )
        Text(
            if (decoded == null) "Custom size on the device: $mm mm. Choose a rim or width to replace it."
            else "Wheel circumference ≈ $mm mm. A Bluetooth speed sensor counts wheel turns × this.",
            style = barlow(12.sp),
            color = Palette.muted,
        )
    }
}

/** The value in Anton, then two square bordered cells, − and +. */
@Composable
private fun Stepper(value: String, onDecrease: () -> Unit, onIncrease: () -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        Text(value, style = anton(22.sp), color = Palette.ink, maxLines = 1)
        Row(Modifier.height(IntrinsicSize.Min).einkBorder()) {
            StepButton("−", "Decrease", onDecrease)
            Box(Modifier.width(Rule.border).fillMaxHeight().background(Palette.ink))
            StepButton("+", "Increase", onIncrease)
        }
    }
}

@Composable
private fun StepButton(label: String, description: String, onClick: () -> Unit) {
    Box(
        Modifier
            .size(44.dp, 36.dp)
            .clickable(role = Role.Button, onClickLabel = description, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(label, style = barlow(20.sp, FontWeight.Bold), color = Palette.ink)
    }
}

private fun tzLabel(minutes: Int): String {
    val h = minutes / 60
    val m = kotlin.math.abs(minutes % 60)
    return if (m == 0) String.format(Locale.US, "UTC%+d", h)
    else String.format(Locale.US, "%+d:%02d", h, m)
}

// MARK: firmware

/**
 * Release-body markdown -> compact plain text: drop the trailing
 * "Built from <sha>..." line CI appends, bullet the list items, unwrap the
 * hard line breaks inside each item. Mirrors SettingsView.whatsNew on iOS.
 */
private fun whatsNew(body: String): String {
    val items = mutableListOf<String>()
    for (raw in body.split("\n")) {
        val line = raw.trim()
        if (line.isEmpty() || line.startsWith("Built from ")) continue
        when {
            line.startsWith("- ") -> items.add("\u2022 " + line.drop(2))
            items.isNotEmpty() -> items[items.size - 1] = items.last() + " " + line
            else -> items.add(line)
        }
    }
    return items.joinToString("\n")
}

@Composable
private fun FirmwareCard(ble: BleManager, onInstall: () -> Unit) {
    Card {
        val channelScope = rememberCoroutineScope()
        Row(verticalAlignment = Alignment.CenterVertically) {
            TrackedLabel("Firmware")
            Spacer(Modifier.weight(1f))
            SegmentedSwitch(
                listOf("Stable" to FirmwareRelease.Channel.STABLE, "Nightly" to FirmwareRelease.Channel.NIGHTLY),
                FirmwareRelease.channel,
                accessibilityName = "Firmware channel",
            ) {
                if (FirmwareRelease.setChannel(it)) channelScope.launch { FirmwareRelease.check() }
            }
        }
        if (FirmwareRelease.channel == FirmwareRelease.Channel.NIGHTLY) {
            Spacer(Modifier.size(8.dp))
            Text(
                "Nightly builds have the newest changes as soon as they're made, with less " +
                    "testing than a stable release. Switch back to Stable any time to reinstall it.",
                style = barlow(12.sp),
                color = Palette.muted,
            )
        }
        Spacer(Modifier.size(10.dp))
        Row(verticalAlignment = Alignment.Top) {
            Column(Modifier.weight(1f)) {
                Text(
                    "Device: ${ble.deviceFirmware.ifEmpty { "…" }}",
                    style = TypeScale.body,
                    color = Palette.ink,
                )
                // Latest comes from GitHub, so it can be ahead of the installed
                // app — shipping firmware no longer means shipping an app build.
                val release = FirmwareRelease.latest
                Text(
                    when {
                        release != null -> (if (FirmwareRelease.channel == FirmwareRelease.Channel.NIGHTLY)
                            "Nightly" else "Stable") + ": ${release.tag}"
                        FirmwareRelease.checking -> "Checking GitHub…"
                        else -> FirmwareRelease.error ?: "Latest: unknown"
                    },
                    style = barlow(12.sp),
                    color = Palette.muted,
                )
            }
            if (ble.updateAvailable) Tag("Update", inverted = true)
        }
        Spacer(Modifier.size(12.dp))

        // The release notes, straight from the version's CHANGELOG section in
        // the GitHub release body — the rider sees what they're getting before
        // tapping Install. Collapsed by default: the header plus a two-line
        // taste of the top change, so the card stays compact but never says
        // "update" without saying why. Tap the panel to expand/collapse.
        val notesRelease = FirmwareRelease.latest
        if (ble.updateAvailable && !ble.otaInProgress &&
            ble.otaPhase != BleManager.OtaPhase.FAILED &&
            ble.otaPhase != BleManager.OtaPhase.DONE && notesRelease != null
        ) {
            val notes = remember(notesRelease.notes) { whatsNew(notesRelease.notes) }
            if (notes.isNotEmpty()) {
                var expanded by remember { mutableStateOf(false) }
                Column(
                    Modifier
                        .fillMaxWidth()
                        .background(Palette.paper)
                        .clickable { expanded = !expanded }
                        .padding(10.dp)
                        .animateContentSize(),
                    verticalArrangement = Arrangement.spacedBy(4.dp),
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(
                            "What's new in ${notesRelease.tag}",
                            style = barlow(13.sp, FontWeight.SemiBold),
                            color = Palette.ink,
                            modifier = Modifier.weight(1f),
                        )
                        Icon(
                            if (expanded) Icons.Filled.KeyboardArrowUp
                            else Icons.Filled.KeyboardArrowDown,
                            contentDescription = null,
                            tint = Palette.faint,
                        )
                    }
                    Text(
                        notes,
                        style = barlow(12.sp),
                        color = Palette.muted,
                        maxLines = if (expanded) Int.MAX_VALUE else 2,
                        overflow = TextOverflow.Ellipsis,
                    )
                    if (!expanded) {
                        Text(
                            "Show all",
                            style = barlow(12.sp, FontWeight.SemiBold),
                            color = Palette.accent,
                        )
                    }
                }
                Spacer(Modifier.size(12.dp))
            }
        }

        val downloadProgress = FirmwareRelease.downloadProgress
        when {
            ble.otaInProgress -> OtaProgress(ble)

            ble.otaPhase == BleManager.OtaPhase.FAILED -> {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    Icon(Icons.Filled.Warning, contentDescription = null, tint = Palette.accent)
                    Text(
                        ble.otaMessage ?: "Update failed",
                        style = barlow(12.sp),
                        color = Palette.ink,
                    )
                }
                Spacer(Modifier.size(10.dp))
                PrimaryButton("Try again", icon = Icons.Filled.Refresh) {
                    ble.startFirmwareUpdate()
                }
                Text(
                    "Or copy firmware.bin to the device's SD card and eject it — that path " +
                        "doesn't use Bluetooth.",
                    style = barlow(11.sp),
                    color = Palette.muted,
                )
            }

            ble.otaPhase == BleManager.OtaPhase.DONE -> Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Icon(Icons.Filled.CheckCircle, contentDescription = null, tint = Palette.good)
                Text(
                    ble.otaMessage ?: "Up to date",
                    style = barlow(12.sp),
                    color = Palette.good,
                )
            }

            downloadProgress != null -> {
                Text("Downloading firmware…", style = barlow(12.sp), color = Palette.muted)
                BlockProgressBar(value = downloadProgress.toFloat(), modifier = Modifier.fillMaxWidth().padding(top = 4.dp))
            }

            ble.updateAvailable -> PrimaryButton(
                "Install ${FirmwareRelease.latest?.tag}",
                icon = Icons.Filled.Download,
                onClick = onInstall,
            )

            ble.deviceFirmware.isNotEmpty() && FirmwareRelease.latest != null ->
                Text("Up to date.", style = barlow(12.sp), color = Palette.muted)

            FirmwareRelease.latest == null && !FirmwareRelease.checking -> {
                val scope = rememberCoroutineScope()
                TextButton(onClick = { scope.launch { FirmwareRelease.check() } }) {
                    Text("Check for updates", style = TypeScale.bodyStrong, color = Palette.accent)
                }
            }
        }
    }
}

/** Clear, phase-based progress while an OTA is running. */
@Composable
private fun OtaProgress(ble: BleManager) {
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            if (ble.otaPhase == BleManager.OtaPhase.SENDING) {
                Icon(Icons.Filled.Download, contentDescription = null, tint = Palette.accent)
            } else {
                BlockSpinner()
            }
            Column {
                Text(
                    when (ble.otaPhase) {
                        BleManager.OtaPhase.SENDING -> "Step 1 of 2 · Sending firmware"
                        BleManager.OtaPhase.SAVING -> "Step 1 of 2 · Saving to the device"
                        // The device is still flashing from SD while it verifies
                        // (its screen reads "Installing"), so match that rather
                        // than saying "Verifying".
                        BleManager.OtaPhase.INSTALLING,
                        BleManager.OtaPhase.VERIFYING,
                        -> "Step 2 of 2 · Installing"

                        else -> "Updating"
                    },
                    style = barlow(14.sp, FontWeight.SemiBold),
                    color = Palette.ink,
                )
                Text(ble.otaMessage ?: "", style = barlow(12.sp), color = Palette.muted)
            }
        }
        if (ble.otaPhase == BleManager.OtaPhase.SENDING) {
            BlockProgressBar(value = ble.otaProgress.toFloat(), modifier = Modifier.fillMaxWidth())
            Text(
                "${(ble.otaProgress * 100).toInt()}% sent",
                style = barlow(11.sp),
                color = Palette.muted,
            )
        }
        Text(
            when (ble.otaPhase) {
                BleManager.OtaPhase.SENDING, BleManager.OtaPhase.SAVING ->
                    "Keep the app open and the device nearby, and don't lock the phone."

                BleManager.OtaPhase.INSTALLING, BleManager.OtaPhase.VERIFYING ->
                    "The device restarts to install (~30 s) and reconnects on its own. Keep it " +
                        "powered on and close."

                else -> ""
            },
            style = barlow(11.sp),
            color = Palette.muted,
        )
    }
}

// MARK: diagnostics

@Composable
private fun DiagnosticsCard(ble: BleManager) {
    Card {
        TrackedLabel("Diagnostics")
        Text(
            "The device keeps a daily log (boot, GPS, BLE, OTA, errors). Grab today's, or " +
                "pick a specific day.",
            style = barlow(12.sp),
            color = Palette.muted,
            modifier = Modifier.padding(vertical = 8.dp),
        )
        // Logs share the one transfer channel with rides, so a tap while
        // something else is downloading waits its turn — say so, rather than
        // looking like the button did nothing.
        val queuedLogs = ble.queuedDownloads.filter { it == "diag" || it.endsWith(".log") }
        if (queuedLogs.isNotEmpty()) {
            Text(
                if (queuedLogs.size == 1) {
                    "${logDayLabel(queuedLogs[0])} queued — starts after the current download"
                } else {
                    "${queuedLogs.size} logs queued — they start after the current download"
                },
                style = barlow(12.sp),
                color = Palette.muted,
                modifier = Modifier.padding(bottom = 8.dp),
            )
        }
        if (ble.downloadingLog) {
            Text(
                "Downloading ${logDayLabel(ble.downloadingName ?: "log")}…",
                style = barlow(12.sp),
                color = Palette.muted,
            )
            BlockProgressBar(value = ble.downloadProgress.toFloat(), modifier = Modifier.fillMaxWidth().padding(top = 4.dp))
        } else {
            PrimaryButton("Download today's log", icon = Icons.Filled.Description) {
                ble.downloadLog()
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                TextButton(onClick = { ble.requestLogList() }) {
                    Icon(Icons.Filled.CalendarMonth, contentDescription = null, tint = Palette.accent)
                    Spacer(Modifier.size(6.dp))
                    Text("Other days", style = TypeScale.bodyStrong, color = Palette.accent)
                }
                if (ble.loadingLogs) {
                    BlockSpinner()
                }
            }
            ble.deviceLogs.forEach { log ->
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clickable { ble.downloadLogFile(log.name) }
                        .padding(vertical = 8.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(logDayLabel(log.name), style = barlow(13.sp), color = Palette.ink)
                    Spacer(Modifier.weight(1f))
                    Text(sizeLabel(log.size), style = barlow(11.sp), color = Palette.muted)
                    Spacer(Modifier.size(8.dp))
                    Icon(Icons.Filled.Download, contentDescription = null, tint = Palette.accent)
                }
                HorizontalDivider(color = Palette.hairline)
            }
        }
    }
}

/** "20260716.log" -> "Jul 16, 2026"; "pending.log" -> "Before first GPS fix". */
private fun logDayLabel(name: String): String {
    val base = name.removeSuffix(".log")
    if (base == "diag") return "Today"
    if (base == "pending") return "Before first GPS fix"
    if (base.length != 8 || base.toIntOrNull() == null) return name
    // The device names log files by the rider's LOCAL day, so parse and format
    // in one zone (the phone's) — the label must repeat the name's digits, not
    // shift them. The old UTC parse could label 20260819.log as "Aug 18".
    val parsed = runCatching {
        SimpleDateFormat("yyyyMMdd", Locale.US).parse(base)
    }.getOrNull() ?: return name
    return SimpleDateFormat("MMM d, yyyy", Locale.getDefault()).format(parsed)
}

private fun sizeLabel(bytes: Int) = if (bytes >= 1024) "${bytes / 1024} KB" else "$bytes B"

// MARK: permissions

/**
 * Permissions, and how to fix the ones that are missing.
 *
 * Once a permission has been refused twice Android stops showing the dialog at
 * all, so without a route to system Settings a "no" tapped during the tutorial
 * would be permanent and unexplained. Granted ones are listed too, so this reads
 * as the whole picture rather than only a list of complaints.
 */
@Composable
private fun PermissionsCard(ble: BleManager, host: HostActions) {
    Card {
        TrackedLabel("Permissions")
        Spacer(Modifier.size(12.dp))
        PermissionRow(
            icon = Icons.Filled.Bluetooth,
            name = "Bluetooth",
            state = ble.bluetoothPermission,
            granted = if (ble.bluetoothPermission.isGranted && !ble.bluetoothPoweredOn) {
                "Allowed, but Bluetooth is switched off — turn it on in Quick Settings."
            } else {
                "Allowed. This is how the app talks to your OpenTrailPaper."
            },
            missing = "Without it the app can't reach your device at all — no routes, maps, " +
                "settings or ride downloads.",
            onAsk = host.requestBluetooth,
        )
        HorizontalDivider(Modifier.padding(vertical = 12.dp), color = Palette.hairline)
        PermissionRow(
            icon = Icons.Filled.LocationOn,
            name = "Location",
            state = ble.locationPermission,
            granted = "Allowed while you're using the app.",
            missing = "The app still works: you lose your position on the map, the GPS " +
                "warm-start that helps the device lock on faster, and the backup fix when it " +
                "can't see the sky.",
            onAsk = host.requestLocation,
        )

        if (ble.locationAuthorized || ble.backgroundRideGps) {
            HorizontalDivider(Modifier.padding(vertical = 12.dp), color = Palette.hairline)
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Ride GPS in the background", style = barlow(15.sp, FontWeight.Bold),
                    color = Palette.ink, modifier = Modifier.weight(1f))
                EinkSwitch(checked = ble.backgroundRideGps, onCheckedChange = ble::enableBackgroundRideGps)
            }
            Text(
                when {
                    !ble.locationAuthorized -> "Allow precise location to use backup GPS."
                    ble.rideServiceUnavailable -> "Check that phone location is on, then turn this switch off and on again."
                    else -> "Connect before locking your phone. Start your ride within 15 minutes. " +
                        "Your device can request GPS while recording without a fix. Sharing stops when " +
                        "its GPS is stable, after two minutes paused, or when the ride or connection ends."
                },
                style = barlow(12.sp), color = Palette.muted,
            )
        }

        // Only offered when Settings can actually change something — a restricted
        // permission or a switched-off radio is not fixable there, and offering
        // the button anyway would send the user somewhere that can't help.
        if (ble.bluetoothPermission.fixableInSettings || ble.locationPermission.fixableInSettings) {
            Spacer(Modifier.size(12.dp))
            PrimaryButton("Open Settings", icon = Icons.AutoMirrored.Filled.OpenInNew) {
                host.openAppSettings()
            }
            Text(
                "Opens this app's page in Settings. Changes apply as soon as you come back.",
                style = barlow(11.sp),
                color = Palette.muted,
            )
        }
    }
}

@Composable
private fun PermissionRow(
    icon: ImageVector,
    name: String,
    state: PermissionState,
    granted: String,
    missing: String,
    onAsk: () -> Unit,
) {
    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        Icon(
            icon,
            contentDescription = null,
            tint = if (state.isGranted) Palette.good else Palette.accent,
            modifier = Modifier.size(24.dp),
        )
        Column(Modifier.weight(1f)) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(name, style = barlow(15.sp, FontWeight.SemiBold), color = Palette.ink)
                Text(
                    when (state) {
                        PermissionState.GRANTED -> "ALLOWED"
                        PermissionState.DENIED -> "NOT ALLOWED"
                        PermissionState.NOT_DETERMINED -> "NOT ASKED"
                        PermissionState.UNAVAILABLE -> "UNAVAILABLE"
                    },
                    style = barlow(10.sp, FontWeight.Bold),
                    color = Color.White,
                    modifier = Modifier
                        .background(
                            if (state.isGranted) Palette.good else Palette.accent,
                            RectangleShape,
                        )
                        .padding(horizontal = 7.dp, vertical = 3.dp),
                )
            }
            Text(
                if (state.isGranted) granted else missing,
                style = barlow(12.sp),
                color = Palette.muted,
            )
            // Never asked (skipped during the tutorial): the system will still
            // show the real dialog, so ask here rather than sending the user to
            // Settings for something they were never offered.
            if (state == PermissionState.NOT_DETERMINED) {
                TextButton(onClick = onAsk, contentPadding = androidx.compose.foundation.layout.PaddingValues(0.dp)) {
                    Text(
                        "Allow ${name.lowercase(Locale.US)}",
                        style = barlow(13.sp, FontWeight.SemiBold),
                        color = Palette.accent,
                    )
                }
            }
        }
    }
}
