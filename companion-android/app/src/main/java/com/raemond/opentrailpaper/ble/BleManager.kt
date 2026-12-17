package com.raemond.opentrailpaper.ble

import android.Manifest
import android.annotation.SuppressLint
import android.app.Application
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothProfile
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import com.raemond.opentrailpaper.map.DeviceTileList
import com.raemond.opentrailpaper.map.PoiCache
import com.raemond.opentrailpaper.map.PrebuiltTiles
import com.raemond.opentrailpaper.data.DashConfig
import com.raemond.opentrailpaper.data.DashLayout
import com.raemond.opentrailpaper.data.DashSync
import com.raemond.opentrailpaper.data.DeviceSettingsCache
import com.raemond.opentrailpaper.data.DeviceSettingsStore
import com.raemond.opentrailpaper.data.DeviceSettingsValues
import com.raemond.opentrailpaper.data.DeviceText
import com.raemond.opentrailpaper.data.PendingEdit
import com.raemond.opentrailpaper.data.RideListingStore
import com.raemond.opentrailpaper.data.SettingField
import com.raemond.opentrailpaper.data.SettingsMerge
import com.raemond.opentrailpaper.data.FirmwareRelease
import com.raemond.opentrailpaper.data.Prefs
import com.raemond.opentrailpaper.data.RideNames
import com.raemond.opentrailpaper.transfer.TransferCenter
import com.raemond.opentrailpaper.BuildConfig
import com.raemond.opentrailpaper.link.Cancellable
import com.raemond.opentrailpaper.link.LinkClient
import com.raemond.opentrailpaper.link.LinkClock
import com.raemond.opentrailpaper.link.LinkText
import com.raemond.opentrailpaper.link.LinkTransport
import com.raemond.opentrailpaper.link.proto.ArtFormat
import com.raemond.opentrailpaper.link.proto.DeleteRequest
import com.raemond.opentrailpaper.link.proto.DeviceHello
import com.raemond.opentrailpaper.link.proto.DeviceMsg
import com.raemond.opentrailpaper.link.proto.Empty
import com.raemond.opentrailpaper.link.proto.Feature
import com.raemond.opentrailpaper.link.proto.GetMapLayers
import com.raemond.opentrailpaper.link.proto.GetSegments
import com.raemond.opentrailpaper.link.proto.SegmentsInfo
import com.raemond.opentrailpaper.link.proto.Hello
import com.raemond.opentrailpaper.link.proto.ListKind
import com.raemond.opentrailpaper.link.proto.ListRequest
import com.raemond.opentrailpaper.link.proto.LiveFrame
import com.raemond.opentrailpaper.link.proto.LiveSubscribe
import com.raemond.opentrailpaper.link.proto.LiveTopic
import com.raemond.opentrailpaper.link.proto.MapLayers
import com.raemond.opentrailpaper.link.proto.MediaClear
import com.raemond.opentrailpaper.link.proto.MediaMeta
import com.raemond.opentrailpaper.link.proto.MediaTrack
import com.raemond.opentrailpaper.link.proto.MeshChannelEdit
import com.raemond.opentrailpaper.link.proto.MeshCommand
import com.raemond.opentrailpaper.link.proto.MeshGet
import com.raemond.opentrailpaper.link.proto.MeshPrimary
import com.raemond.opentrailpaper.link.proto.MeshRename
import com.raemond.opentrailpaper.link.proto.MeshSend
import com.raemond.opentrailpaper.link.proto.MeshShare
import com.raemond.opentrailpaper.link.proto.MeshTopic
import com.raemond.opentrailpaper.link.proto.PhoneLocation
import com.raemond.opentrailpaper.link.proto.PhoneMsg
import com.raemond.opentrailpaper.link.proto.Platform
import com.raemond.opentrailpaper.link.proto.ProtoVersion
import com.raemond.opentrailpaper.link.proto.ResultCode
import com.raemond.opentrailpaper.link.proto.RouteFinish
import com.raemond.opentrailpaper.link.proto.RouteManeuvers
import com.raemond.opentrailpaper.link.proto.SensorCommand
import com.raemond.opentrailpaper.link.proto.SensorOp
import com.raemond.opentrailpaper.link.proto.Source
import com.raemond.opentrailpaper.link.proto.ShowPage
import com.raemond.opentrailpaper.link.proto.StopwatchCommand
import com.raemond.opentrailpaper.link.proto.StopwatchOp
import com.raemond.opentrailpaper.link.proto.Target
import com.raemond.opentrailpaper.link.proto.Unpair
import com.raemond.opentrailpaper.link.proto.UploadBegin
import com.raemond.opentrailpaper.link.proto.WorkoutCommand
import com.raemond.opentrailpaper.link.proto.WorkoutOp
import com.raemond.opentrailpaper.link.proto.DashConfig as PDashConfig
import com.raemond.opentrailpaper.link.proto.Maneuver as PManeuver
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import java.io.ByteArrayOutputStream
import java.io.File
import java.security.MessageDigest
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.roundToLong

/**
 * The link to the head unit — a port of companion-ios/Sources/BLEManager.swift.
 *
 * State is exposed as Compose [androidx.compose.runtime.MutableState] rather
 * than flows, which is the closest analogue of the iOS `@Published` fields the
 * views were written against: a screen reads `ble.status` and recomposes when
 * the device pushes a new one, with no subscription to wire up.
 *
 * Every GATT callback lands on a binder thread, so each one hops to the main
 * thread before touching that state. See [GattQueue] for why writes are
 * serialized rather than fired freely as they are on iOS.
 */
@SuppressLint("MissingPermission")
class BleManager(
    private val app: Application,
    /** Android's stack; the firmware simulator's in debug builds and tests (Radio.kt). */
    private val radio: Radio = AndroidRadio(app),
) {

    /**
     * CONNECTED means the device ADMITTED us: the link is authenticated and the
     * first protected read came back. A link that is up but still encrypting
     * is CONNECTING; one waiting on the passkey the panel shows is PAIRING.
     */
    enum class ConnState { IDLE, SCANNING, CONNECTING, PAIRING, CONNECTED, POWERED_OFF }

    /** Explicit phases so the UI can show exactly what's happening. */
    enum class OtaPhase { IDLE, SENDING, SAVING, INSTALLING, VERIFYING, DONE, FAILED }

    // MARK: published state

    var state by mutableStateOf(ConnState.IDLE); private set
    var status by mutableStateOf(DeviceStatus()); private set

    // What the Settings screen shows: the rider's pending edit, else the
    // device's last reported value (cached per device, so it survives the link
    // and a relaunch), else these display-only defaults — never sent (see
    // DeviceSettingsSync.kt).
    var ftpWatts by mutableStateOf(250); private set
    var tzMinutes by mutableStateOf(
        java.util.TimeZone.getDefault().getOffset(System.currentTimeMillis()) / 60_000,
    ); private set
    var backlight by mutableStateOf(2); private set     // 0 off .. 3 bright (mirrors device)
    var clock24h by mutableStateOf(true); private set   // device status-bar clock format
    var usbDrive by mutableStateOf(true); private set   // expose device SD as a USB drive
    // Speed-sensor wheel circumference, mm. null until the device reports one —
    // firmware without speed-sensor support doesn't, and then the app neither
    // shows the setting nor sends it.
    var wheelCircMm by mutableStateOf<Int?>(null); private set
    var useMiles by mutableStateOf(false); private set  // mirrored into Prefs

    var lastUploadProgress by mutableStateOf<Double?>(null); private set  // 0..1 while sending
    var routeSent by mutableStateOf(false)                               // writes were queued
    var routeReceived by mutableStateOf(false)                           // device confirmed
    var lastMessage by mutableStateOf<String?>(null)

    // Permission state, surfaced so onboarding can reflect what's been granted.
    var locationAuthorized by mutableStateOf(false); private set
    var bluetoothReady by mutableStateOf(false); private set

    var locationPermission by mutableStateOf(PermissionState.NOT_DETERMINED); private set
    var bluetoothPermission by mutableStateOf(PermissionState.NOT_DETERMINED); private set
    var bluetoothPoweredOn by mutableStateOf(false); private set

    // Ride download
    /**
     * The device's ride list as last seen — kept across disconnects and
     * relaunches (saved per device in [RideListingStore]) so the Rides tab
     * never blanks while the device is re-checked. Replaced only when a new
     * list completes.
     */
    var rides by mutableStateOf<List<RideFile>>(emptyList()); private set
    var loadingRides by mutableStateOf(false); private set
    /** The ride list has completed (or been refused) on this link, so opening
     *  the Rides tab again doesn't re-ask the device. */
    var ridesCheckedThisLink = false; private set
    var downloadingName by mutableStateOf<String?>(null); private set
    var downloadProgress by mutableStateOf(0.0); private set
    var downloadedFile by mutableStateOf<File?>(null)

    /**
     * Names waiting their turn behind the running transfer, so a row can show
     * "Queued" instead of looking like the tap did nothing.
     */
    var queuedDownloads by mutableStateOf<List<String>>(emptyList()); private set

    // Firmware / OTA
    var deviceFirmware by mutableStateOf(""); private set
    var otaInProgress by mutableStateOf(false); private set
    var otaPhase by mutableStateOf(OtaPhase.IDLE); private set
    var otaProgress by mutableStateOf(0.0); private set
    var otaMessage by mutableStateOf<String?>(null); private set

    var logFile by mutableStateOf<File?>(null)
    var deviceLogs by mutableStateOf<List<LogFile>>(emptyList()); private set
    var loadingLogs by mutableStateOf(false); private set
    var downloadingLog by mutableStateOf(false); private set

    // Saved routes on the device
    var deviceRoutes by mutableStateOf<List<String>>(emptyList()); private set
    var loadingRoutes by mutableStateOf(false); private set

    // Cycling sensors known to the head unit (managed from the app)
    var sensors by mutableStateOf<List<BikeSensor>>(emptyList()); private set
    var scanningSensors by mutableStateOf(false); private set

    // Vector-map upload (phone -> device)
    var mapUploading by mutableStateOf(false); private set
    var mapProgress by mutableStateOf(0.0); private set
    var mapMessage by mutableStateOf<String?>(null); private set
    var deviceMaps by mutableStateOf<List<DeviceMap>>(emptyList()); private set

    // H3 tile streaming (many small tiles sent one at a time over CHR_MAP)
    var tilesUploading by mutableStateOf(false); private set
    var tilesTotal by mutableStateOf(0); private set
    var tilesDone by mutableStateOf(0); private set
    var tileMessage by mutableStateOf<String?>(null); private set
    var deviceTileIds by mutableStateOf<Set<String>>(emptySet()); private set

    // Cycling layer (investigations/osm-pois-bike-routes.md). Firmware that has
    // it answers the 0x08 POI listing; older firmware never does, so this stays
    // false for the connection and nothing cycling-specific is sent to it.
    var deviceSupportsPois by mutableStateOf(false); private set

    // Device map layers (map characteristic 0x09 get / 0x0A set; the device
    // answers [0xE0][u16 mask]). Bits: 0 bike routes, 1 cycleways & lanes,
    // 2 water, 3 toilets, 4 repair stations, 5 bike shops, 6 street names (src/map_view.h
    // MAP_LAYER_*). Kept per device: the last mask seen, whether that device
    // answers at all, and an edit made while disconnected (sent on the next
    // connect; last write wins).
    /** The device's map-layer mask as this app last knew it (live when connected). */
    var mapLayers by mutableStateOf(0x7F); private set
    /** The device (or, disconnected, the last one) has firmware with map layers. */
    var mapLayersSupported by mutableStateOf(false); private set

    @android.annotation.SuppressLint("MissingPermission")
    private fun layersDeviceKey(): String? = gatt?.device?.address ?: Prefs.mapLayersLastDevice

    private fun loadMapLayersState() {
        val k = layersDeviceKey() ?: return
        Prefs.mapLayersLastDevice = k
        mapLayers = (Prefs.mapLayersPending[k] ?: Prefs.mapLayersByDevice[k] ?: 0x7FL).toInt()
        mapLayersSupported = k in Prefs.mapLayersSupported
    }

    /** Ask the device for its mask (sent once the map characteristic notifies). */
    fun requestMapLayers() {
        if (linkReady) {
            if (has(Feature.FEATURE_MAP_LAYERS)) link.send(PhoneMsg.newBuilder().setGetMapLayers(GetMapLayers.getDefaultInstance()))
        } else {
            writeChar(mapChar, byteArrayOf(0x09))
        }
    }

    /** Set the device's mask; it answers (and echoes) with its own. */
    private fun sendMapLayers(mask: Int) {
        if (linkReady) {
            link.send(PhoneMsg.newBuilder().setSetMapLayers(MapLayers.newBuilder().setMask(mask)))
        } else {
            writeChar(mapChar, byteArrayOf(0x0A, (mask and 0xFF).toByte(), ((mask shr 8) and 0xFF).toByte()))
        }
    }

    private val mapLayersPath: Boolean
        get() = if (linkReady) has(Feature.FEATURE_MAP_LAYERS) else mapChar != null && mapLayersSupported

    /** Change the device's map layers: applied now when connected, otherwise
     *  remembered and sent on the next connect. */
    fun updateMapLayers(mask: Int) {
        mapLayers = mask
        val k = layersDeviceKey() ?: return
        if (mapLayersPath) {
            sendMapLayers(mask)
            Prefs.mapLayersByDevice = Prefs.mapLayersByDevice + (k to mask.toLong())
            Prefs.mapLayersPending = Prefs.mapLayersPending - k
        } else {
            Prefs.mapLayersPending = Prefs.mapLayersPending + (k to mask.toLong())
        }
    }

    private fun handleMapLayersNotify(mask: Int) {
        val k = layersDeviceKey() ?: return
        mapLayersSupported = true
        Prefs.mapLayersSupported = Prefs.mapLayersSupported + k
        val pending = Prefs.mapLayersPending[k]?.toInt()
        if (pending != null && pending != mask && (linkReady || mapChar != null)) {
            // An edit made while disconnected: it wins over the device's value.
            sendMapLayers(pending)
            mapLayers = pending
        } else {
            Prefs.mapLayersPending = Prefs.mapLayersPending - k
            mapLayers = mask
            Prefs.mapLayersByDevice = Prefs.mapLayersByDevice + (k to mask.toLong())
        }
    }
    var devicePoiIds by mutableStateOf<Set<String>>(emptySet()); private set
    private var poiIdsBuilding = mutableListOf<String>()
    private var poiSentAt: Map<String, Long> = emptyMap()
    private var flaggedTileIds: Set<String> = emptySet()
    private var tileSentAt: Map<String, Long> = emptyMap()

    /** The version of every tile and .poi this phone sent, per device
     *  (map/TileVersions.kt), compared with the CDN index for "update available"
     *  and to skip unchanged hexes. */
    private val tileVersions by lazy {
        com.raemond.opentrailpaper.map.DeviceTileVersions(java.io.File(app.filesDir, "device-tile-versions.tsv"))
    }
    private var versionsSavePending = false
    /** Coalesce the per-tile record writes of a download into one save a second. */
    private fun saveVersionsSoon() {
        if (versionsSavePending) return
        versionsSavePending = true
        main.postDelayed({ versionsSavePending = false; if (tileVersions.dirty) tileVersions.save() }, 1000)
    }

    /** The device the version records belong to: the connected one, or the last
     *  one (same key as the map-layer store). */
    val deviceKey: String? get() = layersDeviceKey()

    // The device's own version records (DeviceTileList), from the last versioned
    // list. They cover hexes whoever sent them, so they come before this phone's
    // records; empty on firmware that keeps none. Kept across a disconnect, like
    // deviceTileIds, but not across a restart (the next list brings them back).
    /** The device answered the tile list with versions on this connection: it
     *  keeps them, so tiles go to it with their record. */
    private var deviceKeepsVersions = false
    private var deviceTileRecords by mutableStateOf<Map<String, String>>(emptyMap())
    private var devicePoiRecords by mutableStateOf<Map<String, String>>(emptyMap())
    private var tileRecordsBuilding = HashMap<String, String>()
    private var poiRecordsBuilding = HashMap<String, String>()
    private var tileListVersioned = false
    private var poiListVersioned = false

    /** Version records for the current device, for the download's filters:
     *  the device's own where it has one, else what this phone sent. */
    val tileRecords: Map<String, String> get() = tileVersions.tiles(deviceKey) + deviceTileRecords
    val poiRecords: Map<String, String> get() = tileVersions.pois(deviceKey) + devicePoiRecords

    private fun tileRecord(id: String): String? =
        DeviceTileList.record(deviceTileRecords[id], tileVersions.tile(deviceKey, id))
    private fun poiRecord(id: String): String? =
        DeviceTileList.record(devicePoiRecords[id], tileVersions.poi(deviceKey, id))

    /**
     * The device's tile against the CDN index: the same hash is CURRENT; a
     * different hash, a phone-built tile or one with no record (on the device
     * or this phone) is an UPDATE; UNKNOWN when the index has no entry
     * (unreachable, not pre-built, built empty).
     */
    fun tileVersionState(id: String): PrebuiltTiles.VersionState =
        PrebuiltTiles.state(
            tileRecord(id),
            PrebuiltTiles.tileHash(com.raemond.opentrailpaper.map.CdnVersions.entry(id)),
        )

    /** The device's .poi against the CDN index (same rules as tiles). */
    fun poiVersionState(id: String): PrebuiltTiles.VersionState =
        PrebuiltTiles.state(
            poiRecord(id),
            PrebuiltTiles.poiHash(com.raemond.opentrailpaper.map.CdnVersions.entry(id)),
        )

    /** On the device. A tile there is never re-sent on its own — even one built
     *  before the bike-route flags; the rider chooses that (Redownload). */
    fun tileIsCurrent(id: String): Boolean = id in deviceTileIds

    /**
     * On the device, on firmware that draws the cycling layer, but not sent by
     * this phone with the bike-route flags — so it most likely predates them.
     * Only informs the "redownload to add them" hint; a tile from the website
     * ZIP or another phone may already have them. A tile the device has a
     * version record for was sent by an app that sends them, so after them.
     */
    fun tilePredatesCycling(id: String): Boolean =
        deviceSupportsPois && id in deviceTileIds && id !in flaggedTileIds && id !in deviceTileRecords

    /**
     * On the device, and Redownload would bring something new. With a CDN index
     * entry, exactly when the hash differs from what this phone sent
     * ([tileVersionState]). Without one, the heuristic: it predates the
     * bike-route data, or this phone sent it more than [TILE_REFRESH_AGE_MS] ago.
     * Drawn ochre/hatched on the Maps screen and counted as "updates".
     */
    fun tileNeedsUpdate(id: String): Boolean {
        if (id !in deviceTileIds) return false
        return when (tileVersionState(id)) {
            PrebuiltTiles.VersionState.CURRENT -> false
            PrebuiltTiles.VersionState.UPDATE -> true
            PrebuiltTiles.VersionState.UNKNOWN -> tileNeedsUpdateByAge(id)
        }
    }

    /** The pre-CDN heuristic behind [tileNeedsUpdate]. */
    fun tileNeedsUpdateByAge(id: String): Boolean {
        if (id !in deviceTileIds) return false
        if (tilePredatesCycling(id)) return true
        // When this phone sent it, else when the device says it was built.
        val at = tileSentAt[id] ?: PrebuiltTiles.phoneBuiltAt(deviceTileRecords[id]) ?: return false
        return System.currentTimeMillis() - at > TILE_REFRESH_AGE_MS
    }

    /** The POI drop drawn on an on-device hex: none on firmware without the POI
     *  layer, filled when the device has fresh POIs, hollow otherwise. */
    fun poiMark(id: String): com.raemond.opentrailpaper.map.HexPoiMark = when {
        !deviceSupportsPois || id !in deviceTileIds -> com.raemond.opentrailpaper.map.HexPoiMark.NONE
        poiNeedsSend(id) -> com.raemond.opentrailpaper.map.HexPoiMark.MISSING
        else -> com.raemond.opentrailpaper.map.HexPoiMark.PRESENT
    }

    /** The tile's POIs should go to the device: it can draw them, and it has
     *  none for this tile, or the CDN has a different .poi than the one sent
     *  ([poiVersionState]). Without a CDN entry: this phone sent them more than
     *  PoiCache.MAX_AGE_MS ago. */
    fun poiNeedsSend(id: String): Boolean {
        if (!deviceSupportsPois) return false
        if (id !in devicePoiIds) return true
        return when (poiVersionState(id)) {
            PrebuiltTiles.VersionState.CURRENT -> false
            PrebuiltTiles.VersionState.UPDATE -> true
            PrebuiltTiles.VersionState.UNKNOWN -> {
                val at = poiSentAt[id] ?: return false            // someone else's: leave it
                System.currentTimeMillis() - at > PoiCache.MAX_AGE_MS
            }
        }
    }

    /**
     * The device's dashboard config — the page carousel — as the text of
     * /config/dashboard.cfg: live while connected, the cached copy from the
     * last connection when not. null only if this device's layout has never
     * been read, which is how the editor knows to show "connect to edit"
     * rather than an invented default that would overwrite the rider's real one.
     */
    var dashConfig by mutableStateOf<DashConfig?>(null); private set

    /**
     * Content pages (the map page not counted) the device holds: its
     * DeviceHello.dash_max_pages over the link, [DashConfig.MAX_PAGES] on
     * legacy firmware. Remembered per device, so the editor offline offers
     * what the device will take.
     */
    var dashMaxPages by mutableStateOf(DashConfig.MAX_PAGES); private set

    private fun noteDashMaxPages(n: Int) {
        val pages = if (n > 0) n.coerceAtMost(DashConfig.PARSE_MAX_PAGES) else DashConfig.MAX_PAGES
        dashMaxPages = pages
        val k = settingsDeviceId.takeIf { it != DeviceSettingsCache.UNPAIRED } ?: return
        Prefs.dashMaxPagesByDevice = Prefs.dashMaxPagesByDevice + (k to pages.toLong())
    }

    /** The rider's offline layout, while it waits for the device. */
    var pendingDashConfig by mutableStateOf<DashConfig?>(null); private set

    /**
     * A layout write has gone unanswered for a few seconds: the device holds
     * it until the SD card is free (a ride is recording). Not a failure.
     */
    var dashWaitingForDevice by mutableStateOf(false); private set

    /** What the editor edits: the unsynced layout, else the device's. */
    val dashTarget: DashConfig? get() = pendingDashConfig ?: dashConfig

    /** First data page, for thumbnails (RideScreen's dashboard card). */
    val dashLayout: DashLayout? get() = dashTarget?.firstFields

    // MARK: offline settings state

    /** The device the cache belongs to (see [setCurrentDevice]). */
    var settingsDeviceId = DeviceSettingsCache.UNPAIRED; private set

    /** Last-known device values, unsynced edits, and the layout. */
    var settingsCache by mutableStateOf(DeviceSettingsCache()); private set

    /** Anything edited in the app the device hasn't acknowledged yet. */
    val hasPendingSync: Boolean get() = settingsCache.hasPending

    /** One-line note after a sync replaced a change made on the device. */
    var settingsSyncNote by mutableStateOf<String?>(null); private set

    /** Offline layout edit vs. a layout that also changed on the device. */
    data class DashConflict(val phone: DashConfig, val device: DashConfig, val editedAt: Long)
    var dashConflict by mutableStateOf<DashConflict?>(null); private set

    // Per-link sync state: nothing is pushed until the device's own values
    // have been read on THIS connection.
    private var settingsSeenThisLink = false
    private var settingsWriteInFlight: Map<String, Int>? = null
    private var settingsWriteFailedThisLink = false
    private var dashSeenThisLink = false
    private var dashWriteInFlight: String? = null
    private var dashWriteFailedThisLink = false
    private var demoOfflineSettings = false

    /**
     * Screenshot/emulator demo (iOS: -demo-dash): hold the device's default
     * config so the dashboard editor works with no head unit in range. Send
     * still compares-and-enables, and the write lands nowhere — dashChar is
     * null — which is exactly a demo's contract.
     */
    fun enableDashDemo() { dashConfig = DashConfig.deviceDefault }

    /**
     * Screenshot demo (iOS: -demo-offline-settings): a device seen before,
     * disconnected now, with backlight and FTP changed in the app since.
     * Not persisted.
     */
    fun enableOfflineSettingsDemo() {
        demoOfflineSettings = true
        val now = System.currentTimeMillis()
        settingsCache = DeviceSettingsCache(
            device = DeviceSettingsValues.decode(
                byteArrayOf(0xFA.toByte(), 0, 0x5C, 0xFE.toByte(), 0, 2, 1, 1),
            ),
            pending = mapOf("backlight" to PendingEdit(0, now), "ftp" to PendingEdit(265, now)),
            dashText = DashConfig.deviceDefault.configText,
        )
        dashConfig = DashConfig.deviceDefault
        applyEffectiveSettings()
    }

    // MARK: Meshtastic
    //
    // The device is the node; this app is its keyboard and screen. Everything
    // here was streamed off the device, so a phone that has been away still sees
    // what arrived while it was gone.

    var meshState by mutableStateOf(MeshState()); private set
    var meshMessages by mutableStateOf<List<MeshMessage>>(emptyList()); private set
    var meshNodes by mutableStateOf<List<MeshNode>>(emptyList()); private set
    var meshChannels by mutableStateOf<List<MeshChannel>>(emptyList()); private set
    var meshPresets by mutableStateOf<List<MeshPreset>>(emptyList()); private set
    var meshRegions by mutableStateOf<List<MeshRegion>>(emptyList()); private set
    var meshStats by mutableStateOf(MeshStats()); private set

    /** The device refused the last send — radio off, or its outbox is full. */
    var meshSendRejected by mutableStateOf(false); private set

    /** Whether this firmware has the mesh at all (the characteristic, or FEATURE_MESH). */
    val meshSupported: Boolean get() = if (linkReady) has(Feature.FEATURE_MESH) else meshChar != null

    /** Whether Mesh has something to talk to. */
    val meshAttached: Boolean get() = state == ConnState.CONNECTED && meshSupported

    /** Whether a transfer wants the screen kept awake; MainActivity applies it. */
    var keepScreenOn by mutableStateOf(false); private set

    var lastAidingSent by mutableStateOf<Long?>(null); private set

    // MARK: plumbing

    private val main = Handler(Looper.getMainLooper())
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)

    private var gatt: RadioGatt? = null
    private var device: RadioDevice? = null
    private val queue = GattQueue()

    // MARK: phone link (docs/ble-link.md)
    //
    // Firmware with service b1c51000 gets every feature over one protobuf
    // channel (link/LinkClient.kt); without it, or when Hello goes
    // unanswered, the legacy characteristics below. Decided per connection.

    private enum class LinkMode { NONE, HANDSHAKE, LINK, LEGACY }
    private var linkMode = LinkMode.NONE
    private var linkRx: BluetoothGattCharacteristic? = null
    private var linkTx: BluetoothGattCharacteristic? = null

    /** The link is up on this connection: every feature goes through it. */
    var linkReady by mutableStateOf(false); private set

    /** What the device said about itself in DeviceHello (null: legacy or not connected). */
    var deviceHello by mutableStateOf<DeviceHello?>(null); private set
    private var linkFeatures by mutableStateOf<Set<Feature>>(emptySet())

    /** The device listed [f] in its DeviceHello on this connection. */
    fun has(f: Feature): Boolean = linkReady && f in linkFeatures

    private val liveFrameFlow = MutableStateFlow<LiveFrame?>(null)

    /**
     * The device's live state (link firmware only): RIDE always, plus the
     * topics asked for with [setLiveTopics]. null when not connected over the link.
     */
    val liveFrame: StateFlow<LiveFrame?> = liveFrameFlow.asStateFlow()

    /** The track the device's AMS reports (iOS phones); empty otherwise. */
    var deviceMediaTrack by mutableStateOf<MediaTrack?>(null); private set

    private val link: LinkClient = LinkClient(
        transport = object : LinkTransport {
            override val maxWrite: Int get() = max(20, mtu - 3)
            override fun write(fragment: ByteArray, withoutResponse: Boolean, done: (Boolean) -> Unit) {
                val c = linkRx ?: return done(false)
                queue.enqueue(
                    GattQueue.Op.Write(
                        c, fragment,
                        if (withoutResponse) BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                        else BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT,
                        done,
                    ),
                )
            }
        },
        clock = LinkClock { ms, block ->
            val r = Runnable(block)
            main.postDelayed(r, ms)
            Cancellable { main.removeCallbacks(r) }
        },
        log = { android.util.Log.i(LINK_TAG, it) },
    ).also {
        it.listener = object : LinkClient.Listener {
            override fun onReady(hello: DeviceHello) = onLinkReady(hello)
            override fun onFallback(reason: String) = onLinkFallback(reason)
            override fun onMessage(msg: DeviceMsg) = onLinkMessage(msg)
        }
    }

    private var settingsChar: BluetoothGattCharacteristic? = null
    private var statusChar: BluetoothGattCharacteristic? = null
    private var routeChar: BluetoothGattCharacteristic? = null
    private var ridesChar: BluetoothGattCharacteristic? = null
    private var otaChar: BluetoothGattCharacteristic? = null
    private var sensorsChar: BluetoothGattCharacteristic? = null
    private var mapChar: BluetoothGattCharacteristic? = null
    private var dashChar: BluetoothGattCharacteristic? = null
    private var meshChar: BluetoothGattCharacteristic? = null
    private var mediaChar: BluetoothGattCharacteristic? = null
    private var workoutChar: BluetoothGattCharacteristic? = null

    /** Feeds the device's MUSIC page and answers its transport buttons. */
    private val mediaRemote by lazy { MediaRemote(app, this) }

    // Streamed lists arrive one item per notification and are published only on
    // the end marker, so the UI never sees a half-built list.
    private val meshMessagesBuilding = ArrayList<MeshMessage>()
    private val meshNodesBuilding = ArrayList<MeshNode>()
    private val meshChannelsBuilding = ArrayList<MeshChannel>()
    private val meshPresetsBuilding = ArrayList<MeshPreset>()
    private val meshRegionsBuilding = ArrayList<MeshRegion>()

    /** Negotiated ATT payload; one byte of every packet is the opcode. */
    private var mtu = 23
    private val maxPayload: Int get() = max(20, mtu - 3)
    private val chunkSize: Int get() = maxPayload - 1

    private var scanning = false

    // Transfer state
    private var otaData: ByteArray = ByteArray(0)
    private var otaSentBytes = 0
    private var otaCommitSent = false
    private var otaTargetVersion = ""
    private var otaWatchdog: Job? = null

    private var mapData: ByteArray = ByteArray(0)
    private var mapSentBytes = 0
    private var mapEndSent = false

    /** [version]: its record (PrebuiltTiles.cdnRecord); null = built on this
     *  phone, recorded as phoneRecord() when the device saves it. */
    private class TileJob(val id: String, val data: ByteArray, val poi: Boolean, val version: String?)
    private var tileQueue = ArrayDeque<TileJob>()
    private var currentTileId: String? = null
    private var currentIsPoi = false
    private var currentVersion: String? = null
    private var resendAll = false                   // this job is a Redownload
    // BLE side of the download timing (see DownloadStats).
    private var tileJobStarted = 0L
    private var tileJobBytes = 0L
    private var tileJobFailed = false
    /** RESULT_BUSY answers in a row for this job's tiles (LinkClient retries each first). */
    private var tileBusyStreak = 0
    private var tilesMoreComing = false
    private var tileIdsBuilding = mutableListOf<String>()

    private var deviceMapsBuilding = mutableListOf<DeviceMap>()
    private var sensorsBuilding = mutableListOf<BikeSensor>()
    private var logsBuilding = mutableListOf<LogFile>()
    // Device ride-list entries collect here and replace `rides` only when the
    // list completes, so a refresh doesn't blank the Rides tab mid-fetch.
    private var ridesBuilding = mutableListOf<RideFile>()

    // Download reassembly
    private var dlBuffer = java.io.ByteArrayOutputStream()
    private var dlExpected = 0
    private var dlName = ""
    private var dlNextSeq = 0

    /**
     * Ride and log transfers share ONE device-side streamer and one receive
     * buffer here, so exactly one may be in flight. Asking for a second file
     * mid-transfer used to reset the buffer under the running stream: the tail
     * of file A landed in the buffer and was then written out under file B's
     * name, so B was saved corrupt (and cached, so it never re-downloaded) and
     * A was never saved at all. Requests are queued and run strictly serially.
     */
    private sealed interface Transfer {
        val displayName: String

        val transferId: String
            get() = "ble.download.${if (this is Log) "log" else "ride"}.$displayName"

        data class Ride(val name: String) : Transfer {
            override val displayName get() = name
        }

        /** [name] empty = today's rolling diag.log. */
        data class Log(val name: String) : Transfer {
            override val displayName get() = name.ifEmpty { "diag" }
        }
    }

    private val dlQueue = ArrayDeque<Transfer>()
    private var dlActive: Transfer? = null
    private var dlWatchdog: Job? = null
    private var dlLastActivity = 0L
    // List commands share the device's one request slot with transfers, so they
    // wait for the queue to drain rather than clobbering it.
    private var listRefreshPending = false
    private var logListPending = false

    // Location aiding
    private val locationManager =
        app.getSystemService(Context.LOCATION_SERVICE) as LocationManager?
    var backgroundRideGps by mutableStateOf(Prefs.backgroundRideGps); private set
    var rideServiceUnavailable by mutableStateOf(false); private set
    internal var rideServiceRequested = false
        private set
    private var rideService: RideLocationService? = null
    private var appVisible = false
    private var promptShown = false
    private var locationPolicy = RideLocationPolicy()
    private var locationMode = RideLocationPolicy.Mode.OFF
    private var locationDeadline = Long.MAX_VALUE
    private var locationWatchdog: Job? = null
    private var sawStatusSinceConnect = false
    /// The link came up this attempt (STATE_CONNECTED). A connect that never
    /// got that far never reached the device, so it is no refusal.
    private var linkUpSinceConnect = false

    /** Most recent phone fix, so the map screens can frame the user. */
    var lastLocation by mutableStateOf<Location?>(null); private set

    /** Adapter on/off and bond changes (Android: the two broadcasts), on main. */
    private val radioListener = object : Radio.Listener {
        override fun onAdapterStateChanged() {
            main.post { this@BleManager.onAdapterStateChanged() }
        }

        override fun onBondStateChanged(address: String?, bond: Int) {
            main.post { this@BleManager.onBondStateChanged(address, bond) }
        }
    }

    /**
     * MUST be declared above `init`, and that is not a style preference.
     *
     * Property initialisers run in declaration order, and init reaches
     * refreshPermissions() -> startCentral() -> startScan(). On the one path
     * where the permissions are ALREADY granted and the radio is already on —
     * every cold start for a returning user — this used to be read before its
     * initialiser had run, and BluetoothLeScanner rejects a null callback with
     * IllegalArgumentException, taking the process down before the first frame.
     *
     * `by lazy` does NOT fix this: the Lazy delegate is itself a field
     * initialised in declaration order, so it is null at exactly the same point.
     * Position is the fix.
     */
    // MARK: fixed pairing
    //
    // An OpenTrailPaper belongs to one phone (firmware ble_server.cpp): the
    // first to pair owns it until the rider unpairs on the device, and any
    // other phone is disconnected the moment it tries to pair. The app's half:
    // remember WHICH device is ours and only connect to that one, skip devices
    // that advertise they belong to another phone, and when a device turns us
    // away, say why and how to fix it.
    //
    // Declared above `init` for the same reason as scanCallback below: init
    // reaches startScan(), which reads all of these.

    /**
     * REFUSED: the device turned this phone away (paired with another phone,
     * or this one forgot it) — we stop reconnecting until the rider retries or
     * the device advertises that it is unpaired. PAIRING_FAILED: a bond
     * attempt was cancelled or the code was wrong; one dialog, not a loop.
     */
    enum class PairingIssue { PAIRED_ELSEWHERE, NOT_RECOGNISED, REFUSED, PAIRING_FAILED }

    /** Why the device won't have us — drives the one pairing dialog. */
    var pairingIssue by mutableStateOf<PairingIssue?>(null)

    /** MAC of OUR device, set once it has delivered data over a bonded link. */
    var pairedDeviceAddress by mutableStateOf(Prefs.pairedDeviceAddress); private set
    var pairedDeviceName by mutableStateOf(Prefs.pairedDeviceName); private set

    /** Devices that turned us away (or were forgotten) this session. */
    private val rejectedAddresses = mutableSetOf<String>()
    /**
     * Paired-to-someone devices seen while looking for a first device. If
     * nothing unpaired shows up we try ONE of them: after a reinstall the app
     * has forgotten the device but Android may still hold the bond, and then
     * the device lets us straight in.
     */
    private val pairedElsewhereSeen = LinkedHashMap<String, RadioDevice>()
    private var fallbackJob: Job? = null
    private var onFallbackAttempt = false
    private var forgetting = false
    /** Connections in a row that ended before the device sent any status. */
    private var barrenConnects = 0
    /** Waiting for Android to finish bonding before the GATT session starts. */
    private var awaitingBond: RadioGatt? = null

    // Admission bookkeeping, per link. The firmware lets nothing through
    // without an authenticated (passkey, Secure Connections) bond, and drops
    // a phone it won't have with HCI reason 0x05 before any pairing dialog.
    /** The first protected read on this link succeeded: the device has us. */
    private var admittedSinceConnect = false
    /** A GATT op on this link failed with insufficient authentication/encryption. */
    private var authFailedSinceConnect = false
    /** Android's bond attempt on this link ended in BOND_NONE. */
    private var bondFailedSinceConnect = false
    private var admissionWatchdog: Job? = null
    /**
     * The device that refused us. No autoConnect, no retries while set — a
     * reconnect would just be refused again, and on Android each one can pop
     * the system pairing dialog. Cleared by [retryConnection], [forgetDevice],
     * or the device advertising that it is unpaired.
     */
    private var refusedAddress: String? = null
    /**
     * Whether an unpaired advertisement lifts [refusedAddress]. True for a
     * refusal; false after a failed pairing, where the device is unpaired all
     * along and lifting it would walk straight back into createBond.
     */
    private var refusalLiftsOnUnpaired = true
    private var lastRefusedScanLog = 0L
    /** Last advertised paired flag per address (null: firmware without it). */
    private val advertisedPaired = HashMap<String, Boolean?>()

    private val scanCallback = object : Radio.ScanListener {
        override fun onResult(device: RadioDevice, mfgFFFF: ByteArray?) {
            val pairedFlag = advertisesPaired(mfgFFFF)
            main.post {
                advertisedPaired[device.address] = pairedFlag
                if (gatt != null) return@post
                val dev = device
                val saved = pairedDeviceAddress
                if (refusedAddress != null && dev.address.equals(refusedAddress, ignoreCase = true)) {
                    if (System.currentTimeMillis() - lastRefusedScanLog > 5000) {
                        lastRefusedScanLog = System.currentTimeMillis()
                        android.util.Log.i(
                            "Pairing",
                            "scan: refused device advertises paired=$pairedFlag " +
                                "liftsOnUnpaired=$refusalLiftsOnUnpaired bond=${dev.bondState}",
                        )
                    }
                    // It turned us away. Only an UNPAIRED advertisement means
                    // it would have us now; then any bond Android still holds
                    // for it is stale (the device kept none) and would only
                    // fail encryption, so drop it and pair fresh.
                    if (pairedFlag != false || !refusalLiftsOnUnpaired) return@post
                    refusedAddress = null
                    if (pairingIssue == PairingIssue.REFUSED) pairingIssue = null
                    if (dev.bondState == BluetoothDevice.BOND_BONDED) removeBond(dev)
                    rejectedAddresses.remove(dev.address)
                }
                if (saved != null) {
                    // Fixed pairing: ours or nothing.
                    if (!dev.address.equals(saved, ignoreCase = true)) return@post
                    // Ours, but Android no longer holds the bond (removed in
                    // Bluetooth settings) while the device still holds its
                    // half: it would refuse us, and connecting would only
                    // start createBond. Refused without connecting.
                    if (pairedFlag == true && dev.bondState != BluetoothDevice.BOND_BONDED) {
                        refusedAddress = dev.address
                        refusalLiftsOnUnpaired = true
                        pairingIssue = PairingIssue.REFUSED
                        return@post
                    }
                } else {
                    if (dev.address in rejectedAddresses) return@post
                    // Paired to someone — unless that someone is this phone
                    // (Android still holds the bond, e.g. after a reinstall).
                    if (pairedFlag == true && dev.bondState != BluetoothDevice.BOND_BONDED) {
                        pairedElsewhereSeen[dev.address] = dev
                        return@post
                    }
                }
                fallbackJob?.cancel()
                stopScan()
                connect(dev)
            }
        }

        override fun onFailed(errorCode: Int) {
            main.post {
                scanning = false
                state = ConnState.IDLE
            }
        }
    }


    private fun onAdapterStateChanged() {
        val on = radio.isEnabled
        bluetoothPoweredOn = on
        bluetoothReady = on && bluetoothPermission.isGranted
        if (on) {
            if (bluetoothPermission.isGranted && gatt == null) startScan()
        } else {
            state = ConnState.POWERED_OFF
            teardownConnection(reconnect = false)
        }
    }

    // MARK: permissions

    private fun granted(perm: String) =
        ContextCompat.checkSelfPermission(app, perm) == PackageManager.PERMISSION_GRANTED

    /**
     * Re-read both permissions. Called when the app comes back to the
     * foreground, because the user may have just changed them in system Settings
     * and nothing reports that while we're backgrounded.
     *
     * [permanentlyDenied] comes from the Activity: Android, unlike iOS, has no
     * API that distinguishes "never asked" from "asked and refused forever", so
     * the caller pairs a remembered "we have asked" flag with
     * `shouldShowRequestPermissionRationale`. Getting this wrong is what turns a
     * fixable refusal into a screen with no way forward.
     */
    fun refreshPermissions(permanentlyDenied: Set<String> = emptySet()) {
        val fine = Manifest.permission.ACCESS_FINE_LOCATION
        locationAuthorized = granted(fine)
        locationPermission = when {
            locationAuthorized -> PermissionState.GRANTED
            fine in permanentlyDenied -> PermissionState.DENIED
            else -> PermissionState.NOT_DETERMINED
        }

        bluetoothPermission = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val connect = Manifest.permission.BLUETOOTH_CONNECT
            val scan = Manifest.permission.BLUETOOTH_SCAN
            when {
                granted(connect) && granted(scan) -> PermissionState.GRANTED
                connect in permanentlyDenied || scan in permanentlyDenied -> PermissionState.DENIED
                else -> PermissionState.NOT_DETERMINED
            }
        } else {
            // Pre-12 the Bluetooth permissions are install-time, but a scan is
            // refused without location — so that IS the Bluetooth permission
            // here, and reporting it as granted would leave a scan that silently
            // returns nothing with nothing on screen to explain it.
            if (!radio.available) PermissionState.UNAVAILABLE else locationPermission
        }

        bluetoothPoweredOn = radio.isEnabled
        bluetoothReady = bluetoothPoweredOn && bluetoothPermission.isGranted
        // Permission granted while we were away: bring the radio up now, so the
        // device connects without the user having to hunt for a button.
        if (bluetoothPermission.isGranted) startCentral()
        if (sawStatusSinceConnect) reconcileLocation()
    }

    /** Onboarding / Settings: bring Bluetooth up once it's allowed. */
    fun startCentral() {
        if (!bluetoothPermission.isGranted || !radio.isEnabled) return
        if (gatt == null && !scanning) startScan()
    }

    // MARK: scanning + connection

    fun startScan() {
        if (!radio.canScan) return
        if (!bluetoothPermission.isGranted || !radio.isEnabled) return
        if (scanning || gatt != null) return
        // Our device, known: no scan. autoConnect has no timeout and fires the
        // moment it is in range — the same path every reconnect takes. Not
        // while it is refusing us: scan instead, and watch its advertisement
        // for the paired flag to clear (see scanCallback).
        pairedDeviceAddress?.takeIf { !it.equals(refusedAddress, ignoreCase = true) }?.let { saved ->
            val dev = radio.remoteDevice(saved)
            // Only while Android still holds the bond: without it, connecting
            // means createBond, and the advertisement (scan below) has to say
            // first whether the device would have us.
            if (dev != null && dev.bondState == BluetoothDevice.BOND_BONDED) {
                device = dev
                state = ConnState.CONNECTING
                gatt = dev.connectGatt(true, gattCallback)
                queue.attach(gatt)
                return
            }
        }
        scanning = true
        state = ConnState.SCANNING
        radio.startScan(BikeUuid.service, scanCallback)
        if (pairedDeviceAddress == null) armPairedFallback()
    }

    /**
     * Looking for a first device and only paired-to-someone ones answer: after
     * a few seconds, try one of them once (see [pairedElsewhereSeen]).
     */
    private fun armPairedFallback() {
        fallbackJob?.cancel()
        fallbackJob = scope.launch {
            while (isActive) {
                delay(6000)
                if (!scanning || gatt != null || pairedDeviceAddress != null) return@launch
                val hit = pairedElsewhereSeen.entries.firstOrNull { it.key !in rejectedAddresses }
                    ?: continue
                rejectedAddresses.add(hit.key)   // one try per session, success or not
                onFallbackAttempt = true
                stopScan()
                connect(hit.value)
                return@launch
            }
        }
    }

    /** Remember the connected device as OURS — it just admitted our bond. */
    private fun rememberPairedDevice() {
        val dev = device ?: return
        onFallbackAttempt = false
        pairingIssue = null
        barrenConnects = 0
        rejectedAddresses.remove(dev.address)
        if (pairedDeviceAddress.equals(dev.address, ignoreCase = true)) return
        pairedDeviceAddress = dev.address
        pairedDeviceName = runCatching { dev.name }.getOrNull()
        Prefs.pairedDeviceAddress = pairedDeviceAddress
        Prefs.pairedDeviceName = pairedDeviceName
    }

    /**
     * Settings › Unpair: while connected, tell the device to drop this phone
     * ([0xFE 0x55] on settings — the same as Paired Devices › Phone › Unpair
     * on the panel), then forget it here, which also removes Android's bond.
     * Not connected: forget here only.
     */
    fun unpairDevice() {
        // The legacy FE 55 is still accepted in link mode; it is the way to
        // unpair firmware whose link lacks FEATURE_UNPAIR.
        val c = settingsChar ?: gatt?.getService(BikeUuid.service)?.getCharacteristic(BikeUuid.settings)
        if (state != ConnState.CONNECTED || (c == null && !has(Feature.FEATURE_UNPAIR))) { forgetDevice(); return }
        if (has(Feature.FEATURE_UNPAIR)) {
            link.send(PhoneMsg.newBuilder().setUnpair(Unpair.getDefaultInstance()))
        } else {
            writeChar(c, byteArrayOf(0xFE.toByte(), 0x55))
        }
        // The device drops the link once it has acted; give the write a moment.
        main.postDelayed({ forgetDevice() }, 1500)
    }

    /**
     * The rider asked to try again after a refusal or a failed pairing (they
     * unpaired on the device, or want another go at the code).
     */
    fun retryConnection() {
        refusedAddress = null
        pairingIssue = null
        barrenConnects = 0
        if (gatt != null) return
        stopScan()
        startScan()
    }

    /**
     * Settings › Forget this device: stop connecting to it, remove Android's
     * bond (so a later re-pair starts clean) and look for a device to pair
     * with. The device keeps ITS half until the rider unpairs on the device.
     */
    fun forgetDevice() {
        val addr = pairedDeviceAddress ?: device?.address
        pairedDeviceAddress = null
        pairedDeviceName = null
        Prefs.pairedDeviceAddress = null
        Prefs.pairedDeviceName = null
        rides = emptyList()   // not ours any more; its saved list returns if it's re-paired
        pairingIssue = null
        barrenConnects = 0
        refusedAddress = null
        pairedElsewhereSeen.clear()
        onFallbackAttempt = false
        rejectedAddresses.clear()
        if (addr != null) {
            // Drop Android's keys — they would only fail against a device that
            // has been (or will be) unpaired. NOT blocked for the session:
            // with fixed pairing, Forget is how the rider starts over, usually
            // right after unpairing on the device, and blocking it left the
            // app scanning past its own device until a restart (2026-10-11).
            // The scan adopts it only once it advertises unpaired; still
            // paired, it gets the paired-elsewhere path and its dialog.
            radio.remoteDevice(addr)?.let(::removeBond)
        }
        if (gatt != null) {
            forgetting = true
            gatt?.disconnect()
            // A pending autoConnect never reports a disconnect: tear it down here.
            if (state != ConnState.CONNECTED) {
                forgetting = false
                device = null
                teardownConnection(reconnect = false)
                startScan()
            }
        } else {
            stopScan()
            startScan()
        }
    }

    private fun onBondStateChanged(address: String?, bond: Int) {
        val g = awaitingBond ?: return
        if (address == null || !address.equals(g.device.address, ignoreCase = true)) return
        when (bond) {
            BluetoothDevice.BOND_BONDED -> {
                awaitingBond = null
                startGattSession(g)
            }
            BluetoothDevice.BOND_NONE -> {
                // Pairing failed: cancelled, wrong code, or the device refused
                // us (it's paired with another phone). The device drops a
                // refused link itself; don't sit on one it didn't. Noted so
                // handleDisconnect doesn't autoConnect straight into another
                // createBond — which is another system pairing dialog.
                awaitingBond = null
                bondFailedSinceConnect = true
                g.disconnect()
            }
        }
    }

    /** MTU first, then discovery — every chunk size derives from the MTU. */
    private fun startGattSession(g: RadioGatt) {
        state = ConnState.CONNECTING
        // A link that never gets admitted (keys the device doesn't hold, a
        // read that never answers) must not sit on "Connecting…" forever, nor
        // on the device's one phone slot. The firmware gives a paired link
        // 20 s; drop ours a little after, and let handleDisconnect judge it.
        admissionWatchdog?.cancel()
        admissionWatchdog = scope.launch {
            delay(25_000)
            if (!admittedSinceConnect && gatt === g) g.disconnect()
        }
        queue.reset(g)
        queue.enqueue(GattQueue.Op.Mtu(517))
        g.discoverServices()
    }

    private fun stopScan() {
        if (!scanning) return
        scanning = false
        runCatching { radio.stopScan(scanCallback) }
    }

    private fun connect(target: RadioDevice) {
        if (target.address.equals(refusedAddress, ignoreCase = true)) return
        device = target
        // Settings cache and offline edits are keyed by this identity.
        setCurrentDevice(target.address)
        state = ConnState.CONNECTING
        gatt = target.connectGatt(false, gattCallback)
        queue.attach(gatt)
    }

    fun disconnect() {
        gatt?.disconnect()
    }

    private val gattCallback = object : RadioGattCallback {
        override fun onConnectionStateChange(g: RadioGatt, statusCode: Int, newState: Int) {
            main.post {
                when (newState) {
                    BluetoothProfile.STATE_CONNECTED -> {
                        linkUpSinceConnect = true
                        // Fixed pairing: every characteristic needs an
                        // encrypted link, so bond BEFORE touching any. Left to
                        // the first read, Android's retry-after-pairing is
                        // patchy across versions and the read just fails.
                        // Bonded already: Android encrypts on connect.
                        if (g.device.bondState == BluetoothDevice.BOND_BONDED) {
                            // Bigger ATT payload first: every transfer's chunk
                            // size is derived from it, and negotiating after
                            // the pumps start would change it mid-stream.
                            startGattSession(g)
                        } else {
                            queue.attach(g)
                            awaitingBond = g
                            // The panel is showing (or about to show) the code.
                            state = ConnState.PAIRING
                            if (g.device.bondState != BluetoothDevice.BOND_BONDING) {
                                g.device.createBond()
                            }
                        }
                    }

                    BluetoothProfile.STATE_DISCONNECTED -> handleDisconnect(statusCode)
                }
            }
        }

        override fun onMtuChanged(g: RadioGatt, newMtu: Int, statusCode: Int) {
            main.post {
                if (statusCode == BluetoothGatt.GATT_SUCCESS) mtu = newMtu
                queue.complete(statusCode == BluetoothGatt.GATT_SUCCESS)
            }
        }

        override fun onServicesDiscovered(g: RadioGatt, statusCode: Int) {
            main.post {
                if (servicesChanged) {
                    servicesChanged = false
                    if (rebindAfterServiceChanged(g)) return@post
                }
                bindCharacteristics(g)
            }
        }

        // The device indicates Service Changed once per boot (so a firmware
        // update's new services reach a phone that cached the old table), and
        // usually just after this phone has subscribed. Android then drops its
        // cached table: the characteristics bound on connect are dead and the
        // device's notifications stop reaching the app — replies time out
        // (sends look refused) and incoming mesh messages never show. Discover
        // again and subscribe again, as iOS does (didModifyServices).
        override fun onServiceChanged(g: RadioGatt) {
            main.post {
                if (gatt !== g) return@post
                android.util.Log.i(LINK_TAG, "service changed: rediscovering")
                servicesChanged = true
                g.discoverServices()
            }
        }

        override fun onCharacteristicWrite(
            g: RadioGatt,
            ch: BluetoothGattCharacteristic,
            statusCode: Int,
        ) {
            main.post {
                noteAuthFailure(statusCode)
                queue.complete(statusCode == BluetoothGatt.GATT_SUCCESS)
            }
        }

        override fun onDescriptorWrite(
            g: RadioGatt,
            d: BluetoothGattDescriptor,
            statusCode: Int,
        ) {
            main.post {
                noteAuthFailure(statusCode)
                queue.complete(statusCode == BluetoothGatt.GATT_SUCCESS)
                // A refused CCCD write subscribed nothing: asking for a reply
                // that can only arrive as a notification would be wasted.
                if (statusCode == BluetoothGatt.GATT_SUCCESS) onNotifyEnabled(d.characteristic.uuid)
            }
        }

        // Both of Android's read callbacks (pre- and post-API 33) land here,
        // the value already copied off the binder thread (Radio.kt).
        override fun onCharacteristicRead(
            g: RadioGatt,
            ch: BluetoothGattCharacteristic,
            value: ByteArray,
            statusCode: Int,
        ) {
            val copy = value
            main.post {
                if (g !== gatt) return@post
                noteAuthFailure(statusCode)
                queue.complete(statusCode == BluetoothGatt.GATT_SUCCESS)
                if (statusCode == BluetoothGatt.GATT_SUCCESS) onProtectedRead(ch.uuid)
                if (statusCode == BluetoothGatt.GATT_SUCCESS) dispatch(ch.uuid, copy)
            }
        }

        override fun onCharacteristicChanged(
            g: RadioGatt,
            ch: BluetoothGattCharacteristic,
            value: ByteArray,
        ) {
            val copy = value
            main.post { if (g === gatt) dispatch(ch.uuid, copy) }
        }
    }

    // After every callback object it can reach: init -> refreshPermissions ->
    // startScan connects straight to a bonded device, and a gattCallback
    // declared below this block would still be null (NPE in connectGatt on
    // every launch once a phone is paired, 2026-10-11).
    init {
        useMiles = Prefs.useMiles
        loadSettingsCache()
        // Show last-known on-device tiles immediately; a refresh confirms them.
        deviceTileIds = Prefs.deviceTileIds
        flaggedTileIds = Prefs.flaggedTileIds
        tileSentAt = Prefs.tileSentAt
        loadMapLayersState()   // last device's map layers, for the Maps screen while disconnected
        poiSentAt = Prefs.poiSentAt
        refreshPermissions()
        radio.setListener(radioListener)
        // Returning users get Bluetooth up immediately so the device auto-
        // connects. First-run users start it from the tutorial's Bluetooth step,
        // so the system prompt lands on that screen.
        if (Prefs.onboarded) startCentral()
    }

    /** Set by onServiceChanged until the rediscovery it asked for lands. */
    private var servicesChanged = false

    /**
     * After a Service Changed on a link that has already said hello: same
     * connection, same device session, so keep the link's requests and
     * transfers, take the new characteristics and subscribe again — no second
     * Hello (the device would drop its session work). Anything else (the
     * handshake still running, legacy) starts over through bindCharacteristics.
     */
    private fun rebindAfterServiceChanged(g: RadioGatt): Boolean {
        if (linkMode != LinkMode.LINK) return false
        val ls = g.getService(LinkUuid.service) ?: return false
        val rx = ls.getCharacteristic(LinkUuid.rx) ?: return false
        val tx = ls.getCharacteristic(LinkUuid.tx) ?: return false
        linkRx = rx
        linkTx = tx
        android.util.Log.i(LINK_TAG, "service changed: resubscribing TX")
        queue.enqueue(GattQueue.Op.Notify(tx, true))
        // Answers that came while unsubscribed were lost: ask again (queued
        // behind the subscription, so the replies have somewhere to land).
        deviceHello?.let(::onLinkReady)
        return true
    }

    private fun bindCharacteristics(g: RadioGatt) {
        val service = g.getService(BikeUuid.service) ?: run {
            state = ConnState.IDLE
            return
        }
        loadMapLayersState()
        // The link first: with it the legacy characteristics are never
        // subscribed, and the device sends every push on the link alone.
        val ls = g.getService(LinkUuid.service)
        val rx = ls?.getCharacteristic(LinkUuid.rx)
        val tx = ls?.getCharacteristic(LinkUuid.tx)
        if (rx != null && tx != null) {
            linkRx = rx
            linkTx = tx
            linkMode = LinkMode.HANDSHAKE
            android.util.Log.i(LINK_TAG, "service found, subscribing TX (mtu $mtu)")
            queue.enqueue(GattQueue.Op.Notify(tx, true))
            link.begin(linkHello())
            return
        }
        android.util.Log.i(LINK_TAG, "no link service: legacy protocol")
        bindLegacy(service)
    }

    /** The legacy characteristics: firmware without the link, or a link that never said hello. */
    private fun bindLegacy(service: android.bluetooth.BluetoothGattService) {
        linkMode = LinkMode.LEGACY
        // Legacy firmware says nothing about its page limit: the safe one.
        noteDashMaxPages(0)
        settingsChar = service.getCharacteristic(BikeUuid.settings)
        statusChar = service.getCharacteristic(BikeUuid.status)
        routeChar = service.getCharacteristic(BikeUuid.route)
        ridesChar = service.getCharacteristic(BikeUuid.rides)
        otaChar = service.getCharacteristic(BikeUuid.ota)
        sensorsChar = service.getCharacteristic(BikeUuid.sensors)
        mapChar = service.getCharacteristic(BikeUuid.map)
        dashChar = service.getCharacteristic(BikeUuid.dash)
        // Absent on firmware built before the mesh landed, so every mesh call
        // below no-ops rather than crashing on an older device. Same for media
        // (pre-pages firmware).
        meshChar = service.getCharacteristic(BikeUuid.mesh)
        mediaChar = service.getCharacteristic(BikeUuid.media)
        workoutChar = service.getCharacteristic(BikeUuid.workout)

        // The admission read goes FIRST: every characteristic (and every
        // CCCD) needs an authenticated link, so this one read is what proves
        // the device has us — and CONNECTED waits for it (onProtectedRead).
        // Settings, or status on firmware without a readable settings value.
        (settingsChar ?: statusChar)?.let { queue.enqueue(GattQueue.Op.Read(it)) }

        // Subscribe to everything that notifies, then read the other value the
        // device holds an authoritative copy of.
        listOfNotNull(
            settingsChar, statusChar, routeChar, ridesChar,
            otaChar, sensorsChar, mapChar, dashChar, meshChar, mediaChar,
            workoutChar,
        ).forEach { queue.enqueue(GattQueue.Op.Notify(it, true)) }

        dashChar?.let { queue.enqueue(GattQueue.Op.Read(it)) }
    }

    /** A protected read came back: the first one on a link admits it. */
    private fun onProtectedRead(uuid: java.util.UUID) {
        if (uuid != BikeUuid.settings && uuid != BikeUuid.status) return
        markAdmitted()
    }

    /** The device has us: a protected read on the legacy path, DeviceHello on the link. */
    private fun markAdmitted() {
        if (admittedSinceConnect) return
        admittedSinceConnect = true
        admissionWatchdog?.cancel(); admissionWatchdog = null
        rememberPairedDevice()   // an authenticated read: the device has our bond
        state = ConnState.CONNECTED
    }

    /**
     * GATT_INSUFFICIENT_AUTHENTICATION (5), _ENCRYPTION (15), or the stack's
     * own auth failure (137): this link is not one the device trusts.
     */
    private fun noteAuthFailure(statusCode: Int) {
        if (statusCode == 5 || statusCode == 15 || statusCode == 137) authFailedSinceConnect = true
    }

    /**
     * The version and sensor replies come back as NOTIFICATIONS, so they can
     * only be asked for once that characteristic's CCCD write has landed —
     * otherwise the reply is dropped and the app never learns the firmware
     * version. Same ordering constraint as iOS's didUpdateNotificationStateFor.
     */
    private fun onNotifyEnabled(uuid: java.util.UUID) {
        when (uuid) {
            LinkUuid.tx -> link.onTxSubscribed()
            BikeUuid.ota -> queryDeviceFirmware()
            BikeUuid.sensors -> refreshSensors()   // one snapshot
            // Same ordering constraint: every mesh reply is a notification, so
            // asking before the CCCD write lands throws the answer away. The tab
            // badge needs the state whether or not the Mesh screen is on top.
            BikeUuid.mesh -> refreshMesh()
            // Map layers: firmware without them never answers, which is what
            // keeps the app's switches hidden for it.
            BikeUuid.map -> {
                requestMapLayers()
                // The cached tile list is one global pref, not per device or
                // card, and was only re-asked when Maps opened: confirm it on
                // every connect, so a fresh or swapped card isn't shown as
                // already holding the old one's hexes.
                refreshDeviceTiles()
            }
            // Every workout reply is a notification too: ask only once the
            // CCCD write has landed, so the Workouts screen opens populated.
            BikeUuid.workout -> refreshWorkouts()
            // Which art format the device takes; the answer is a notification.
            BikeUuid.media -> writeChar(mediaChar, byteArrayOf(0x03))
        }
    }

    private fun dispatch(uuid: java.util.UUID, data: ByteArray) {
        if (uuid == LinkUuid.tx) { link.onFragment(data); return }
        // Link (or deciding): the device sends nothing on the legacy
        // characteristics, and anything that still arrives is not acted on.
        if (linkMode != LinkMode.LEGACY) return
        when (uuid) {
            BikeUuid.status -> parseStatus(data)
            BikeUuid.settings -> parseSettings(data)
            BikeUuid.rides -> handleRidesNotify(data)
            BikeUuid.route -> handleRouteNotify(data)
            BikeUuid.ota -> handleOtaNotify(data)
            BikeUuid.sensors -> handleSensorsNotify(data)
            BikeUuid.map -> handleMapNotify(data)
            BikeUuid.dash -> handleDashNotify(data)
            BikeUuid.mesh -> handleMeshNotify(data)
            BikeUuid.media -> handleMediaNotify(data)
            BikeUuid.workout -> handleWorkoutNotify(data)
        }
    }

    private fun handleDashNotify(data: ByteArray) {
        // A 1-byte 0x01 is the device saying "changed, too big for a notify —
        // read me": a notification truncates at MTU-3 bytes, and adopting a
        // truncated multi-page config is how the editor once wiped itself.
        if (data.size == 1 && data[0].toInt() == 0x01) {
            dashChar?.let { queue.enqueue(GattQueue.Op.Read(it)) }
            return
        }
        adoptDashText(String(data, Charsets.UTF_8))
    }

    /** The layout the device holds: a legacy read/notify, or DashConfig over the link. */
    private fun adoptDashText(text: String) {
        val cfg = DashConfig.parse(text)
        dashConfig = cfg
        dashSeenThisLink = true
        settingsCache = settingsCache.copy(dashText = cfg.configText)
        saveSettingsCache()
        updateMediaRemote()
        reconcileDash()
    }

    private fun handleDisconnect(statusCode: Int) {
        val admitted = sawStatusSinceConnect || admittedSinceConnect
        val linkWasUp = linkUpSinceConnect
        val authFailed = authFailedSinceConnect
        val bondFailed = bondFailedSinceConnect
        endConnection()
        // Refused: the firmware drops a phone it won't have with HCI 0x05
        // (Authentication Failure), before any pairing dialog; 0x3D (MIC
        // failure) is keys that don't match the device's. A protected op
        // refused for authentication says the same, and so does a device
        // that advertises it is paired dropping a phone that holds no bond
        // with it. Any of these, before admission: stop, don't loop.
        // OUR device, bonded: a failed op alone isn't enough — a radio drop
        // mid-handshake must keep reconnecting mid-ride. The device's own 0x05
        // or a MIC failure still is.
        val dev = device
        val oursBonded = dev != null && dev.address.equals(pairedDeviceAddress, ignoreCase = true) &&
            dev.bondState == BluetoothDevice.BOND_BONDED
        val refused = !admitted && dev != null && (
            statusCode == 5 || statusCode == 61 || (authFailed && !oursBonded) ||
                (advertisedPaired[dev.address] == true &&
                    dev.bondState != BluetoothDevice.BOND_BONDED)
            )
        android.util.Log.i(
            "Pairing",
            "disconnect: status=$statusCode admitted=$admitted authFailed=$authFailed " +
                "bondFailed=$bondFailed bond=${dev?.bondState} " +
                "advertisedPaired=${dev?.let { advertisedPaired[it.address] }} refused=$refused",
        )
        // Ours, and turning us away: a remembered device that keeps dropping
        // us before any status (the firmware pushes nothing until the link
        // proves the bond) was unpaired on the device, or now belongs to
        // another phone. Three in a row, so a reboot or range drop doesn't
        // cry wolf. A connect that never came up (133, a timeout, failed to
        // establish) never reached the device: radio, not a refusal — a link
        // lost with the app in the background counted three of those and
        // told the rider the device wasn't accepting the phone (2026-10-26).
        if (!admitted && linkWasUp) {
            barrenConnects += 1
            if (barrenConnects == 3 && !onFallbackAttempt && pairedDeviceAddress != null) {
                pairingIssue = PairingIssue.NOT_RECOGNISED
            }
        } else if (admitted) {
            barrenConnects = 0
        }

        // Not ours to reconnect to: forgetDevice() dropped it, or it was the
        // one-off try at a paired-elsewhere device and it turned us away.
        when {
            forgetting -> {
                forgetting = false
                device = null
                teardownConnection(reconnect = false)
                startScan()
            }
            onFallbackAttempt && !admitted -> {
                onFallbackAttempt = false
                pairingIssue = PairingIssue.PAIRED_ELSEWHERE
                device = null
                teardownConnection(reconnect = false)
                startScan()
            }
            refused -> {
                // No autoConnect back into the same refusal. Scan instead:
                // the device advertising paired=0 (the rider unpaired it)
                // brings us back without a tap.
                refusedAddress = dev!!.address
                refusalLiftsOnUnpaired = true
                rejectedAddresses.add(dev.address)
                pairingIssue = PairingIssue.REFUSED
                teardownConnection(reconnect = false)
                startScan()
            }
            bondFailed && !admitted -> {
                // Cancelled, timed out, or a wrong code. Reconnecting would
                // createBond again and pop the system dialog again — the loop
                // riders hit. One dialog; the rider retries from it.
                refusedAddress = dev?.address
                refusalLiftsOnUnpaired = false
                pairingIssue = PairingIssue.PAIRING_FAILED
                teardownConnection(reconnect = false)
                startScan()
            }
            else -> {
                onFallbackAttempt = false
                teardownConnection(reconnect = true)
            }
        }
    }

    /**
     * Everything this connection set up ends with it: the link session, the
     * characteristics, the admission bookkeeping, transfers. Run when the
     * link's disconnect is reported, and by [teardownConnection] when a gatt
     * is closed with its link still up (Bluetooth switched off: Android
     * reports the adapter first, and a closed gatt reports nothing more) —
     * missed there, the next link found admittedSinceConnect still set and
     * never left "Connecting…".
     */
    private fun endConnection() {
        // The link's transfers end with this connection. Their handles are
        // dropped first, so the failure callbacks the reset fires are ignored
        // and the legacy-shaped cleanup below decides what the rider sees.
        otaUpload = null; mapUpload = null; tileUpload = null; routeUpload = null
        artUpload = null; workoutUpload = null; workoutFetch = null; dlHandle = null
        link.reset("disconnected")
        linkMode = LinkMode.NONE
        linkReady = false
        linkFeatures = emptySet()
        deviceHello = null
        deviceMediaTrack = null
        liveFrameFlow.value = null
        linkRx = null; linkTx = null
        servicesChanged = false
        lastLinkMediaMeta = null
        settingsChar = null; statusChar = null; routeChar = null; ridesChar = null
        sensorsChar = null; mapChar = null; otaChar = null; dashChar = null
        meshChar = null; mediaChar = null; workoutChar = null
        // The next device may be another one, or older firmware.
        segmentsSupported = null; deviceSegmentCount = null; deviceSegmentVersion = 1
        segmentAck?.complete(false); segmentAck = null
        // Pending edits stay cached; the next connect reads and merges.
        settingsSeenThisLink = false; settingsWriteInFlight = null
        settingsWriteFailedThisLink = false
        dashSeenThisLink = false; dashWriteInFlight = null; dashWriteFailedThisLink = false
        dashWaitingForDevice = false
        mediaToneArt = false   // the next device may be older firmware
        lastMediaMeta = null
        updateMediaRemote()    // no link, no media observers
        stopLocationStream()   // no device to send the phone's position to

        // If we drop mid-update: after the data is sent + commit requested, a
        // disconnect is EXPECTED (the device reboots into the new firmware) —
        // show "installing" and let the reconnect confirm the version. Dropping
        // mid-transfer means nothing was flashed.
        if (otaInProgress) {
            keepAwake(false)
            if (otaCommitSent) {
                otaPhase = OtaPhase.INSTALLING
                otaMessage = "Installing — the device is restarting…"
                armOtaWatchdog(150, INSTALL_WATCHDOG_MSG)
            } else {
                otaFinish(
                    OtaPhase.FAILED,
                    "Connection dropped mid-transfer. The device is unchanged — try again.",
                )
            }
        }
        if (mapUploading && currentTileId == null) {
            mapUploading = false
            keepAwake(false)
            mapMessage = "Upload interrupted — try again"
        }
        TransferCenter.finish(MAP_TRANSFER, success = false, message = "Connection dropped")
        TransferCenter.finish(ROUTE_TRANSFER, success = false, message = "Connection dropped")
        if (tilesUploading) {
            tileQueue.clear()
            finishTileJob("Interrupted — reconnect to resume")
        }
        deviceSupportsPois = false      // re-learnt from the next 0x08 answer
        deviceKeepsVersions = false     // and this from the next versioned list

        status = DeviceStatus()
        linkUpSinceConnect = false
        sawStatusSinceConnect = false
        admittedSinceConnect = false
        admissionWatchdog?.cancel(); admissionWatchdog = null
        authFailedSinceConnect = false
        bondFailedSinceConnect = false
        awaitingBond = null
        // Keep `rides` (the last-known list): the Rides tab keeps showing it
        // while disconnected and through the re-check on reconnect.
        ridesBuilding = mutableListOf(); loadingRides = false; ridesCheckedThisLink = false
        // Nothing queued can proceed without a link, and a half-received file
        // must not be mistaken for a complete one on reconnect.
        if (dlActive != null || dlQueue.isNotEmpty()) {
            cancelAllTransfers("Connection dropped mid-download — try again")
        }
        deviceRoutes = emptyList(); loadingRoutes = false
        lastUploadProgress = null; routeSent = false; routeReceived = false
        sensors = emptyList(); scanningSensors = false
        mtu = 23   // the next link negotiates its own
    }

    /** Manufacturer data after the 0xFFFF company id: [0x4F][flags], bit0 =
     *  paired. null for firmware from before fixed pairing (no flag at all). */
    private fun advertisesPaired(data: ByteArray?): Boolean? {
        if (data == null || data.size < 2 || data[0] != 0x4F.toByte()) return null
        return (data[1].toInt() and 0x01) != 0
    }

    /** Best effort (hidden API on Android; see AndroidRadio). */
    private fun removeBond(dev: RadioDevice) {
        runCatching { dev.removeBond() }
    }

    private fun teardownConnection(reconnect: Boolean) {
        // A gatt closed with its link up never reports the disconnect
        // (Bluetooth off, forgetDevice mid-pairing): end the connection here.
        if (linkUpSinceConnect) endConnection()
        queue.clear()
        queue.attach(null)
        gatt?.close()
        gatt = null
        if (!reconnect || !radio.isEnabled || !bluetoothPermission.isGranted) {
            state = if (radio.isEnabled) ConnState.IDLE else ConnState.POWERED_OFF
            return
        }
        // Hand the device straight back to the stack instead of dropping it and
        // re-scanning. autoConnect has no timeout — Android reconnects the
        // instant the head unit is reachable again, without a
        // scan/discover/connect round trip. Re-scanning meant every brief drop
        // cost seconds and a visible "connecting…" flap, and made log downloads
        // and map sends fail: they abort on disconnect and the retry raced the
        // rescan.
        val known = device
        if (known != null) {
            state = ConnState.CONNECTING
            gatt = known.connectGatt(true, gattCallback)
            queue.attach(gatt)
        } else {
            startScan()
        }
    }

    private fun writeChar(
        ch: BluetoothGattCharacteristic?,
        value: ByteArray,
        withResponse: Boolean = true,
        onWritten: ((Boolean) -> Unit)? = null,
    ) {
        val c = ch ?: return
        queue.enqueue(
            GattQueue.Op.Write(
                c,
                value,
                if (withResponse) {
                    BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                } else {
                    BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                },
                onWritten,
            ),
        )
    }

    // MARK: settings

    // Every app-side edit is recorded as a pending edit for the current device
    // (cached, timestamped), shown at once, and pushed when — and only when —
    // this link has read the device's own values: immediately while connected,
    // on the next connect otherwise. Merge, payload and conflict rule live in
    // DeviceSettingsSync.kt. Values arriving FROM the device (parseSettings)
    // update the cache and never echo back.
    //
    // Named `updateX` rather than `setX`: a `var x` already compiles to a JVM
    // `setX`, so the obvious name collides with the property's own setter.
    fun updateFtp(v: Int) { ftpWatts = v; editSetting(SettingField.FTP, v) }
    fun updateTz(v: Int) { tzMinutes = v; editSetting(SettingField.TZ, v) }
    fun updateBacklight(v: Int) { backlight = v; editSetting(SettingField.BACKLIGHT, v) }
    fun updateClock24h(v: Boolean) { clock24h = v; editSetting(SettingField.CLOCK_24H, if (v) 1 else 0) }
    fun updateUsbDrive(v: Boolean) { usbDrive = v; editSetting(SettingField.USB_DRIVE, if (v) 1 else 0) }
    fun updateWheelCircMm(v: Int) {
        val mm = WheelSize.clamp(v)
        wheelCircMm = mm
        editSetting(SettingField.WHEEL_CIRC, mm)
    }

    fun updateUseMiles(v: Boolean) {
        useMiles = v
        Prefs.useMiles = v
        editSetting(SettingField.USE_MILES, if (v) 1 else 0)
    }

    /** Whether the device takes this field. Unknown (never connected) counts
     *  as yes, so a first-run rider still sees every control. */
    fun supportsSetting(f: SettingField): Boolean = settingsCache.device?.supports(f) ?: true

    /**
     * Which device the settings cache is for. Called with the device address
     * on every connect; a fixed-pairing flow calls it with the paired device's
     * address at launch, so offline edits are keyed to that device before it
     * is ever in range. Edits made before any device was known move to the
     * first one (DeviceSettingsStore.setCurrent).
     */
    fun setCurrentDevice(id: String) {
        if (id == settingsDeviceId || demoOfflineSettings) return
        settingsDeviceId = id
        dashMaxPages = Prefs.dashMaxPagesByDevice[id]?.toInt() ?: DashConfig.MAX_PAGES
        rides = RideListingStore.load(id)   // that device's last-known ride list
        settingsCache = DeviceSettingsStore.setCurrent(id)
        dashConfig = settingsCache.dashText?.let { DashConfig.parse(it) }
        dashConflict = null
        settingsSyncNote = null
        applyEffectiveSettings()
    }

    private fun loadSettingsCache() {
        settingsDeviceId = DeviceSettingsStore.currentDevice
        dashMaxPages = Prefs.dashMaxPagesByDevice[settingsDeviceId]?.toInt() ?: DashConfig.MAX_PAGES
        rides = RideListingStore.load(settingsDeviceId)   // last-known ride list
        settingsCache = DeviceSettingsStore.load(settingsDeviceId)
        settingsCache.dashText?.let { dashConfig = DashConfig.parse(it) }
        applyEffectiveSettings()
    }

    private fun saveSettingsCache() {
        if (!demoOfflineSettings) DeviceSettingsStore.save(settingsCache, settingsDeviceId)
    }

    /** Publish pending ?: device for every field; keep the display default
     *  where nothing is known. */
    private fun applyEffectiveSettings() {
        val c = settingsCache
        fun v(f: SettingField) = SettingsMerge.effective(f, c.device, c.pending)
        v(SettingField.FTP)?.let { ftpWatts = it }
        v(SettingField.TZ)?.let { tzMinutes = it }
        v(SettingField.BACKLIGHT)?.let { backlight = it }
        v(SettingField.CLOCK_24H)?.let { clock24h = it != 0 }
        v(SettingField.USB_DRIVE)?.let { usbDrive = it != 0 }
        // Absent = firmware without speed-sensor support: hide the setting.
        wheelCircMm = if (c.device?.supports(SettingField.WHEEL_CIRC) == true) v(SettingField.WHEEL_CIRC) else null
        // Units are also the app's own display preference.
        v(SettingField.USE_MILES)?.let {
            useMiles = it != 0
            if (Prefs.useMiles != useMiles) Prefs.useMiles = useMiles
        }
        val pd = c.pendingDash?.let { DashConfig.parse(it.text) }
        if (pd != pendingDashConfig) pendingDashConfig = pd
    }

    private fun editSetting(f: SettingField, v: Int) {
        // Always recorded, even when it equals the cached device value: a write
        // carrying an older edit may be in flight. syncSettings drops it once
        // nothing is in flight and the device already matches.
        settingsCache = settingsCache.copy(
            pending = settingsCache.pending + (f.key to PendingEdit(v, System.currentTimeMillis())),
        )
        settingsWriteFailedThisLink = false
        settingsSyncNote = null
        saveSettingsCache()
        syncSettings()
    }

    /** Push pending edits, merged onto the device's values, as one write. */
    private fun syncSettings() {
        if (!settingsSeenThisLink || settingsWriteInFlight != null || settingsWriteFailedThisLink) return
        val dev = settingsCache.device ?: return
        val ch = settingsChar
        if (!linkReady && ch == null) return
        val r = SettingsMerge.merge(dev, null, settingsCache.pending)
        val kept = SettingsMerge.clearSatisfied(
            settingsCache.pending - r.dropped.map { it.key }.toSet(), dev,
        )
        settingsCache = settingsCache.copy(pending = kept)
        saveSettingsCache()
        applyEffectiveSettings()
        val payload = r.payload ?: return
        val pushed = r.pushed
        settingsWriteInFlight = pushed
        if (linkReady) {
            // Only the fields that changed: the device keeps the rest.
            link.request(
                PhoneMsg.newBuilder().setSetSettings(LinkCodec.settingsChange(pushed)),
                onFail = { _, _ -> settingsWriteAcked(pushed, false) },
            ) { m ->
                if (m.hasSettings()) {
                    settingsWriteAcked(pushed, true)
                    onLinkSettings(m.settings)
                } else {
                    settingsWriteAcked(pushed, m.hasResult() && m.result.code == ResultCode.RESULT_OK)
                }
                true
            }
            return
        }
        writeChar(ch, payload) { ok -> settingsWriteAcked(pushed, ok) }
    }

    /** The device acknowledged (or refused) the settings write. */
    private fun settingsWriteAcked(pushed: Map<String, Int>, ok: Boolean) {
        if (settingsWriteInFlight !== pushed) return   // a link that has since dropped
        settingsWriteInFlight = null
        val dev = settingsCache.device
        if (!ok || dev == null) {
            // Keep the pending edits; the next connect (or the next edit) retries.
            settingsWriteFailedThisLink = true
            return
        }
        settingsCache = settingsCache.copy(
            device = SettingsMerge.applyAcknowledged(dev, pushed),
            pending = SettingsMerge.clearAcknowledged(settingsCache.pending, pushed),
        )
        saveSettingsCache()
        applyEffectiveSettings()
        syncSettings()   // anything edited while the write was in flight
    }

    // Values pushed from the device (on connect, or when edited on the unit).
    // They become the cache's device values — never echoed back — and then any
    // pending app edits are merged on top and pushed (syncSettings).
    private fun parseSettings(d: ByteArray) {
        val snap = DeviceSettingsValues.decode(d) ?: return
        adoptDeviceSettings(snap)
    }

    /** Settings over the link: a reply, or a push after Hello / a device-side edit. */
    private fun onLinkSettings(s: com.raemond.opentrailpaper.link.proto.Settings) {
        adoptDeviceSettings(LinkCodec.settings(s, has(Feature.FEATURE_WHEEL_SIZE), settingsCache.device))
    }

    private fun adoptDeviceSettings(snap: DeviceSettingsValues) {
        val before = settingsCache.device
        if (settingsCache.pending.isNotEmpty()) {
            // The device keeps no change time, so an offline edit wins even
            // over a newer change made on the device; say so rather than let
            // the device's change vanish silently.
            val r = SettingsMerge.merge(snap, before, settingsCache.pending)
            if (r.replacedDeviceChange.isNotEmpty()) {
                val names = r.replacedDeviceChange.joinToString(", ") { it.label }
                settingsSyncNote = "Your phone's $names change replaced the one made on the device."
            }
        }
        settingsCache = settingsCache.copy(device = snap)
        settingsSeenThisLink = true
        saveSettingsCache()
        applyEffectiveSettings()
        syncSettings()
    }

    private fun parseStatus(d: ByteArray) {
        if (d.size < 10) return
        val flags = d[0].toInt() and 0xFF
        val power = le16(d, 4)
        val sdBefore = status.sdCard
        status = DeviceStatus(
            sdCard = when {
                flags and 8 == 0 -> SdCardState.UNKNOWN
                flags and 16 != 0 -> SdCardState.MISSING
                flags and 32 != 0 -> SdCardState.UNREADABLE
                else -> SdCardState.OK
            },
            gpsFix = flags and 1 != 0,
            recording = flags and 2 != 0,
            hasRoute = flags and 4 != 0,
            battery = d[1].toInt() and 0xFF,
            sats = d[2].toInt() and 0xFF,
            heartRate = (d[3].toInt() and 0xFF).takeIf { it != 0xFF },
            power = power.takeIf { it != 0 },
            speedKmh = le16(d, 6) / 10.0,
            remainingKm = le16(d, 8) / 10.0,
        )
        noteSdCard(sdBefore)
        reportRideLocation()
    }

    /** After a status from either path: the card went, or came back. */
    private fun noteSdCard(before: SdCardState) {
        if (status.sdCard.isProblem) {
            // Without a card the device has no tiles, whatever the cache says.
            // Memory only: the card may well come back with them on it.
            if (deviceTileIds.isNotEmpty()) deviceTileIds = emptySet()
        } else if (status.sdCard == SdCardState.OK && before.isProblem) {
            refreshDeviceTiles()   // a card went in: ask what is on THIS one
        }
    }

    // MARK: dashboard layout

    /**
     * Push the page config to the device. It writes the file, applies it to
     * the panel, and notifies back what it actually stored — so a rejected
     * layout corrects the editor instead of leaving it out of step. Streamed
     * ([0x01] begin, [0x02]+bytes, [0x03] commit): a multi-page config
     * outgrows a single write, and the GattQueue drains the chunks in order.
     */
    private fun writeDash(text: String) {
        if (linkReady) {
            if (!has(Feature.FEATURE_DASH)) return
            val max = deviceHello?.dashMaxText ?: 0
            if (max > 0 && text.toByteArray(Charsets.UTF_8).size > max) {
                android.util.Log.i(LINK_TAG, "dash: layout over the device's $max bytes, not sent")
                dashWriteFailedThisLink = true
                return
            }
            dashWriteInFlight = text
            // The device writes it once the SD card is free, so a recording
            // ride holds the answer back: wait, and say so after a moment.
            main.postDelayed({
                if (dashWriteInFlight == text && linkReady) dashWaitingForDevice = true
            }, DASH_WAITING_NOTICE_MS)
            link.request(
                PhoneMsg.newBuilder().setSetDash(PDashConfig.newBuilder().setText(text)),
                timeoutMs = LinkClient.SD_DEFERRED_TIMEOUT_MS,
                onFail = { _, _ -> dashWriteAcked(text, false) },
            ) { m ->
                if (m.hasDash()) {
                    // What the device applied, which may differ (it drops what it can't draw).
                    dashWriteAcked(text, true)
                    adoptDashText(m.dash.text)
                } else {
                    dashWriteAcked(text, false)   // PARSE_ERROR: nothing usable
                }
                true
            }
            return
        }
        val ch = dashChar ?: return
        val data = text.toByteArray(Charsets.UTF_8)
        // Every chunk is acknowledged in order; the layout counts as delivered
        // when the commit's ack lands with no failure on the way.
        var failed = false
        val track: (Boolean) -> Unit = { ok -> if (!ok) failed = true }
        dashWriteInFlight = text
        writeChar(ch, byteArrayOf(0x01), onWritten = track)
        var off = 0
        while (off < data.size) {
            val n = minOf(chunkSize, data.size - off)
            writeChar(ch, byteArrayOf(0x02) + data.copyOfRange(off, off + n), onWritten = track)
            off += n
        }
        writeChar(ch, byteArrayOf(0x03)) { ok -> dashWriteAcked(text, ok && !failed) }
    }

    /**
     * The editor's Save/Send: record the layout as pending for this device and
     * push it when the link allows. Pending until the device acks it.
     */
    fun saveDashConfig(config: DashConfig) {
        settingsCache = settingsCache.copy(
            pendingDash = DashSync.saving(
                config.configText, dashConfig?.configText,
                settingsCache.pendingDash, System.currentTimeMillis(),
            ),
        )
        dashWriteFailedThisLink = false
        saveSettingsCache()
        applyEffectiveSettings()
        reconcileDash()
    }

    /**
     * Settle the offline layout against the device's: push it if the device is
     * unchanged since the edit started, drop it if they already match, ask the
     * rider if both changed.
     */
    private fun reconcileDash() {
        if (!dashSeenThisLink || dashWriteInFlight != null || dashWriteFailedThisLink) return
        if (dashConflict != null) return
        val device = dashConfig ?: return
        val pending = settingsCache.pendingDash
        when (DashSync.resolve(device.configText, pending)) {
            DashSync.Action.ADOPT_DEVICE -> Unit
            DashSync.Action.ALREADY_IN_SYNC -> {
                settingsCache = settingsCache.copy(pendingDash = null)
                saveSettingsCache()
                applyEffectiveSettings()
            }
            DashSync.Action.PUSH_PHONE -> pending?.let { writeDash(it.text) }
            DashSync.Action.CONFLICT -> pending?.let {
                dashConflict = DashConflict(DashConfig.parse(it.text), device, it.editedAt)
            }
        }
    }

    /** The rider's answer to a layout conflict. */
    fun resolveDashConflict(keepPhone: Boolean) {
        if (dashConflict == null) return
        dashConflict = null
        val p = settingsCache.pendingDash
        settingsCache = settingsCache.copy(
            pendingDash = if (keepPhone && p != null) {
                p.copy(baseText = dashConfig?.configText)   // goes over the device's current one
            } else {
                null
            },
        )
        saveSettingsCache()
        applyEffectiveSettings()
        reconcileDash()
    }

    private fun dashWriteAcked(text: String, ok: Boolean) {
        if (dashWriteInFlight != text) return   // a link that has since dropped
        dashWriteInFlight = null
        dashWaitingForDevice = false
        if (!ok) {
            dashWriteFailedThisLink = true   // stays pending; the next connect retries
            return
        }
        val p = settingsCache.pendingDash
        val next = when {
            p == null || p.text == text -> null
            else -> p.copy(baseText = text)   // edited again mid-write: that goes next
        }
        // The device notifies what it actually stored; until then it holds this.
        if (dashConfig?.configText != text) dashConfig = DashConfig.parse(text)
        settingsCache = settingsCache.copy(pendingDash = next, dashText = text)
        saveSettingsCache()
        applyEffectiveSettings()
        updateMediaRemote()
        reconcileDash()
    }

    // MARK: phone media (the device's MUSIC page)

    /**
     * The remote runs only while the device is connected AND its config has a
     * music page — no page, no notification-access prompt and no observers.
     */
    private fun updateMediaRemote() {
        mediaAccessGranted = mediaRemote.accessGranted
        val path = if (linkReady) has(Feature.FEATURE_MEDIA_META) else mediaChar != null
        if (path && dashConfig?.hasMusicPage == true) {
            mediaRemote.start()
        } else {
            mediaRemote.stop()
        }
    }

    private fun handleMediaNotify(data: ByteArray) {
        if (data.size < 2) return
        when (data[0]) {
            0xA0.toByte() -> mediaRemote.handleCommand(data[1].toInt())
            0xA1.toByte() -> mediaToneArt = data[1].toInt() and 0x01 != 0
        }
    }

    // Does the device take art the phone already dithered ([0x13], a third of
    // the bytes)? Asked with [0x03] once media notifications are up; firmware
    // that predates it never answers, so this stays false and art goes as
    // 8-bit grayscale.
    private var mediaToneArt = false

    // The editor's "grant media access" card: Android gates media sessions
    // behind notification access, and only the rider can flip that switch.
    // Compose state, not a plain getter — the card has to DISAPPEAR the moment
    // the rider returns from the settings screen with the grant made, and a
    // getter recomposes nothing.
    var mediaAccessGranted by mutableStateOf(false); private set

    fun mediaAccessIntent() = mediaRemote.accessSettingsIntent()

    /** What this phone is playing, for the Ride tab's MUSIC page (null: nothing, or no music page). */
    val phoneTrack: PhoneTrack? get() = mediaRemote.nowPlaying

    /** The MUSIC page's buttons from the Ride tab: the same MediaCmd the device's own send. */
    fun phoneMediaCommand(cmd: Int) = mediaRemote.handleCommand(cmd)

    /** Called on every editor resume: adopt the current grant and (re)arm the
     * observers, so granting takes effect the moment the rider comes back. */
    fun refreshMediaAccess() {
        mediaAccessGranted = mediaRemote.accessGranted
        mediaRemote.refresh()
    }

    fun sendMediaMeta(
        playing: Boolean,
        posSec: Int,
        durSec: Int,
        title: String,
        artist: String,
        album: String,
    ) {
        if (linkReady) {
            if (!has(Feature.FEATURE_MEDIA_META)) return
            // link.options: 64-byte fields, NUL included; cut on a character.
            val meta = MediaMeta.newBuilder()
                .setPlaying(playing).setPositionS(posSec).setDurationS(durSec)
                .setTitle(LinkText.cut(title, 63)).setArtist(LinkText.cut(artist, 63))
                .setAlbum(LinkText.cut(album, 63))
                .build()
            if (meta == lastLinkMediaMeta) return   // players repeat themselves (see below)
            lastLinkMediaMeta = meta
            link.send(PhoneMsg.newBuilder().setMediaMeta(meta))
            return
        }
        if (mediaChar == null) return
        val out = ByteArrayOutputStream()
        out.write(0x01)
        out.write(if (playing) 1 else 0)
        out.write(posSec and 0xFF); out.write((posSec shr 8) and 0xFF)
        out.write(durSec and 0xFF); out.write((durSec shr 8) and 0xFF)
        // Three NUL-terminated UTF-8 strings; the device truncates to its own
        // caps, so only the packet has to stay comfortably under one write.
        for (s in listOf(title, artist, album)) {
            // Cut on a character boundary: a raw 60-byte cut could halve one.
            out.write(LinkText.cut(s, 60).toByteArray(Charsets.UTF_8))
            out.write(0)
        }
        // Players republish identical metadata in bursts (Spotify: ~40 times
        // per track change). Each is an acknowledged write that would queue
        // ahead of the album art, so only changes go out.
        val packet = out.toByteArray()
        if (packet.contentEquals(lastMediaMeta)) return
        lastMediaMeta = packet
        writeChar(mediaChar, packet)
    }

    private var lastMediaMeta: ByteArray? = null
    private var lastLinkMediaMeta: MediaMeta? = null

    fun sendMediaClear() {
        lastMediaMeta = null
        if (linkReady) {
            lastLinkMediaMeta = null
            artUpload?.cancel(); artUpload = null
            if (has(Feature.FEATURE_MEDIA_META)) link.send(PhoneMsg.newBuilder().setMediaClear(MediaClear.getDefaultInstance()))
            return
        }
        writeChar(mediaChar, byteArrayOf(0x02))
    }

    private var artUpload: LinkClient.Handle? = null

    /**
     * Streamed: [0x10 w h] begin, [0x11]+bytes, [0x12] end, as 8-bit
     * grayscale — or [0x13 w h] with tone indices dithered here (ArtDither)
     * when the device says it takes them, a third of the bytes.
     */
    fun sendMediaArt(gray: ByteArray, width: Int, height: Int) {
        if (linkReady) { sendMediaArtLink(gray, width, height); return }
        if (mediaChar == null) return
        val tones = mediaToneArt
        val payload = if (tones) ArtDither.pack(ArtDither.dither(gray, width, height)) else gray
        // The link idles at 150-300 ms per connection event; art at that pace
        // took tens of seconds. Ask for the fast interval for the transfer
        // (the phone is the central, so this works on any firmware), and hand
        // the link back once the last packet is out.
        val g = gatt
        g?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
        writeChar(
            mediaChar,
            byteArrayOf(
                if (tones) 0x13 else 0x10,
                (width and 0xFF).toByte(), ((width shr 8) and 0xFF).toByte(),
                (height and 0xFF).toByte(), ((height shr 8) and 0xFF).toByte(),
            ),
        )
        var off = 0
        while (off < payload.size) {
            val n = minOf(chunkSize, payload.size - off)
            writeChar(
                mediaChar,
                byteArrayOf(0x11) + payload.copyOfRange(off, off + n),
                withResponse = false,
            )
            off += n
        }
        writeChar(mediaChar, byteArrayOf(0x12)) {
            if (gatt === g) g?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_BALANCED)
        }
    }

    private fun sendMediaArtLink(gray: ByteArray, width: Int, height: Int) {
        if (!has(Feature.FEATURE_MEDIA_ART)) return
        val tones = has(Feature.FEATURE_MEDIA_ART_TONE)
        val payload = if (tones) ArtDither.pack(ArtDither.dither(gray, width, height)) else gray
        // LinkClient queues it behind any other upload, and it replaces the
        // old track's art there, queued or running.
        val g = gatt
        g?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
        var handle: LinkClient.Handle? = null
        handle = link.upload(
            UploadBegin.newBuilder().setTarget(Target.TARGET_ALBUM_ART)
                .setArtFormat(if (tones) ArtFormat.ART_TONE5 else ArtFormat.ART_GRAY8)
                .setArtWidth(width).setArtHeight(height),
            payload,
            object : LinkClient.UploadListener {
                override fun onDone(code: ResultCode, detail: String) {
                    if (artUpload === handle) artUpload = null
                    if (gatt === g && artUpload == null) {
                        g?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_BALANCED)
                    }
                }
            },
        )
        if (handle != null && linkReady) artUpload = handle
    }

    // MARK: workouts (upload, control, live status — CHR_WORKOUT)

    data class WorkoutStatus(
        val loaded: Boolean = false,
        val running: Boolean = false,
        val paused: Boolean = false,
        val done: Boolean = false,
        val blockIndex: Int = 0,
        val blockCount: Int = 0,
        val elapsedSec: Long = 0,
        val totalSec: Long = 0,
        val targetW: Int = 0,
        val ftpW: Int = 0,
        val pauseEachBlock: Boolean = false,
        val name: String = "",
    )

    var workoutStatus by mutableStateOf(WorkoutStatus()); private set
    var deviceWorkouts by mutableStateOf<List<String>>(emptyList()); private set
    var workoutMessage by mutableStateOf<String?>(null)
    private val workoutListBuild = ArrayList<String>()

    data class FetchedWorkout(val name: String, val text: String)
    var fetchedWorkout by mutableStateOf<FetchedWorkout?>(null)
    private var workoutFetchBuf = ByteArrayOutputStream()
    private var workoutFetchName = ""

    private fun workoutWrite(d: ByteArray) = writeChar(workoutChar, d)

    /** One snapshot of files + session state; also runs when notifications
     * first come up so the Workouts screen opens populated. */
    fun refreshWorkouts() {
        if (linkReady) {
            if (!has(Feature.FEATURE_WORKOUTS)) return
            listFiles(ListKind.LIST_WORKOUTS) { names -> if (names != null) deviceWorkouts = names.map { it.name }.sorted() }
            workoutCommand(WorkoutOp.WORKOUT_OP_STATUS)
            return
        }
        workoutWrite(byteArrayOf(0x06))
        workoutWrite(byteArrayOf(0x30))
    }

    private var workoutUpload: LinkClient.Handle? = null
    private var workoutFetch: LinkClient.Handle? = null

    /** A control op over the link; the WorkoutStatus answer lands in [onLinkMessage]. */
    private fun workoutCommand(op: WorkoutOp, build: WorkoutCommand.Builder.() -> Unit = {}) {
        if (!has(Feature.FEATURE_WORKOUTS)) return
        link.send(PhoneMsg.newBuilder().setWorkout(WorkoutCommand.newBuilder().setOp(op).apply(build)))
    }

    /** Upload, load and delete answer with a Result; it reads the same as the legacy 0xA0. */
    private fun workoutOutcome(ok: Boolean, name: String, detail: String) {
        workoutMessage = if (ok) "Loaded $name" else "Failed: ${detail.ifEmpty { name }}"
        if (ok) refreshWorkouts()
    }

    /**
     * Send an .erg/.mrc to the device; it saves to /workouts and loads it. No
     * inter-packet pacing needed here, unlike iOS: the GattQueue only issues
     * the next write once the previous one's callback lands, which IS the flow
     * control CoreBluetooth lacks.
     */
    fun uploadWorkout(name: String, text: String) {
        if (linkReady) {
            if (!has(Feature.FEATURE_WORKOUTS)) { workoutMessage = "Not supported by this firmware"; return }
            val fname = LinkText.cut(name, 40)
            var handle: LinkClient.Handle? = null
            handle = link.upload(
                UploadBegin.newBuilder().setTarget(Target.TARGET_WORKOUT).setName(fname),
                text.toByteArray(Charsets.UTF_8),
                object : LinkClient.UploadListener {
                    override fun onDone(code: ResultCode, detail: String) {
                        if (workoutUpload !== handle) return
                        workoutUpload = null
                        workoutOutcome(code == ResultCode.RESULT_OK, fname, detail)
                    }
                },
            )
            workoutUpload = handle
            return
        }
        if (workoutChar == null) { workoutMessage = "Not connected"; return }
        val data = text.toByteArray(Charsets.UTF_8)
        workoutWrite(byteArrayOf(0x01) + name.toByteArray(Charsets.UTF_8).let {
            if (it.size > 40) it.copyOf(40) else it
        })
        var i = 0
        while (i < data.size) {
            val n = minOf(chunkSize, data.size - i)
            workoutWrite(byteArrayOf(0x02) + data.copyOfRange(i, i + n))
            i += n
        }
        workoutWrite(byteArrayOf(0x03))
        // The list refresh rides on the device's save ack (0xA0), so the
        // reply always includes the file this upload just created.
    }

    fun loadWorkout(name: String) {
        if (linkReady) {
            if (!has(Feature.FEATURE_WORKOUTS)) return
            link.request(
                PhoneMsg.newBuilder().setWorkout(
                    WorkoutCommand.newBuilder().setOp(WorkoutOp.WORKOUT_OP_LOAD).setName(LinkText.cut(name, 47)),
                ),
                onFail = { code, d -> if (code == ResultCode.RESULT_TIMEOUT) workoutOutcome(false, name, d) },
            ) { m ->
                if (m.hasResult()) workoutOutcome(m.result.code == ResultCode.RESULT_OK, name, m.result.detail)
                true
            }
            return
        }
        workoutWrite(byteArrayOf(0x11) + name.toByteArray())
    }

    /** Pull a workout file off the device so the builder can edit it. */
    fun fetchWorkout(name: String) {
        workoutFetchBuf = ByteArrayOutputStream()
        workoutFetchName = name
        fetchedWorkout = null
        if (linkReady) {
            if (!has(Feature.FEATURE_WORKOUTS)) return
            workoutFetch?.cancel()
            var handle: LinkClient.Handle? = null
            handle = link.download(Source.SOURCE_WORKOUT, name, object : LinkClient.DownloadListener {
                override fun onDone(data: ByteArray) {
                    if (workoutFetch !== handle) return
                    workoutFetch = null
                    fetchedWorkout = FetchedWorkout(name, String(data, Charsets.UTF_8))
                }

                override fun onFail(code: ResultCode, detail: String, partial: ByteArray?) {
                    if (workoutFetch !== handle) return
                    workoutFetch = null
                    workoutMessage = "Failed: ${detail.ifEmpty { "couldn't read $name" }}"
                }
            })
            workoutFetch = handle
            return
        }
        workoutWrite(byteArrayOf(0x12) + name.toByteArray())
    }

    fun deleteWorkout(name: String) {
        if (linkReady) {
            if (!has(Feature.FEATURE_WORKOUTS)) return
            deviceWorkouts = deviceWorkouts - name
            deleteFile(ListKind.LIST_WORKOUTS, name) { ok, detail ->
                if (!ok) workoutMessage = "Failed: ${detail.ifEmpty { "delete failed" }}"
                refreshWorkouts()
            }
            return
        }
        workoutWrite(byteArrayOf(0x07) + name.toByteArray())
        workoutWrite(byteArrayOf(0x06))
    }

    fun workoutStart() = workoutOp(WorkoutOp.WORKOUT_OP_START, 0x20)
    fun workoutPause() = workoutOp(WorkoutOp.WORKOUT_OP_PAUSE, 0x21)
    fun workoutResume() = workoutOp(WorkoutOp.WORKOUT_OP_RESUME, 0x22)
    fun workoutStop() = workoutOp(WorkoutOp.WORKOUT_OP_STOP, 0x23)

    /** Stop AND unload — the device page returns to its no-workout state. */
    fun workoutUnload() = workoutOp(WorkoutOp.WORKOUT_OP_UNLOAD, 0x27)
    fun workoutSkip() = workoutOp(WorkoutOp.WORKOUT_OP_SKIP, 0x24)
    fun workoutJump(block: Int) {
        val seg = block.coerceIn(0, 255)
        if (linkReady) workoutCommand(WorkoutOp.WORKOUT_OP_JUMP) { setSegment(seg) }
        else workoutWrite(byteArrayOf(0x25, seg.toByte()))
    }

    private fun workoutOp(op: WorkoutOp, legacy: Int) {
        if (linkReady) workoutCommand(op) else workoutWrite(byteArrayOf(legacy.toByte()))
    }

    fun setWorkoutPauseEachBlock(on: Boolean) {
        workoutStatus = workoutStatus.copy(pauseEachBlock = on) // local; status confirms
        if (linkReady) workoutCommand(WorkoutOp.WORKOUT_OP_PAUSE_EACH) { setPauseEach(on) }
        else workoutWrite(byteArrayOf(0x26, if (on) 1 else 0))
    }

    private fun handleWorkoutNotify(d: ByteArray) {
        if (d.isEmpty()) return
        val body = d.copyOfRange(1, d.size)
        fun u16(off: Int) = (body[off].toInt() and 0xFF) or
            ((body[off + 1].toInt() and 0xFF) shl 8)
        fun u32(off: Int) = (u16(off).toLong()) or ((u16(off + 2).toLong()) shl 16)
        when (d[0].toInt() and 0xFF) {
            0xA0 -> {   // ack: [ok/fail][msg]
                val ok = body.firstOrNull()?.toInt() == 1
                val msg = if (body.size > 1) {
                    String(body, 1, body.size - 1, Charsets.UTF_8)
                } else {
                    ""
                }
                workoutMessage = if (ok) "Loaded $msg" else "Failed: $msg"
                if (ok) workoutWrite(byteArrayOf(0x06))   // list now includes it
            }
            0xB0 -> workoutListBuild.clear()
            0xB1 -> {
                val name = String(body, Charsets.UTF_8)
                if (name.isNotEmpty()) workoutListBuild.add(name)
            }
            0xB2 -> deviceWorkouts = workoutListBuild.sorted()
            0xD1 -> workoutFetchBuf.write(body)
            0xD2 -> {
                fetchedWorkout = FetchedWorkout(
                    workoutFetchName,
                    workoutFetchBuf.toString("UTF-8"),
                )
                workoutFetchBuf = ByteArrayOutputStream()
            }
            0xC0 -> {
                if (body.size < 18) return
                workoutStatus = WorkoutStatus(
                    loaded = body[0].toInt() != 0,
                    running = body[1].toInt() != 0,
                    paused = body[2].toInt() != 0,
                    done = body[3].toInt() != 0,
                    blockIndex = body[4].toInt() and 0xFF,
                    blockCount = body[5].toInt() and 0xFF,
                    elapsedSec = u32(6),
                    totalSec = u32(10),
                    targetW = u16(14),
                    ftpW = u16(16),
                    pauseEachBlock = body.size > 18 && body[18].toInt() != 0,
                    name = if (body.size > 19) {
                        String(body, 19, body.size - 19, Charsets.UTF_8)
                    } else {
                        ""
                    },
                )
            }
        }
    }

    // MARK: rides (device -> phone)

    fun refreshRides() {
        if (linkReady) {
            if (!has(Feature.FEATURE_RIDES)) return
            ridesBuilding = mutableListOf()
            loadingRides = true
            listFiles(ListKind.LIST_RIDES) { files ->
                loadingRides = false
                ridesCheckedThisLink = true    // refused while recording, too: the banner explains
                if (files == null) return@listFiles
                ridesBuilding = files.mapTo(mutableListOf()) { RideFile(it.name, it.size) }
                publishRideList()
            }
            return
        }
        if (ridesChar == null) return
        // The device holds ONE pending request: a list command written while a
        // transfer is in flight is overwritten by (or overwrites) the next
        // queued download, and whichever loses is silently dropped — leaving the
        // list spinning forever or the download waiting on its watchdog. Wait
        // for the line instead.
        if (dlActive != null || dlQueue.isNotEmpty()) { listRefreshPending = true; return }
        ridesBuilding = mutableListOf()
        loadingRides = true
        writeChar(ridesChar, byteArrayOf(0x01))
    }

    fun deleteRide(name: String) {
        rides = rides.filterNot { it.name == name }
        ridesBuilding.removeAll { it.name == name }
        RideListingStore.save(rides, settingsDeviceId)
        // Drop it from the download queue too, so a deleted ride doesn't get
        // fetched (and re-cached) moments later.
        dlQueue.removeAll { it == Transfer.Ride(name) }
        publishQueue()
        cachedRideFile(name).delete()
        partialRideFile(name).delete()
        RideNames.forget(name)
        if (linkReady) {
            if (has(Feature.FEATURE_RIDES)) deleteFile(ListKind.LIST_RIDES, name)
            return
        }
        // Offline: just drop the local cache. Connected: also delete on device.
        if (ridesChar == null) return
        writeChar(ridesChar, byteArrayOf(0x03) + name.toByteArray())
    }

    fun downloadRide(name: String) {
        if (!ridesPath) {
            lastMessage = "Connect to your OpenTrailPaper to download this ride"
            return
        }
        enqueueTransfer(Transfer.Ride(name))
    }

    /** Pull today's log off the device (reuses the reliable ride-transfer path). */
    fun downloadLog() {
        if (!logsPath) { lastMessage = "Not connected"; return }
        enqueueTransfer(Transfer.Log(""))
    }

    /** List the per-day log files on the device (reply parsed via 0x30/0x31). */
    fun requestLogList() {
        if (linkReady) {
            if (!has(Feature.FEATURE_LOGS)) return
            loadingLogs = true
            listFiles(ListKind.LIST_LOGS) { files ->
                loadingLogs = false
                if (files != null) deviceLogs = files.map { LogFile(it.name, it.size) }.sortedByDescending { it.name }
            }
            return
        }
        if (ridesChar == null) return
        if (dlActive != null || dlQueue.isNotEmpty()) { logListPending = true; return }
        logsBuilding = mutableListOf()
        loadingLogs = true
        writeChar(ridesChar, byteArrayOf(0x06))
    }

    /** Download one specific day's log file. */
    fun downloadLogFile(name: String) {
        if (!logsPath) { lastMessage = "Not connected"; return }
        enqueueTransfer(Transfer.Log(name))
    }

    /** Somewhere to send ride / log requests: the link with the feature, else the legacy characteristic. */
    private val ridesPath: Boolean get() = if (linkReady) has(Feature.FEATURE_RIDES) else ridesChar != null
    private val logsPath: Boolean get() = if (linkReady) has(Feature.FEATURE_LOGS) else ridesChar != null

    // MARK: serialized transfer queue

    private fun enqueueTransfer(t: Transfer) {
        // Tapping the same file twice queues it once.
        if (dlActive == t || dlQueue.contains(t)) return
        dlQueue.addLast(t)
        startNextTransfer()
    }

    /**
     * Sends the next queued request, but only when the line is free — the device
     * streams one file at a time and we hold one receive buffer.
     */
    private fun startNextTransfer() {
        publishQueue()
        if (dlActive != null) return
        if (dlQueue.isEmpty()) { runDeferredListRequests(); return }
        if (!ridesPath && !logsPath) {    // link gone; nothing can be fetched
            dlQueue.clear()
            publishQueue()
            return
        }
        val t = dlQueue.removeFirst()
        dlActive = t
        TransferCenter.begin(
            t.transferId,
            kind = if (t is Transfer.Log) TransferCenter.Kind.LOG_DOWNLOAD else TransferCenter.Kind.RIDE_DOWNLOAD,
            title = if (t is Transfer.Log) "Downloading log" else "Downloading ride",
            detail = t.displayName,
            indeterminate = true,
        )
        TransferCenter.update(t.transferId, waiting = dlQueue.size)
        dlBuffer = java.io.ByteArrayOutputStream()
        dlExpected = 0
        dlNextSeq = 0
        downloadProgress = 0.0
        downloadingLog = t is Transfer.Log
        downloadingName = t.displayName
        if (linkReady) {
            startLinkDownload(t)
            publishQueue()
            armDownloadWatchdog()
            return
        }
        when (t) {
            is Transfer.Ride -> {
                dlName = t.name
                downloadedFile = null
                writeChar(ridesChar, byteArrayOf(0x02) + t.name.toByteArray())
            }
            is Transfer.Log -> {
                dlName = t.name
                logFile = null
                if (t.name.isEmpty()) writeChar(ridesChar, byteArrayOf(0x05))
                else writeChar(ridesChar, byteArrayOf(0x07) + t.name.toByteArray())
            }
        }
        publishQueue()
        armDownloadWatchdog()
    }

    /**
     * The active transfer ended (either way) — release the line and run the next
     * request. Always the single exit point, so the queue can't jam.
     */
    private fun endActiveTransfer() {
        // Every exit comes through here; a success was already reported, so
        // this only lands for the failures (timeout, busy, short, dropped).
        dlActive?.let {
            TransferCenter.finish(it.transferId, success = false, message = lastMessage ?: "Download stopped")
        }
        dlWatchdog?.cancel()
        dlWatchdog = null
        dlHandle?.let { dlHandle = null; it.cancel() }
        dlActive = null
        downloadingName = null
        downloadingLog = false
        dlBuffer = java.io.ByteArrayOutputStream()   // don't hold a ride's bytes
        dlExpected = 0
        startNextTransfer()
    }

    /**
     * Abandon everything queued (device busy, disconnected) with one message
     * rather than one failure toast per queued file.
     */
    private fun cancelAllTransfers(message: String?) {
        dlQueue.clear()
        if (message != null) lastMessage = message
        endActiveTransfer()
    }

    private var dlHandle: LinkClient.Handle? = null

    /** A partial ride from an interrupted link download, resumed from where it stopped. */
    private fun partialRideFile(name: String) =
        File(File(app.cacheDir, "partial-rides").apply { mkdirs() }, name.replace("/", "_"))

    /**
     * The link's download for the queue's active transfer: same queue, same
     * progress and notification, plus a whole-file CRC and — for rides — a
     * resume from the bytes an interrupted attempt left behind.
     */
    private fun startLinkDownload(t: Transfer) {
        val (source, name) = when (t) {
            is Transfer.Ride -> Source.SOURCE_RIDE to t.name
            is Transfer.Log -> if (t.name.isEmpty()) Source.SOURCE_LOG_TODAY to "" else Source.SOURCE_LOG to t.name
        }
        dlName = name
        if (t is Transfer.Ride) downloadedFile = null else logFile = null
        val partial = if (t is Transfer.Ride) partialRideFile(name) else null
        val prefix = partial?.takeIf { it.exists() && it.length() > 0 }?.let { runCatching { it.readBytes() }.getOrNull() }
        var handle: LinkClient.Handle? = null
        handle = link.download(source, name, object : LinkClient.DownloadListener {
            override fun onBegin(size: Long, offset: Long) {
                if (dlHandle !== handle) return
                dlLastActivity = SystemClock.elapsedRealtime()
                dlExpected = size.toInt()
                TransferCenter.update(t.transferId, completed = offset, total = size, indeterminate = false)
            }

            override fun onProgress(received: Long, total: Long) {
                if (dlHandle !== handle) return
                dlLastActivity = SystemClock.elapsedRealtime()
                downloadProgress = if (total > 0) min(1.0, received.toDouble() / total) else 0.0
                TransferCenter.update(t.transferId, completed = received)
            }

            override fun onDone(data: ByteArray) {
                partial?.delete()
                if (dlHandle !== handle) return
                dlHandle = null
                saveDownload(data)
            }

            override fun onFail(code: ResultCode, detail: String, partial0: ByteArray?) {
                // Keep what arrived, so the next try resumes (even after a drop).
                if (partial != null) {
                    if (code == ResultCode.RESULT_CRC_MISMATCH || code == ResultCode.RESULT_NOT_FOUND ||
                        partial0 == null || partial0.isEmpty()
                    ) {
                        partial.delete()
                    } else {
                        runCatching { partial.writeBytes(partial0) }
                    }
                }
                if (dlHandle !== handle) return
                dlHandle = null
                when (code) {
                    ResultCode.RESULT_RECORDING -> {
                        ridesCheckedThisLink = true
                        cancelAllTransfers("Device busy — stop the ride first")
                    }
                    ResultCode.RESULT_NO_SD -> cancelAllTransfers("The device's SD card isn't available")
                    ResultCode.RESULT_NOT_FOUND -> { lastMessage = "${t.displayName} isn't on the device"; endActiveTransfer() }
                    ResultCode.RESULT_CRC_MISMATCH -> { lastMessage = "Transfer corrupted — try again"; endActiveTransfer() }
                    else -> { lastMessage = "Transfer failed — try again"; endActiveTransfer() }
                }
            }
        }, prefix = prefix)
        // (A refusal reported before download() returned has already moved the queue on.)
        if (dlActive === t) dlHandle = handle
    }

    private fun publishQueue() {
        val names = dlQueue.map { it.displayName }
        if (names != queuedDownloads) queuedDownloads = names
        dlActive?.let { TransferCenter.update(it.transferId, waiting = dlQueue.size) }
    }

    /**
     * Run whatever asked for the line while it was busy. Called once the queue is
     * empty, so these never race a transfer for the device's request slot.
     */
    private fun runDeferredListRequests() {
        if (listRefreshPending) { listRefreshPending = false; refreshRides() }
        if (logListPending) { logListPending = false; requestLogList() }
    }

    /**
     * A device that stops mid-stream (or never answers) must not strand the queue
     * behind a transfer that will never finish.
     */
    private fun armDownloadWatchdog() {
        dlWatchdog?.cancel()
        dlLastActivity = SystemClock.elapsedRealtime()
        dlWatchdog = scope.launch {
            while (isActive) {
                delay(2_000)
                if (dlActive == null) return@launch
                if (SystemClock.elapsedRealtime() - dlLastActivity > 20_000) {
                    lastMessage = "${dlActive?.displayName ?: "Transfer"} timed out — try again"
                    endActiveTransfer()
                    return@launch
                }
            }
        }
    }

    private fun handleRidesNotify(d: ByteArray) {
        when (d.firstOrNull()?.toInt()?.and(0xFF) ?: return) {
            0x01 -> {   // list entry: [u32 size][name]
                if (d.size <= 5) return
                ridesBuilding.add(
                    RideFile(
                        name = String(d, 5, d.size - 5, Charsets.UTF_8),
                        size = le32(d, 1),
                    ),
                )
            }

            0x03 -> {   // list done
                loadingRides = false
                ridesCheckedThisLink = true
                publishRideList()
            }

            0x30 -> {   // log-list entry: [u32 size][name]
                if (d.size <= 5) return
                logsBuilding.add(
                    LogFile(String(d, 5, d.size - 5, Charsets.UTF_8), le32(d, 1)),
                )
            }

            0x31 -> {   // log-list done
                loadingLogs = false
                deviceLogs = logsBuilding.sortedByDescending { it.name }   // newest day first
            }

            0x10 -> {   // download start: [u32 total]
                // Ignore a stream we didn't ask for: after a timeout or a
                // dropped link the device can still be pushing an abandoned
                // file, and those bytes must not land in the next buffer.
                if (dlActive == null || d.size <= 4) return
                dlLastActivity = SystemClock.elapsedRealtime()
                dlExpected = le32(d, 1)
                dlBuffer = java.io.ByteArrayOutputStream(max(dlExpected, 1024))
                dlNextSeq = 0
                dlActive?.let {
                    TransferCenter.update(
                        it.transferId, completed = 0, total = dlExpected.toLong(), indeterminate = false,
                    )
                }
            }

            0x11 -> {   // chunk: [u16 seq][payload]
                if (dlActive == null || dlExpected <= 0 || d.size <= 3) return
                dlLastActivity = SystemClock.elapsedRealtime()
                val seq = le16(d, 1)
                // Strict in-order: only append the chunk we're expecting next.
                // Anything else (a duplicate from a resend, or a chunk that
                // arrived after a gap) is dropped; the device resends from
                // dlNextSeq.
                if (seq == dlNextSeq) {
                    dlBuffer.write(d, 3, d.size - 3)
                    dlNextSeq = (dlNextSeq + 1) and 0xFFFF
                    downloadProgress = min(1.0, dlBuffer.size().toDouble() / dlExpected)
                    dlActive?.let { TransferCenter.update(it.transferId, completed = dlBuffer.size().toLong()) }
                }
            }

            0x14 -> {   // window end — tell the device the next seq we need
                // Only ack a stream we're actually collecting — one we asked for
                // AND whose [0x10] header we saw. Acking anything else would
                // answer an abandoned transfer with our seq 0 and make the
                // device resend that whole file. Staying quiet lets its 5s ack
                // timeout drop the stale stream and pick up our request instead.
                if (dlActive == null || dlExpected <= 0) return
                dlLastActivity = SystemClock.elapsedRealtime()
                writeChar(
                    ridesChar,
                    byteArrayOf(0x04, (dlNextSeq and 0xFF).toByte(), (dlNextSeq shr 8).toByte()),
                )
            }

            0x12 -> { if (dlActive != null) finishDownload() }
            0x13 -> Unit   // delete ack (already removed locally)

            0x1F -> {   // error (e.g. recording in progress)
                // Only surface a toast if the user was actively downloading; the
                // routine list-refresh fails silently mid-ride (the Rides tab
                // shows an "in progress" banner + the already-synced rides).
                loadingRides = false
                ridesCheckedThisLink = true
                if (dlActive == null) return
                // A recording device refuses every file, so drop the whole queue
                // rather than failing each one in turn with its own toast.
                cancelAllTransfers("Device busy — stop the ride first")
            }
        }
    }

    private fun publishRideList() {
        val listed = ridesBuilding.sortedByDescending { it.name }   // newest first
        ridesBuilding = mutableListOf()
        // Unchanged list: leave `rides` alone so nothing recomposes.
        if (listed != rides) rides = listed
        RideListingStore.save(listed, settingsDeviceId)
    }

    private fun finishDownload() {
        val bytes = dlBuffer.toByteArray()
        // A short transfer means packets were lost, and a zero-length one means
        // no [0x10] header ever arrived. Either way the bytes in hand aren't the
        // file — never write them out, least of all under the requested name.
        if (dlExpected <= 0 || bytes.size != dlExpected) {
            lastMessage = if (dlExpected <= 0) "Transfer failed — try again"
                          else "Transfer incomplete (${bytes.size}/$dlExpected bytes) — try again"
            endActiveTransfer()
            return
        }
        saveDownload(bytes)
    }

    /** A whole file arrived (either protocol): report it, release the line, save it. */
    private fun saveDownload(bytes: ByteArray) {
        // Take the name BEFORE releasing the line — starting the next queued
        // transfer clears it (`bytes` is already a copy).
        val wasLog = downloadingLog
        val name = if (wasLog) (downloadingName ?: "diag") else dlName
        dlActive?.let {
            TransferCenter.finish(
                it.transferId, success = true,
                message = if (wasLog) "Log downloaded" else "$name downloaded",
            )
        }
        endActiveTransfer()

        if (wasLog) {
            var fname = name.replace("/", "_")
            if (!fname.endsWith(".log")) fname += ".log"
            runCatching {
                val dir = File(app.cacheDir, "logs").apply { mkdirs() }
                val out = File(dir, "opentrailpaper-$fname")
                out.writeBytes(bytes)
                logFile = out
            }.onFailure { lastMessage = "Log save failed: ${it.message}" }
            return
        }
        // Persist to the cache so it's available offline and never re-fetched.
        runCatching {
            val out = cachedRideFile(name)
            out.writeBytes(bytes)
            downloadedFile = out
            lastMessage = "$name ready"
        }.onFailure { lastMessage = "Save failed: ${it.message}" }
    }

    // Downloaded rides are cached here so they never need re-downloading.
    fun ridesCacheDir(): File = File(app.filesDir, "rides").apply { mkdirs() }
    fun cachedRideFile(name: String): File = File(ridesCacheDir(), name)
    fun isCached(name: String): Boolean = cachedRideFile(name).exists()

    /** Rides already downloaded to this phone — available offline. */
    fun cachedRides(): List<RideFile> =
        (ridesCacheDir().listFiles() ?: emptyArray())
            .filter { it.extension.lowercase() == "fit" }
            .map { RideFile(it.name, it.length().toInt()) }
            .sortedByDescending { it.name }   // newest first

    // MARK: routes

    fun refreshRoutes() {
        if (linkReady) {
            if (!has(Feature.FEATURE_ROUTES)) return
            loadingRoutes = true
            listFiles(ListKind.LIST_ROUTES) { files ->
                loadingRoutes = false
                if (files != null) deviceRoutes = files.map { it.name }.sorted()
            }
            return
        }
        if (routeChar == null) return
        deviceRoutes = emptyList()
        loadingRoutes = true
        writeChar(routeChar, byteArrayOf(0x06))
    }

    fun deleteRoute(name: String) {
        if (linkReady) {
            if (!has(Feature.FEATURE_ROUTES)) return
            deviceRoutes = deviceRoutes.filterNot { it == name }
            deleteFile(ListKind.LIST_ROUTES, name)
            return
        }
        if (routeChar == null) return
        deviceRoutes = deviceRoutes.filterNot { it == name }
        writeChar(routeChar, byteArrayOf(0x07) + name.toByteArray())
    }

    private fun handleRouteNotify(d: ByteArray) {
        when (d.firstOrNull()?.toInt()?.and(0xFF) ?: return) {
            0x20 -> deviceRoutes = deviceRoutes + String(d, 1, d.size - 1, Charsets.UTF_8)
            0x21 -> { loadingRoutes = false; deviceRoutes = deviceRoutes.sorted() }
            0x22 -> Unit   // delete ack
            0x23 -> {      // device received + parsed the route
                lastUploadProgress = null
                routeSent = true
                routeReceived = true
            }

            0x24 -> {      // device got the upload but couldn't read the route
                lastUploadProgress = null
                routeSent = false
                routeReceived = false
                lastMessage = "Device couldn’t read the route — try sending again"
            }

            0x25 -> {      // starred segments: [status][u16 count]
                if (d.size < 4) return
                val count = (d[2].toInt() and 0xFF) or ((d[3].toInt() and 0xFF) shl 8)
                segmentsSupported = true
                deviceSegmentCount = if (count == 0xFFFF) null else count
                // The newest blob version the firmware reads; absent = 1 (no elevation).
                deviceSegmentVersion = if (d.size >= 5) d[4].toInt() and 0xFF else 1
                val status = d[1].toInt() and 0xFF
                if (status != 0) segmentAck?.let { segmentAck = null; it.complete(status == 1) }
            }
        }
    }

    // MARK: starred segments (route characteristic, 0x09..0x0C)

    /** Starred segments the device holds; null = it hasn't said (or has none yet). */
    var deviceSegmentCount by mutableStateOf<Int?>(null); private set
    /**
     * Does the connected firmware take segments? null = not asked yet. Firmware
     * before them never answers the query, which is how false is found.
     */
    var segmentsSupported by mutableStateOf<Boolean?>(null); private set
    /** The newest segment blob version the device reads (2 = with elevation). */
    var deviceSegmentVersion by mutableStateOf(1); private set
    private var segmentAck: CompletableDeferred<Boolean>? = null

    /** SegmentsInfo over the link: the answer to GetSegments, and pushed ahead of an upload's TransferDone. */
    private fun onSegmentsInfo(g: SegmentsInfo) {
        segmentsSupported = true
        deviceSegmentCount = if (g.present) g.count else null
        deviceSegmentVersion = maxOf(1, g.version)
    }

    /** Ask the device how many segments it has (GetSegments over the link, else [0x0C] -> [0x25][0][u16]). */
    fun querySegments() {
        if (linkReady) {
            if (!has(Feature.FEATURE_SEGMENTS)) { segmentsSupported = false; return }
            link.request(PhoneMsg.newBuilder().setGetSegments(GetSegments.getDefaultInstance())) { m ->
                if (m.hasSegments()) onSegmentsInfo(m.segments)
                true
            }
            return
        }
        val ch = routeChar ?: return
        writeChar(ch, byteArrayOf(0x0C))
        scope.launch {
            delay(4000)
            if (segmentsSupported == null && routeChar != null) segmentsSupported = false
        }
    }

    /**
     * Send the whole starred set ([com.raemond.opentrailpaper.data.StravaSegments.encode])
     * and wait for the device to accept it. False when it refused, the link
     * dropped, or no answer came within 30 s. Paced by [GattQueue] like routes.
     */
    suspend fun uploadSegments(blob: ByteArray): Boolean {
        if (linkReady) {
            // TARGET_SEGMENTS: the device pushes SegmentsInfo (the new count)
            // just ahead of the TransferDone, PARSE_ERROR when it refused.
            if (!has(Feature.FEATURE_SEGMENTS)) { segmentsSupported = false; return false }
            val done = CompletableDeferred<Boolean>()
            link.upload(
                UploadBegin.newBuilder().setTarget(Target.TARGET_SEGMENTS).setName("starred"),
                blob,
                object : LinkClient.UploadListener {
                    override fun onDone(code: ResultCode, detail: String) {
                        if (code != ResultCode.RESULT_OK) android.util.Log.i(LINK_TAG, "segments upload: $code $detail")
                        done.complete(code == ResultCode.RESULT_OK)
                    }
                },
            )
            return done.await()
        }
        val ch = routeChar ?: return false
        val maxLen = maxPayload - 1
        val packets = mutableListOf(byteArrayOf(0x09))
        var i = 0
        while (i < blob.size) {
            val end = min(i + maxLen, blob.size)
            packets += byteArrayOf(0x0A) + blob.copyOfRange(i, end)
            i = end
        }
        packets += byteArrayOf(0x0B)
        segmentAck?.complete(false)
        val ack = CompletableDeferred<Boolean>()
        segmentAck = ack
        packets.forEach { writeChar(ch, it) }
        return withTimeoutOrNull(30_000 + packets.size * 50L) { ack.await() } ?: run {
            if (segmentAck === ack) segmentAck = null
            false
        }
    }

    /**
     * Send a route as GPX plus its turn cues.
     *
     * The packets are enqueued in one go and paced by [GattQueue] — each write
     * waits for the device's ACK before the next is issued, which is both the
     * flow control iOS gets from its 12 ms sleep and stricter than it.
     */
    fun uploadRoute(name: String, gpx: String, maneuvers: List<Maneuver> = emptyList()) {
        if (linkReady) { uploadRouteLink(name, gpx, maneuvers); return }
        if (routeChar == null) { lastMessage = "Not connected"; return }
        val data = gpx.toByteArray(Charsets.UTF_8)
        val maxLen = maxPayload - 1

        val packets = mutableListOf<ByteArray>()
        packets += byteArrayOf(0x01) + name.toByteArray().copyOf(min(name.toByteArray().size, 38))
        var i = 0
        while (i < data.size) {                                   // 0x02 data
            val end = min(i + maxLen, data.size)
            packets += byteArrayOf(0x02) + data.copyOfRange(i, end)
            i = end
        }
        packets += byteArrayOf(0x03)                              // end track

        for (m in maneuvers) {                                    // 0x04 turns
            val p = Packet(maxLen + 1)
            p.u8(0x04)
            p.i32((m.lat * 1e7).roundToLong().toInt())
            p.i32((m.lon * 1e7).roundToLong().toInt())
            // Trimmed to the device's own maneuver buffer (routes.h
            // MANEUVER_TEXT), on a codepoint boundary — the firmware's snprintf
            // would otherwise cut a two-byte character in half.
            val text = DeviceText.maneuverText(m.text).toByteArray(Charsets.UTF_8)
            p.raw(text.copyOf(min(text.size, maxLen - 8)))
            packets += p.bytes()
        }
        packets += byteArrayOf(0x05)                              // end nav

        lastUploadProgress = 0.0
        routeSent = false
        routeReceived = false
        var written = 0
        var writtenBytes = 0L
        val total = packets.size
        val ch = routeChar
        TransferCenter.begin(
            ROUTE_TRANSFER, TransferCenter.Kind.ROUTE, "Sending route", detail = name,
            total = packets.sumOf { it.size }.toLong(),
        )
        packets.forEach { pkt ->
            writeChar(ch, pkt) {
                written += 1
                writtenBytes += pkt.size
                lastUploadProgress = written.toDouble() / total
                TransferCenter.update(ROUTE_TRANSFER, completed = writtenBytes)
                if (written == total) {
                    lastUploadProgress = null
                    TransferCenter.finish(ROUTE_TRANSFER, success = true, message = "Route “$name” sent")
                    // The writes have landed; the button now shows "Sent".
                    // Firmware that notifies back (0x23/0x24) upgrades that to a
                    // real "Received by device" — see handleRouteNotify.
                    routeSent = true
                    lastMessage = "Route “$name” sent — ${maneuvers.size} turns"
                }
            }
        }
    }

    private var routeUpload: LinkClient.Handle? = null

    /**
     * The link's route: the GPX as an upload (TransferDone = parsed and
     * stored), then the turn cues in pages and RouteFinish, whose Result
     * raises "Start navigation?" on the device.
     */
    private fun uploadRouteLink(name: String, gpx: String, maneuvers: List<Maneuver>) {
        if (!has(Feature.FEATURE_ROUTES)) { lastMessage = "This firmware can't take routes"; return }
        val data = gpx.toByteArray(Charsets.UTF_8)
        val limit = deviceHello?.routeMaxBytes ?: 0
        if (limit > 0 && data.size > limit) {
            lastMessage = "Route too large for the device (${data.size / 1024} KB)"
            return
        }
        routeUpload?.cancel()
        lastUploadProgress = 0.0
        routeSent = false
        routeReceived = false
        TransferCenter.begin(
            ROUTE_TRANSFER, TransferCenter.Kind.ROUTE, "Sending route", detail = name,
            total = data.size.toLong(),
        )
        var handle: LinkClient.Handle? = null
        handle = link.upload(
            UploadBegin.newBuilder().setTarget(Target.TARGET_ROUTE).setName(LinkText.cut(name, 38)),
            data,
            object : LinkClient.UploadListener {
                override fun onProgress(sent: Long, acked: Long, total: Long) {
                    if (routeUpload !== handle) return
                    lastUploadProgress = sent.toDouble() / max(total, 1)
                    TransferCenter.update(ROUTE_TRANSFER, completed = sent)
                }

                override fun onDone(code: ResultCode, detail: String) {
                    if (routeUpload !== handle) return
                    routeUpload = null
                    lastUploadProgress = null
                    if (code != ResultCode.RESULT_OK) {
                        routeSent = false
                        lastMessage = if (code == ResultCode.RESULT_PARSE_ERROR) {
                            "Device couldn’t read the route — try sending again"
                        } else {
                            "Route not sent (${detail.ifEmpty { code.name }})"
                        }
                        TransferCenter.finish(ROUTE_TRANSFER, success = false, message = lastMessage)
                        return
                    }
                    routeSent = true
                    TransferCenter.finish(ROUTE_TRANSFER, success = true, message = "Route “$name” sent")
                    finishRouteLink(name, maneuvers)
                }
            },
        )
        routeUpload = handle
    }

    private fun finishRouteLink(name: String, maneuvers: List<Maneuver>) {
        if (!has(Feature.FEATURE_NAVIGATION)) {
            routeReceived = true   // parsed and stored is all this firmware does
            lastMessage = "Route “$name” sent"
            return
        }
        val cap = deviceHello?.maxManeuvers?.takeIf { it > 0 } ?: 128
        val cues = maneuvers.take(cap)
        for (page in cues.chunked(16)) {
            link.send(
                PhoneMsg.newBuilder().setManeuvers(
                    RouteManeuvers.newBuilder().addAllItems(
                        page.map {
                            PManeuver.newBuilder()
                                .setLatE7((it.lat * 1e7).roundToLong().toInt())
                                .setLonE7((it.lon * 1e7).roundToLong().toInt())
                                .setText(DeviceText.maneuverText(it.text))
                                .build()
                        },
                    ),
                ),
            )
        }
        link.request(
            PhoneMsg.newBuilder().setRouteFinish(RouteFinish.getDefaultInstance()),
            onFail = { code, _ ->
                if (code == ResultCode.RESULT_TIMEOUT) lastMessage = "Route “$name” sent — the device didn’t confirm it"
            },
        ) { m ->
            if (m.hasResult() && m.result.code == ResultCode.RESULT_OK) {
                routeReceived = true
                lastMessage = "Route “$name” sent — ${cues.size} turns"
            } else {
                routeSent = false
                routeReceived = false
                lastMessage = "Device couldn’t read the route — try sending again"
            }
            true
        }
    }

    // MARK: firmware / OTA

    /** True when the device is running something other than the newest release. */
    val updateAvailable: Boolean
        get() {
            val tag = FirmwareRelease.latest?.tag ?: return false
            return deviceFirmware.isNotEmpty() && deviceFirmware != tag
        }

    fun queryDeviceFirmware() {
        // Over the link the version came in DeviceHello.
        if (linkReady) deviceHello?.firmware?.let(::onFirmwareVersion) else writeChar(otaChar, byteArrayOf(0x05))
    }

    private var otaUpload: LinkClient.Handle? = null

    private val otaPath: Boolean get() = if (linkReady) has(Feature.FEATURE_FIRMWARE_UPDATE) else otaChar != null

    private fun keepAwake(on: Boolean) { keepScreenOn = on }

    fun startFirmwareUpdate() {
        if (!otaPath) { otaMessage = "Not connected"; return }
        val release = FirmwareRelease.latest ?: run {
            otaMessage = "No release found — check for updates first"
            return
        }
        keepAwake(true)
        otaMessage = "Downloading ${release.tag}…"
        TransferCenter.begin(
            OTA_TRANSFER, TransferCenter.Kind.FIRMWARE, "Firmware ${release.tag}",
            detail = "Downloading from GitHub…", total = release.size.toLong(),
            ble = true, network = true,
        )
        scope.launch {
            runCatching { FirmwareRelease.image(release, OTA_TRANSFER) }
                .onSuccess { startFirmwareUpload(it, release.tag) }
                .onFailure {
                    keepAwake(false)
                    otaMessage = "Download failed — check your connection"
                    TransferCenter.finish(OTA_TRANSFER, success = false, message = "Download failed")
                }
        }
    }

    private fun startFirmwareUpload(data: ByteArray, tag: String) {
        if (!otaPath) {
            keepAwake(false); otaMessage = "Not connected"
            TransferCenter.finish(OTA_TRANSFER, success = false, message = "Not connected")
            return
        }
        TransferCenter.begin(
            OTA_TRANSFER, TransferCenter.Kind.FIRMWARE, "Firmware $tag",
            detail = "Sending to the device…", total = data.size.toLong(),
        )
        otaTargetVersion = tag
        otaData = data
        otaSentBytes = 0
        otaCommitSent = false
        otaInProgress = true
        otaPhase = OtaPhase.SENDING
        otaProgress = 0.0
        otaMessage = "Preparing…"
        otaWatchdog?.cancel(); otaWatchdog = null

        if (linkReady) {
            // CRC-32 over the whole image, checked by the device before it saves.
            var handle: LinkClient.Handle? = null
            handle = link.upload(
                UploadBegin.newBuilder().setTarget(Target.TARGET_FIRMWARE).setName(LinkText.cut(tag, 63)),
                data,
                object : LinkClient.UploadListener {
                    override fun onProgress(sent: Long, acked: Long, total: Long) {
                        if (otaUpload !== handle) return
                        if (otaPhase != OtaPhase.SENDING) { otaPhase = OtaPhase.SENDING; otaMessage = "Sending firmware…" }
                        otaSentBytes = sent.toInt()
                        otaProgress = sent.toDouble() / max(total, 1)
                        TransferCenter.update(OTA_TRANSFER, completed = sent)
                    }

                    override fun onWaiting() {
                        if (otaUpload !== handle) return
                        otaPhase = OtaPhase.SAVING
                        otaMessage = "Saving to the device…"
                        TransferCenter.update(OTA_TRANSFER, detail = "Saving to the device…", indeterminate = true)
                    }

                    override fun onDone(code: ResultCode, detail: String) {
                        if (otaUpload !== handle) return
                        otaUpload = null
                        if (code == ResultCode.RESULT_OK) {
                            otaCommitSent = true   // saved: the reboot that follows is expected
                            otaSaved()
                        } else {
                            otaFinish(
                                OtaPhase.FAILED,
                                "Transfer failed (${detail.ifEmpty { code.name }}). " +
                                    "The device is unchanged — tap to try again.",
                            )
                        }
                    }
                },
            )
            otaUpload = handle
            return
        }

        // begin: [0x01][u32 size][32-char md5 hex]
        val md5 = MessageDigest.getInstance("MD5").digest(data)
            .joinToString("") { "%02x".format(it) }
        val cmd = Packet(37)
        cmd.u8(0x01)
        cmd.u32(data.size)
        cmd.raw(md5.toByteArray())
        writeChar(otaChar, cmd.bytes())
    }

    /**
     * Hand the whole remaining image to the queue. Where iOS pumps chunks as
     * CoreBluetooth reports the pipe drained, the queue here already issues one
     * packet per completion callback, so enqueuing everything at once IS the
     * pump — and the commit lands last simply by being enqueued last.
     */
    private fun pumpOtaChunks() {
        if (!otaInProgress || otaChar == null || otaCommitSent) return
        val size = chunkSize
        var offset = 0
        val total = otaData.size
        while (offset < total) {
            val end = min(offset + size, total)
            val pkt = byteArrayOf(0x02) + otaData.copyOfRange(offset, end)
            val payload = end - offset
            writeChar(otaChar, pkt, withResponse = false) {
                otaSentBytes += payload
                otaProgress = otaSentBytes.toDouble() / max(total, 1)
                TransferCenter.update(OTA_TRANSFER, completed = otaSentBytes.toLong())
            }
            offset = end
        }
        otaCommitSent = true
        writeChar(otaChar, byteArrayOf(0x03)) {                   // commit
            otaPhase = OtaPhase.SAVING
            otaMessage = "Saving to the device…"
            TransferCenter.update(OTA_TRANSFER, detail = "Saving to the device…", indeterminate = true)
        }
    }

    /** Fail the update if the device doesn't reach the new version in time. */
    private fun armOtaWatchdog(seconds: Long, failMessage: String) {
        otaWatchdog?.cancel()
        otaWatchdog = scope.launch {
            delay(seconds * 1000)
            if (otaInProgress) otaFinish(OtaPhase.FAILED, failMessage)
        }
    }

    private fun otaFinish(phase: OtaPhase, msg: String) {
        TransferCenter.finish(
            OTA_TRANSFER, success = phase == OtaPhase.DONE,
            message = if (phase == OtaPhase.DONE) "Updated to $deviceFirmware" else msg,
        )
        otaWatchdog?.cancel(); otaWatchdog = null
        otaInProgress = false
        otaPhase = phase
        otaMessage = msg
        keepAwake(false)
    }

    private fun handleOtaNotify(d: ByteArray) {
        when (d.firstOrNull()?.toInt()?.and(0xFF) ?: return) {
            0xA3 -> onFirmwareVersion(String(d, 1, d.size - 1, Charsets.UTF_8))   // running version

            0xA0 -> {
                otaPhase = OtaPhase.SENDING
                otaMessage = "Sending firmware…"
                pumpOtaChunks()
            }

            0xA1 -> otaSaved()   // received + saved to SD

            0xA2 -> otaFinish(OtaPhase.FAILED, "Update canceled.")

            0xAF -> {   // error
                val code = if (d.size > 1) d[1].toInt() and 0xFF else -1
                otaFinish(
                    OtaPhase.FAILED,
                    "Transfer failed (error $code). The device is unchanged — tap to try again.",
                )
            }
        }
    }

    /** The device's running firmware: the legacy A3 reply, or DeviceHello. */
    private fun onFirmwareVersion(version: String) {
        deviceFirmware = version
        if (otaTargetVersion.isNotEmpty() && deviceFirmware == otaTargetVersion) {
            // Now on the new version — success (this also clears an
            // earlier transient failure, e.g. a reconnect seen mid-flash).
            if (otaInProgress) {
                otaProgress = 1.0
                otaFinish(OtaPhase.DONE, "Updated to $deviceFirmware 🎉")
            } else if (otaPhase == OtaPhase.FAILED) {
                otaWatchdog?.cancel()
                otaPhase = OtaPhase.IDLE
                otaMessage = null
            }
        } else if (otaInProgress && otaCommitSent) {
            // Reconnected but STILL on the old version. The device
            // flashes from SD and reboots ONCE MORE, so don't fail yet —
            // give it a short grace for that second reboot to land.
            otaPhase = OtaPhase.VERIFYING
            otaMessage = "Installing — flashing from the SD card…"
            TransferCenter.update(
                OTA_TRANSFER, detail = "Installing — flashing from the SD card…", indeterminate = true,
            )
            armOtaWatchdog(
                60,
                "Device restarted but is still on $deviceFirmware. The install " +
                    "didn't take — try again, or use the SD-card method.",
            )
        }
    }

    /** The image is on the device's SD card and it is rebooting into it. */
    private fun otaSaved() {
        // The device reboots and flashes from SD now; wait for the reconnect
        // version-check to confirm. Arm the watchdog in case it never returns.
        otaProgress = 1.0
        otaPhase = OtaPhase.INSTALLING
        otaMessage = "Installing — the device is restarting…"
        TransferCenter.update(
            OTA_TRANSFER, detail = "Installing — the device is restarting…", indeterminate = true,
        )
        keepAwake(false)
        armOtaWatchdog(150, INSTALL_WATCHDOG_MSG)
    }

    // MARK: sensor management (the device's HR / power / cadence sensors)

    fun startSensorScan() {
        if (!appVisible) return
        if (linkReady) {
            if (!has(Feature.FEATURE_SENSORS)) return
            scanningSensors = true
            sensorCommand(SensorOp.SENSOR_OP_SCAN_START)
            return
        }
        if (sensorsChar == null) return
        scanningSensors = true
        writeChar(sensorsChar, byteArrayOf(0x01))
    }

    fun stopSensorScan() {
        if (linkReady) {
            scanningSensors = false
            sensorCommand(SensorOp.SENSOR_OP_SCAN_STOP)
            return
        }
        if (sensorsChar == null) return
        scanningSensors = false
        writeChar(sensorsChar, byteArrayOf(0x02))
    }

    /** One snapshot of the device's sensors + status, without starting a scan. */
    fun refreshSensors() {
        if (linkReady) sensorCommand(SensorOp.SENSOR_OP_LIST) else writeChar(sensorsChar, byteArrayOf(0x05))
    }

    fun pairSensor(addr: String) {
        if (linkReady) sensorCommand(SensorOp.SENSOR_OP_PAIR, addr)
        else writeChar(sensorsChar, byteArrayOf(0x03) + addr.toByteArray())
    }

    fun forgetSensor(addr: String) {
        if (linkReady) sensorCommand(SensorOp.SENSOR_OP_FORGET, addr)
        else writeChar(sensorsChar, byteArrayOf(0x04) + addr.toByteArray())
    }

    /** The SensorList answers (and the scan's pushes) land in [onLinkMessage]. */
    private fun sensorCommand(op: SensorOp, address: String = "") {
        if (!has(Feature.FEATURE_SENSORS)) return
        link.send(
            PhoneMsg.newBuilder().setSensors(
                SensorCommand.newBuilder().setOp(op).setAddress(LinkText.cut(address, 19)),
            ),
        )
    }

    private fun publishSensors(list: List<BikeSensor>) {
        sensors = list.sortedWith(
            compareByDescending<BikeSensor> { it.connected }
                .thenByDescending { it.paired }
                .thenByDescending { it.rssi },
        )
    }

    /** Connected sensors whose kind mask includes [bit] (1 HR, 2 power, 4 cadence, 8 radar, 16 speed). */
    fun connectedSensor(bit: Int): BikeSensor? =
        sensors.firstOrNull { it.connected && it.kindsMask and bit != 0 }

    // ---------------------------------------------------------------------
    // MARK: - Meshtastic mesh
    //
    // Protocol, both directions, is documented in src/ble_server.cpp next to the
    // opcodes; companion-ios/Sources/BLEManager.swift is the other half of this.
    // ---------------------------------------------------------------------

    /**
     * Ask for everything the Mesh screen shows. Called when the characteristic
     * comes up and whenever the device says something changed.
     */
    fun refreshMesh() {
        if (linkReady) {
            val topics = mutableListOf(
                MeshTopic.MESH_TOPIC_STATE, MeshTopic.MESH_TOPIC_HISTORY,
                MeshTopic.MESH_TOPIC_NODES, MeshTopic.MESH_TOPIC_CHANNELS,
            )
            if (meshPresets.isEmpty()) topics += MeshTopic.MESH_TOPIC_PRESETS
            if (meshRegions.isEmpty() && has(Feature.FEATURE_MESH_RADIO_CONFIG)) topics += MeshTopic.MESH_TOPIC_REGIONS
            // A fresh history replaces the old; half-built pages from an
            // earlier ask must not leak into it.
            meshMessagesBuilding.clear()
            meshNodesBuilding.clear()
            meshCommand { setGet(MeshGet.newBuilder().addAllTopics(topics)) }
            return
        }
        if (meshChar == null) return
        writeChar(meshChar, byteArrayOf(0x01))     // state
        writeChar(meshChar, byteArrayOf(0x03))     // history
        writeChar(meshChar, byteArrayOf(0x04))     // nodes
        writeChar(meshChar, byteArrayOf(0x0c))     // channels
        // Fixed for the life of the firmware, so once is enough. An older
        // firmware ignores 0x10 and simply never answers it.
        if (meshPresets.isEmpty()) writeChar(meshChar, byteArrayOf(0x0a))
        if (meshRegions.isEmpty()) writeChar(meshChar, byteArrayOf(0x10))
    }

    /** One mesh command over the link; its answers (and refreshed topics) land in [onLinkMessage]. */
    private fun meshCommand(build: MeshCommand.Builder.() -> Unit) {
        if (!has(Feature.FEATURE_MESH)) return
        link.send(PhoneMsg.newBuilder().setMesh(MeshCommand.newBuilder().apply(build)))
    }

    /** Sends to one node, or to the whole channel when [to] is null. */
    fun sendMeshText(text: String, to: Int? = null, channel: Int = 0) {
        if (!linkReady && meshChar == null) return
        val trimmed = text.trim()
        if (trimmed.isEmpty()) return
        // 200 bytes is the device's own cap. Cut on a character boundary so a
        // multi-byte glyph is never halved into invalid UTF-8.
        var body = trimmed.toByteArray(Charsets.UTF_8)
        if (body.size > MESH_MAX_TEXT) {
            var cut = trimmed
            while (cut.toByteArray(Charsets.UTF_8).size > MESH_MAX_TEXT) {
                cut = cut.substring(0, cut.offsetByCodePoints(cut.length, -1))
            }
            body = cut.toByteArray(Charsets.UTF_8)
        }
        meshSendRejected = false
        if (linkReady) {
            if (!has(Feature.FEATURE_MESH)) return
            link.request(
                PhoneMsg.newBuilder().setMesh(
                    MeshCommand.newBuilder().setSend(
                        MeshSend.newBuilder().setDest(to ?: MeshState.BROADCAST_ADDR).setChannel(channel)
                            .setText(String(body, Charsets.UTF_8)),
                    ),
                ),
                // A dropped link is not a refusal; no answer at all is.
                onFail = { code, _ -> if (code == ResultCode.RESULT_TIMEOUT) meshSendRejected = true },
            ) { m ->
                // MeshQueued, or Result REFUSED (radio off / outbox full).
                meshSendRejected = !m.hasMeshQueued() && !(m.hasResult() && m.result.code == ResultCode.RESULT_OK)
                true
            }
            return
        }
        val cmd = Packet(body.size + 6)
        cmd.u8(0x02)
        cmd.u32(to ?: MeshState.BROADCAST_ADDR)
        cmd.u8(channel)
        cmd.raw(body)
        writeChar(meshChar, cmd.bytes())
    }

    fun setMeshEnabled(on: Boolean) {
        if (linkReady) meshCommand { setRadioOn(on) } else writeChar(meshChar, byteArrayOf(0x06, if (on) 1 else 0))
    }

    /**
     * Renames this node on the mesh. [short] is what other apps show on a map pin,
     * so it is kept to four characters as Meshtastic does.
     */
    fun setMeshNames(long: String, short: String) {
        if (linkReady) {
            meshCommand {
                setRename(
                    MeshRename.newBuilder().setLongName(LinkText.cut(long.take(38), 39))
                        .setShortName(LinkText.cut(short.take(4), 7)),
                )
            }
            return
        }
        if (meshChar == null) return
        val l = long.take(38).toByteArray(Charsets.UTF_8)
        val s = short.take(4).toByteArray(Charsets.UTF_8)
        val cmd = Packet(l.size + s.size + 2)
        cmd.u8(0x05)
        cmd.u8(l.size)
        cmd.raw(l)
        cmd.raw(s)
        writeChar(meshChar, cmd.bytes())
    }

    /**
     * Moves the device to another channel. Note this retunes the radio — in
     * Meshtastic the channel name decides the frequency slot as well as the key,
     * so a device on "LongFast" and one on "MyTrail" cannot hear each other at
     * all. An EMPTY name means "follow the modem preset" — the interoperable
     * default, not a no-op: a stock node leaves its primary channel unnamed and
     * derives the frequency from the preset, so pinning a name is what breaks
     * interop.
     */
    fun setMeshChannel(name: String, key: Int) {
        if (linkReady) {
            meshCommand {
                setPrimary(MeshPrimary.newBuilder().setKeyIndex(key.coerceIn(1, 10)).setName(LinkText.cut(name.take(14), 15)))
            }
            return
        }
        if (meshChar == null) return
        val cmd = Packet(20)
        cmd.u8(0x07)
        cmd.u8(key.coerceIn(1, 10))
        cmd.raw(name.take(14).toByteArray(Charsets.UTF_8))
        writeChar(meshChar, cmd.bytes())
    }

    fun markMeshRead() {
        if (linkReady) meshCommand { setMarkRead(Empty.getDefaultInstance()) } else writeChar(meshChar, byteArrayOf(0x08))
    }

    fun requestMeshStats() {
        if (linkReady) {
            meshCommand { setGet(MeshGet.newBuilder().addTopics(MeshTopic.MESH_TOPIC_STATS)) }
        } else {
            writeChar(meshChar, byteArrayOf(0x09))
        }
    }

    /**
     * Switches the modem. Note this can move the frequency as well as the speed:
     * bandwidth is part of a preset, and the channel's frequency slot is
     * bandwidth-wide.
     */
    fun setMeshPreset(index: Int) {
        if (linkReady) meshCommand { setPreset(index) } else writeChar(meshChar, byteArrayOf(0x0b, index.toByte()))
    }

    /**
     * Sets the regulatory region. A legal setting, not a preference: it must match
     * both the country and the band the LoRa module was built for. The device
     * retunes and forgets everything it heard on the old band.
     */
    fun setMeshRegion(index: Int) {
        if (linkReady) meshCommand { setRegion(index) } else writeChar(meshChar, byteArrayOf(0x11, index.toByte()))
    }

    /** TX power in dBm; 0 asks for the most the region and the radio allow. */
    fun setMeshTxPower(dbm: Int) {
        if (linkReady) meshCommand { setTxPowerDbm(dbm) } else writeChar(meshChar, byteArrayOf(0x12, dbm.toByte()))
    }

    /**
     * Pins the frequency slot (1-based, like Meshtastic's channel number), or 0
     * to go back to deriving it from the channel name.
     */
    fun setMeshFreqSlot(slot: Int) {
        if (linkReady) meshCommand { setSlot(slot) } else writeChar(meshChar, byteArrayOf(0x13, slot.toByte()))
    }

    /**
     * Adds or replaces a private channel. Slot 0 is the primary and is refused by
     * the firmware — it decides the frequency.
     */
    fun setMeshPrivateChannel(index: Int, name: String, psk: ByteArray) {
        if (linkReady) {
            meshCommand {
                setSetChannel(
                    MeshChannelEdit.newBuilder().setIndex(index).setName(LinkText.cut(name.take(15), 15))
                        .setPsk(com.google.protobuf.ByteString.copyFrom(psk, 0, minOf(psk.size, 32))),
                )
            }
            return
        }
        if (meshChar == null) return
        val n = name.take(15).toByteArray(Charsets.UTF_8)
        val cmd = Packet(n.size + psk.size + 4)
        cmd.u8(0x0d)
        cmd.u8(index)
        cmd.u8(n.size)
        cmd.raw(n)
        cmd.u8(psk.size)
        cmd.raw(psk)
        writeChar(meshChar, cmd.bytes())
    }

    fun forgetMeshChannel(index: Int) {
        if (index == 0) return              // the primary cannot be forgotten
        if (linkReady) { meshCommand { setDeleteChannel(index) }; return }
        writeChar(meshChar, byteArrayOf(0x0e, index.toByte()))
    }

    /**
     * Turns position sharing on or off for one channel. The device broadcasts on a
     * distance and interval trigger, not continuously — see docs/meshtastic.md.
     */
    fun setMeshShareLocation(index: Int, on: Boolean) {
        if (linkReady) {
            meshCommand { setShare(MeshShare.newBuilder().setIndex(index).setOn(on)) }
        } else {
            writeChar(meshChar, byteArrayOf(0x0f, index.toByte(), if (on) 1 else 0))
        }
    }

    /** The lowest free private slot, or null when the device is full. */
    val firstFreeMeshChannel: Int?
        get() {
            val used = meshChannels.map { it.index }.toSet()
            return (1 until MESH_MAX_CHANNELS).firstOrNull { it !in used }
        }

    private fun handleMeshNotify(d: ByteArray) {
        when (d.firstOrNull()?.toInt()?.and(0xFF) ?: return) {
            0x90 -> {                                             // state
                if (d.size < 13) return
                val flags = d[1].toInt() and 0xFF
                val (channel, i1) = lenStringAt(d, 13)
                val (short, i2) = lenStringAt(d, i1)
                val (long, i) = lenStringAt(d, i2)
                meshState = MeshState(
                    enabled = flags and 1 != 0,
                    radioOk = flags and 2 != 0,
                    channelFollowsPreset = flags and 4 != 0,
                    nodeNum = le32(d, 2),
                    // u32 Hz widened, so 906.875 MHz does not come back negative.
                    frequencyHz = le32(d, 6).toLong() and 0xFFFF_FFFFL,
                    channelKey = d[10].toInt() and 0xFF,
                    nodeCount = d[11].toInt() and 0xFF,
                    unread = d[12].toInt() and 0xFF,
                    channel = channel,
                    shortName = short,
                    longName = long,
                    presetIndex = if (i < d.size) d[i].toInt() and 0xFF else 0,
                    // Five more trailing bytes from a firmware that lets the phone
                    // set the radio up; absent from one that fixes the region.
                    regionIndex = if (i + 5 < d.size) d[i + 1].toInt() and 0xFF else null,
                    txPowerDbm = if (i + 5 < d.size) d[i + 2].toInt() else null,
                    slotOverride = if (i + 5 < d.size) d[i + 3].toInt() and 0xFF else null,
                    slotCount = if (i + 5 < d.size) d[i + 4].toInt() and 0xFF else null,
                    activeSlot = if (i + 5 < d.size) d[i + 5].toInt() and 0xFF else null,
                )
            }

            0x91 -> {                                             // one message
                if (d.size < 26) return
                val textLen = d[25].toInt() and 0xFF
                if (d.size < 26 + textLen) return
                val flags = d[24].toInt() and 0xFF
                // The channel byte is appended AFTER the text.
                val channel = if (d.size > 26 + textLen) d[26 + textLen].toInt() and 0xFF else 0
                // The device sends both a UTC stamp and an age. Prefer the stamp —
                // it came from GPS and is exact — but it is 0 until the device has
                // a fix, and then the phone's clock minus the age is all there is.
                val utc = le32(d, 13).toLong() and 0xFFFF_FFFFL
                val age = le32(d, 17).toLong() and 0xFFFF_FFFFL
                val whenMs =
                    if (utc > 0) utc * 1000 else System.currentTimeMillis() - age
                meshMessagesBuilding.add(
                    MeshMessage(
                        id = le32(d, 1),
                        from = le32(d, 5),
                        to = le32(d, 9),
                        outgoing = flags and 1 != 0,
                        channel = channel,
                        status = MeshMessage.Status.from(flags shr 4),
                        text = String(d, 26, textLen, Charsets.UTF_8),
                        timeMs = whenMs,
                        rssi = d[21].toInt(),                     // already signed
                        snr = d[22].toInt(),
                        hops = d[23].toInt() and 0xFF,
                    ),
                )
            }

            0x92 -> {                                             // end of history
                meshMessages = meshMessagesBuilding.toList()
                meshMessagesBuilding.clear()
            }

            0x93 -> {                                             // one node
                if (d.size < 12) return
                val (short, ni) = lenStringAt(d, 12)
                val (long, i) = lenStringAt(d, ni)
                val age = le32(d, 5).toLong() and 0xFFFF_FFFFL
                // Position is appended and optional: one flag byte, then the
                // fields only if the node has actually broadcast one.
                var pos: MeshNodePosition? = null
                if (i < d.size && d[i].toInt() != 0 && d.size >= i + 1 + 16) {
                    val b = i + 1
                    val posAge = le32(d, b + 12).toLong() and 0xFFFF_FFFFL
                    pos = MeshNodePosition(
                        latitude = le32(d, b) / 1e7,
                        longitude = le32(d, b + 4) / 1e7,
                        altitudeM = le16(d, b + 8).toShort().toInt(),
                        satsInView = d[b + 10].toInt() and 0xFF,
                        precisionBits = d[b + 11].toInt() and 0xFF,
                        receivedMs = System.currentTimeMillis() - posAge,
                    )
                }
                meshNodesBuilding.add(
                    MeshNode(
                        num = le32(d, 1),
                        shortName = short,
                        longName = long,
                        lastHeardMs = System.currentTimeMillis() - age,
                        rssi = d[10].toInt(),
                        snr = d[9].toInt(),
                        hops = d[11].toInt() and 0xFF,
                        position = pos,
                    ),
                )
            }

            0x94 -> {                                             // end of nodes
                meshNodes = meshNodesBuilding.sortedByDescending { it.lastHeardMs }
                meshNodesBuilding.clear()
            }

            0x95 -> {                                             // packet counters
                if (d.size < 29) return
                meshStats = MeshStats(
                    rx = le32(d, 1), rxDropped = le32(d, 5),
                    rxOtherChannel = le32(d, 9), rxDuplicate = le32(d, 13),
                    tx = le32(d, 17), txFailed = le32(d, 21), acksRx = le32(d, 25),
                )
            }

            0x96 -> refreshMesh()                                 // something changed

            0x97 -> meshSendRejected = false                      // queued
            0x98 -> meshSendRejected = true                       // refused

            0x99 -> {                                             // one modem preset
                if (d.size < 6) return
                meshPresetsBuilding.add(
                    MeshPreset(
                        index = d[1].toInt() and 0xFF,
                        name = lenStringAt(d, 6).first,
                        sf = d[2].toInt() and 0xFF,
                        bandwidthKhz = le16(d, 3) / 10.0,
                        codingRate = d[5].toInt() and 0xFF,
                    ),
                )
            }

            0x9a -> {                                             // end of presets
                meshPresets = meshPresetsBuilding.toList()
                meshPresetsBuilding.clear()
            }

            0x9d -> {                                             // one region
                if (d.size < 15) return
                meshRegionsBuilding.add(
                    MeshRegion(
                        index = d[1].toInt() and 0xFF,
                        startHz = le32(d, 2).toLong() and 0xFFFF_FFFFL,
                        endHz = le32(d, 6).toLong() and 0xFFFF_FFFFL,
                        spacingHz = le32(d, 10).toLong() and 0xFFFF_FFFFL,
                        powerLimitDbm = d[14].toInt(),
                        name = lenStringAt(d, 15).first,
                    ),
                )
            }

            0x9e -> {                                             // end of regions
                meshRegions = meshRegionsBuilding.toList()
                meshRegionsBuilding.clear()
            }

            0x9b -> {                                             // one channel, with its key
                if (d.size < 3) return
                val (name, after) = lenStringAt(d, 3)
                if (after >= d.size) return
                val pskLen = d[after].toInt() and 0xFF
                val i = after + 1
                if (i + pskLen > d.size) return
                meshChannelsBuilding.add(
                    MeshChannel(
                        index = d[1].toInt() and 0xFF,
                        name = name,
                        hash = d[2].toInt() and 0xFF,
                        psk = d.copyOfRange(i, i + pskLen),
                        sharesLocation = d.size > i + pskLen && d[i + pskLen].toInt() != 0,
                    ),
                )
            }

            0x9c -> {                                             // end of channels
                meshChannels = meshChannelsBuilding.sortedBy { it.index }
                meshChannelsBuilding.clear()
            }
        }
    }

    private fun handleSensorsNotify(d: ByteArray) {
        when (d.firstOrNull()?.toInt()?.and(0xFF) ?: return) {
            0x10 -> sensorsBuilding = mutableListOf()             // list begin

            0x11 -> {                                             // entry
                if (d.size < 5) return
                val mask = d[1].toInt() and 0xFF
                val flags = d[2].toInt() and 0xFF
                val rssi = d[3].toInt()                           // already signed
                val nameLen = d[4].toInt() and 0xFF
                if (d.size < 5 + nameLen) return
                val name = String(d, 5, nameLen, Charsets.UTF_8)
                val addr = String(d, 5 + nameLen, d.size - 5 - nameLen, Charsets.UTF_8)
                if (addr.isEmpty()) return
                sensorsBuilding.add(
                    BikeSensor(
                        addr = addr,
                        name = name.ifEmpty { addr },
                        kindsMask = mask,
                        connected = flags and 1 != 0,
                        paired = flags and 2 != 0,
                        rssi = rssi,
                    ),
                )
            }

            0x12 -> publishSensors(sensorsBuilding)                // list end — publish
        }
    }

    // MARK: vector-map upload (phone -> device SD, mirrors the OTA transfer)

    val canUploadMap: Boolean
        get() = if (linkReady) has(Feature.FEATURE_MAPS) || has(Feature.FEATURE_MAP_TILES) else mapChar != null

    private var mapUpload: LinkClient.Handle? = null
    private var tileUpload: LinkClient.Handle? = null

    /** Tiles go to the SD card, so a device reporting none can't take them —
     *  say so up front instead of letting the job end in "Some tiles failed". */
    val sdCardBlocksMaps: Boolean get() = status.sdCard.isProblem

    fun uploadMap(ebm: ByteArray, name: String) {
        if (linkReady) { uploadMapLink(ebm, name); return }
        if (mapChar == null) { mapMessage = "Not connected"; return }
        mapData = ebm
        mapSentBytes = 0
        mapEndSent = false
        mapUploading = true
        mapProgress = 0.0
        mapMessage = "Sending map…"
        keepAwake(true)
        TransferCenter.begin(
            MAP_TRANSFER, TransferCenter.Kind.MAP_UPLOAD, "Sending map", detail = name,
            total = ebm.size.toLong(),
        )

        val cmd = Packet(5 + name.length)
        cmd.u8(0x01)
        cmd.u32(ebm.size)
        cmd.raw(name.toByteArray())
        writeChar(mapChar, cmd.bytes())
    }

    private fun uploadMapLink(ebm: ByteArray, name: String) {
        if (!has(Feature.FEATURE_MAPS)) { mapMessage = "This firmware can't take whole maps"; return }
        mapUpload?.cancel()
        mapData = ebm
        mapUploading = true
        mapProgress = 0.0
        mapMessage = "Sending map…"
        keepAwake(true)
        TransferCenter.begin(
            MAP_TRANSFER, TransferCenter.Kind.MAP_UPLOAD, "Sending map", detail = name,
            total = ebm.size.toLong(),
        )
        var handle: LinkClient.Handle? = null
        handle = link.upload(
            UploadBegin.newBuilder().setTarget(Target.TARGET_MAP).setName(LinkText.cut(name, 50)),
            ebm,
            object : LinkClient.UploadListener {
                override fun onProgress(sent: Long, acked: Long, total: Long) {
                    if (mapUpload !== handle) return
                    mapProgress = sent.toDouble() / max(total, 1)
                    TransferCenter.update(MAP_TRANSFER, completed = sent)
                }

                override fun onWaiting() {
                    if (mapUpload === handle) mapMessage = "Saving to device…"
                }

                override fun onDone(code: ResultCode, detail: String) {
                    if (mapUpload !== handle) return
                    mapUpload = null
                    if (code == ResultCode.RESULT_OK) mapInstalled() else mapFailed(detail.ifEmpty { code.name })
                }
            },
        )
        mapUpload = handle
    }

    private fun mapInstalled() {
        mapUploading = false
        mapProgress = 1.0
        mapMessage = "Map installed"
        TransferCenter.finish(MAP_TRANSFER, success = true, message = "Map installed")
        keepAwake(false)
        refreshDeviceMaps()
    }

    private fun mapFailed(code: String) {
        mapUploading = false
        keepAwake(false)
        mapMessage = "Map upload failed ($code)"
        TransferCenter.finish(MAP_TRANSFER, success = false, message = "Map upload failed ($code)")
    }

    fun cancelMapUpload() {
        if (linkReady) {
            mapUpload?.let { mapUpload = null; it.cancel() }
            mapUploading = false
            keepAwake(false)
            mapMessage = "Canceled"
            TransferCenter.finish(MAP_TRANSFER, success = false, message = "Canceled")
            return
        }
        queue.clear()
        writeChar(mapChar, byteArrayOf(0x04))
        mapUploading = false
        keepAwake(false)
        mapMessage = "Canceled"
        TransferCenter.finish(MAP_TRANSFER, success = false, message = "Canceled")
    }

    /** Ask the device which map areas it already has (streamed back via notify). */
    fun refreshDeviceMaps() {
        if (linkReady) {
            // One MapCoverageList answer, handled with the pushes.
            if (has(Feature.FEATURE_MAPS)) link.send(PhoneMsg.newBuilder().setList(ListRequest.newBuilder().setKind(ListKind.LIST_MAPS)))
            return
        }
        writeChar(mapChar, byteArrayOf(0x05))
    }

    /**
     * Ask the device which H3 tile ids are already on its SD, so the caller can
     * skip re-sending them (replied via 0xD0/0xD1/0xD2 notifies). Asks for each
     * file's version too; firmware that keeps none ignores that (DeviceTileList).
     */
    fun refreshDeviceTiles() {
        if (linkReady) {
            if (has(Feature.FEATURE_MAP_TILES)) {
                listTiles(ListKind.LIST_MAP_TILES) { m ->
                    if (m != null) applyTileList(m.keys.toList(), m.filterValues { it.isNotEmpty() }, has(Feature.FEATURE_MAP_TILE_VERSIONS))
                }
            }
            if (has(Feature.FEATURE_MAP_POI)) {
                listTiles(ListKind.LIST_MAP_POIS) { m ->
                    if (m != null) applyPoiList(m.keys.toList(), m.filterValues { it.isNotEmpty() }, has(Feature.FEATURE_MAP_TILE_VERSIONS))
                }
            }
            return
        }
        writeChar(mapChar, DeviceTileList.request(0x07))
        writeChar(mapChar, DeviceTileList.request(0x08))   // .poi files (new firmware only)
    }

    // Streaming upload: the app produces tiles batch-by-batch while download +
    // vectorization runs, and sends them in parallel. Call startTileStream()
    // once, enqueueTiles() per batch as they're built, finishTileStream() when
    // the last batch has been produced.
    /** [resend]: a Redownload — tiles and POIs go out even though the device
     *  already has them (POIs still only to firmware that draws them). */
    fun startTileStream(resend: Boolean = false) {
        if (if (linkReady) !has(Feature.FEATURE_MAP_TILES) else mapChar == null) {
            tileMessage = "Not connected"
            return
        }
        resendAll = resend
        tileJobStarted = System.nanoTime()
        tileJobBytes = 0
        tileQueue = ArrayDeque()
        tilesTotal = 0
        tilesDone = 0
        tileJobFailed = false
        tileBusyStreak = 0
        tilesMoreComing = true
        tilesUploading = true
        tileMessage = "Sending tiles…"
        keepAwake(true)
        TransferCenter.begin(
            TILES_TRANSFER, TransferCenter.Kind.MAP_TILES, "Map tiles", detail = "Building tiles…",
            unit = TransferCenter.Unit.ITEMS, indeterminate = true,
        )
    }

    /** Mirror the tile job into TransferCenter. */
    private fun reportTiles() {
        val idle = currentTileId == null && tileQueue.isEmpty() && tilesMoreComing
        TransferCenter.update(
            TILES_TRANSFER,
            completed = tilesDone.toLong(),
            total = tilesTotal.toLong(),
            detail = if (idle) "Building tiles…"
                     else "Sending tile ${min(tilesDone + 1, tilesTotal)} of $tilesTotal",
            indeterminate = tilesTotal == 0,
        )
    }

    /**
     * Add freshly-built tiles to the send queue; starts pumping if idle. Skips
     * tiles already on the device or already queued. [versions]: each tile's
     * record (PrebuiltTiles.cdnRecord); a tile without one is phone-built.
     */
    fun enqueueTiles(newOnes: List<Pair<String, ByteArray>>, versions: Map<String, String> = emptyMap()) =
        enqueue(newOnes.filter { resendAll || !tileIsCurrent(it.first) }, poi = false, versions)

    /**
     * Queue tiles' `.poi` files (sent through the same tile transfer — the
     * firmware tells them apart by their magic). Skipped for firmware without
     * POI support; which POIs need sending (missing, changed hash, old) is the
     * caller's choice (MapsSheet, from poiNeedsSend and the CDN index).
     */
    fun enqueuePois(newOnes: List<Pair<String, ByteArray>>, versions: Map<String, String> = emptyMap()) =
        enqueue(newOnes.filter { deviceSupportsPois }, poi = true, versions)

    private fun enqueue(newOnes: List<Pair<String, ByteArray>>, poi: Boolean, versions: Map<String, String>) {
        if (!tilesUploading) return
        val queued = tileQueue.filter { it.poi == poi }.map { it.id }.toSet()
        val fresh = newOnes.filter {
            it.first !in queued && !(it.first == currentTileId && currentIsPoi == poi)
        }
        if (fresh.isEmpty()) return
        tileQueue.addAll(fresh.map { TileJob(it.first, it.second, poi, versions[it.first]) })
        tilesTotal += fresh.size
        if (currentTileId == null) sendNextTile()   // pump if idle
        reportTiles()
    }

    /** No more batches coming; let the queue drain and finish. */
    fun finishTileStream() {
        tilesMoreComing = false
        if (currentTileId == null) sendNextTile()   // trigger drain-finish if idle
    }

    fun cancelTileUpload() {
        tileQueue.clear()
        tilesMoreComing = false
        if (linkReady) {
            tileUpload?.let { tileUpload = null; it.cancel() }
            finishTileJob("Canceled")
            return
        }
        queue.clear()
        if (currentTileId != null) writeChar(mapChar, byteArrayOf(0x04))
        finishTileJob("Canceled")
    }

    private fun finishTileJob(message: String?) {
        if (tilesUploading) {
            val secs = (System.nanoTime() - tileJobStarted) / 1e9
            android.util.Log.i(
                "Maps",
                "tile job: %d files, %d KB, %.1f s from first build to last ack (%.1f KB/s overall)".format(
                    java.util.Locale.US, tilesDone, tileJobBytes / 1024, secs,
                    tileJobBytes / 1024.0 / maxOf(secs, 0.1),
                ),
            )
            val ok = message == "Tiles installed"
            TransferCenter.finish(
                TILES_TRANSFER, success = ok,
                message = if (ok) "$tilesDone tile${if (tilesDone == 1) "" else "s"} on the device"
                          else message ?: "Stopped",
            )
        }
        tilesUploading = false
        tilesMoreComing = false
        mapUploading = false
        currentTileId = null
        keepAwake(false)
        if (message != null) tileMessage = message
    }

    private fun sendNextTile() {
        if (!tilesUploading || (!linkReady && mapChar == null)) return
        val tile = tileQueue.removeFirstOrNull() ?: run {   // queue drained
            if (tilesMoreComing) return                     // more still building — idle, wait
            finishTileJob(if (tileJobFailed) "Some tiles failed" else "Tiles installed")
            refreshDeviceTiles()
            return
        }
        currentTileId = tile.id
        currentIsPoi = tile.poi
        // Fixed now, so the device and this phone record the same thing.
        currentVersion = tile.version ?: PrebuiltTiles.phoneRecord()
        mapData = tile.data
        mapSentBytes = 0
        mapEndSent = false
        mapUploading = true            // reuse the CHR_MAP chunk pump
        tileMessage = "Sending tile ${tilesDone + 1}/$tilesTotal…"
        reportTiles()

        // A .poi goes under "<id>.poi"; saveTile strips the extension and stores
        // it by its magic either way, the name just reads well in logs.
        // Firmware that keeps versions gets the record after a NUL.
        if (linkReady) { sendTileLink(tile); return }
        val name = if (tile.poi) "${tile.id}.poi" else tile.id
        val field = DeviceTileList.beginName(name, currentVersion.takeIf { deviceKeepsVersions })
        val cmd = Packet(5 + field.size)
        cmd.u8(0x06)                   // begin-tile
        cmd.u32(tile.data.size)
        cmd.raw(field)
        writeChar(mapChar, cmd.bytes())
    }

    /** One tile or .poi over the link; TransferDone means saved (or skipped on error). */
    private fun sendTileLink(tile: TileJob) {
        val begin = UploadBegin.newBuilder()
            .setTarget(if (tile.poi) Target.TARGET_MAP_POI else Target.TARGET_MAP_TILE)
            .setName(tile.id)
        if (has(Feature.FEATURE_MAP_TILE_VERSIONS)) currentVersion?.let { begin.setTileVersion(LinkText.cut(it, 31)) }
        var handle: LinkClient.Handle? = null
        handle = link.upload(begin, tile.data, object : LinkClient.UploadListener {
            override fun onProgress(sent: Long, acked: Long, total: Long) {
                if (tileUpload === handle) mapProgress = sent.toDouble() / max(total, 1)
            }

            override fun onDone(code: ResultCode, detail: String) {
                if (tileUpload !== handle) return
                tileUpload = null
                when {
                    code == ResultCode.RESULT_OK -> { tileBusyStreak = 0; tileSaved() }
                    // Still busy after LinkClient's own retries (another upload
                    // the device is saving): the same tile goes again later,
                    // rather than every queued tile failing in turn behind it.
                    code == ResultCode.RESULT_BUSY && tileBusyStreak < TILE_BUSY_RETRIES -> {
                        tileBusyStreak += 1
                        val id = tile.id
                        main.postDelayed({
                            if (tilesUploading && linkReady && currentTileId == id && tileUpload == null) sendTileLink(tile)
                        }, TILE_BUSY_RETRY_MS)
                    }
                    code == ResultCode.RESULT_BUSY -> {
                        tileJobFailed = true
                        tileQueue.clear()
                        tilesMoreComing = false
                        finishTileJob("The device is busy · try again")
                    }
                    else -> { tileBusyStreak = 0; tileFailed() }
                }
            }
        })
        tileUpload = handle
    }

    private fun pumpMapChunks() {
        if (!mapUploading || mapChar == null || mapEndSent) return
        val size = chunkSize
        val total = mapData.size
        var offset = 0
        while (offset < total) {
            val end = min(offset + size, total)
            val pkt = byteArrayOf(0x02) + mapData.copyOfRange(offset, end)
            val payload = end - offset
            writeChar(mapChar, pkt, withResponse = false) {
                mapSentBytes += payload
                mapProgress = mapSentBytes.toDouble() / max(total, 1)
                if (currentTileId == null) TransferCenter.update(MAP_TRANSFER, completed = mapSentBytes.toLong())
            }
            offset = end
        }
        mapEndSent = true
        writeChar(mapChar, byteArrayOf(0x03)) {                   // end -> save
            if (currentTileId == null) mapMessage = "Saving to device…"
        }
    }

    private fun handleMapNotify(d: ByteArray) {
        when (d.firstOrNull()?.toInt()?.and(0xFF) ?: return) {
            0xB0 -> pumpMapChunks()                               // device ready (map or tile)

            0xB1 -> {                                             // saved + active
                if (currentTileId != null) tileSaved() else mapInstalled()
            }

            0xBF -> {
                val code = if (d.size > 1) d[1].toInt() and 0xFF else -1
                if (currentTileId != null) tileFailed() else mapFailed("$code")
            }

            0xD0 -> {                                             // tile-list begin
                tileIdsBuilding = mutableListOf()
                tileRecordsBuilding = HashMap()
                tileListVersioned = DeviceTileList.beginHasVersions(d)
            }

            0xD1 -> {                                             // comma-separated ids
                if (d.size <= 1) return                           // ("<id>=<record>" if versioned)
                DeviceTileList.parseEntries(String(d, 1, d.size - 1, Charsets.UTF_8), tileIdsBuilding, tileRecordsBuilding)
            }

            0xD2 -> applyTileList(tileIdsBuilding, tileRecordsBuilding, tileListVersioned)  // tile-list end

            0xD3 -> {                                             // poi-list begin
                poiIdsBuilding = mutableListOf()
                poiRecordsBuilding = HashMap()
                poiListVersioned = DeviceTileList.beginHasVersions(d)
            }

            0xD4 -> {                                             // comma-separated ids
                if (d.size <= 1) return
                DeviceTileList.parseEntries(String(d, 1, d.size - 1, Charsets.UTF_8), poiIdsBuilding, poiRecordsBuilding)
            }

            0xD5 -> applyPoiList(poiIdsBuilding, poiRecordsBuilding, poiListVersioned)  // poi-list end

            0xE0 -> {                                             // map-layer mask
                if (d.size >= 3) handleMapLayersNotify((d[1].toInt() and 0xFF) or ((d[2].toInt() and 0xFF) shl 8))
            }

            0xC0 -> deviceMapsBuilding = mutableListOf()           // map-list begin

            0xC1 -> {                                             // entry: 4x f64 + flag
                if (d.size < 34) return
                fun f64(i: Int): Double {
                    var bits = 0L
                    for (k in 0 until 8) {
                        bits = bits or ((d[1 + i * 8 + k].toLong() and 0xFF) shl (8 * k))
                    }
                    return Double.fromBits(bits)
                }
                deviceMapsBuilding.add(
                    DeviceMap(f64(0), f64(1), f64(2), f64(3), d[33].toInt() != 0),
                )
            }

            0xC2 -> deviceMaps = deviceMapsBuilding.toList()       // map-list end
            // 0xB4 progress is device-side; nothing to do here.
        }
    }

    /** The current tile is saved on the device (B1, or TransferDone over the link). */
    private fun tileSaved() {
        val id = currentTileId ?: return
        tileJobBytes += mapData.size
        val version = currentVersion ?: PrebuiltTiles.phoneRecord()
        // Kept by the device too: mirror it, as its next list would.
        if (deviceKeepsVersions) {
            if (currentIsPoi) devicePoiRecords = devicePoiRecords + (id to version)
            else deviceTileRecords = deviceTileRecords + (id to version)
        }
        if (currentIsPoi) {
            tileVersions.setPoi(deviceKey, id, version)
            devicePoiIds = devicePoiIds + id
            poiSentAt = poiSentAt + (id to System.currentTimeMillis())
            Prefs.poiSentAt = poiSentAt
        } else {
            tileVersions.setTile(deviceKey, id, version)
            deviceTileIds = deviceTileIds + id
            flaggedTileIds = flaggedTileIds + id
            Prefs.flaggedTileIds = flaggedTileIds
            tileSentAt = tileSentAt + (id to System.currentTimeMillis())
            Prefs.tileSentAt = tileSentAt
        }
        saveVersionsSoon()
        tilesDone += 1
        currentTileId = null
        sendNextTile()
        reportTiles()
    }

    /** The current tile failed (BF, or a refused / failed link upload): skip it, keep going. */
    private fun tileFailed() {
        if (currentTileId == null) return
        tileJobFailed = true
        currentTileId = null
        sendNextTile()
    }

    /** The device's tile list (legacy D0-D2, or TileList pages over the link). */
    private fun applyTileList(ids: List<String>, records: Map<String, String>, versioned: Boolean) {
        deviceKeepsVersions = versioned
        deviceTileRecords = records
        deviceTileIds = ids.toSet()
        Prefs.deviceTileIds = deviceTileIds
        tileVersions.pruneTiles(deviceKey, deviceTileIds)
        saveVersionsSoon()
    }

    /** The device's .poi list (legacy D3-D5, or TileList pages over the link). */
    private fun applyPoiList(ids: List<String>, records: Map<String, String>, versioned: Boolean) {
        devicePoiRecords = if (versioned) records else emptyMap()
        devicePoiIds = ids.toSet()
        tileVersions.prunePois(deviceKey, devicePoiIds)
        saveVersionsSoon()
        deviceSupportsPois = true
    }

    // MARK: GPS aiding + live phone position

    // A protected read or a DeviceHello admits a link. Only a subsequent
    // fresh ride report can request location on this connection.
    private val locationPath: Boolean
        get() = if (linkReady) has(Feature.FEATURE_PHONE_LOCATION) else routeChar != null

    fun setAppVisible(visible: Boolean) {
        if (appVisible == visible) return
        appVisible = visible
        if (visible) {
            rideServiceUnavailable = false
        } else {
            if (scanningSensors) stopSensorScan()
            locationPolicy.pocket(SystemClock.elapsedRealtime())
        }
        reconcileLocation()
    }

    fun enableBackgroundRideGps(enabled: Boolean) {
        Prefs.backgroundRideGps = enabled
        backgroundRideGps = enabled
        rideServiceUnavailable = false
        if (enabled && appVisible) TransferCenter.requestNotificationPermission?.invoke()
        reconcileLocation()
    }

    private fun reportRideLocation() {
        if (state != ConnState.CONNECTED || !admittedSinceConnect) return
        if (!sawStatusSinceConnect) rememberPairedDevice()
        sawStatusSinceConnect = true
        locationPolicy.report(SystemClock.elapsedRealtime(), status.recording, status.gpsFix, status.autoPaused)
        reconcileLocation()
    }

    internal fun rideServiceStarted(service: RideLocationService) {
        rideService = service
        reconcileLocation()
    }

    internal fun rideServiceStopped(service: RideLocationService) {
        if (service !== rideService) return
        rideService = null
        rideServiceFailed()
    }

    internal fun rideServiceFailed() {
        rideServiceRequested = false
        rideServiceUnavailable = true
        reconcileLocation()
    }

    private fun updateRideService(needed: Boolean) {
        if (!needed) {
            if (rideServiceRequested) {
                rideServiceRequested = false
                // A pending start checks the flag and stops itself on delivery.
                rideService?.stopSelf()
                rideService = null
            }
            return
        }
        if (!appVisible || rideServiceRequested || rideServiceUnavailable) return
        // Starting a location service from a background BLE callback can
        // throw on Android 12+, even with a while-in-use location grant.
        rideServiceRequested = true
        try {
            ContextCompat.startForegroundService(app, Intent(app, RideLocationService::class.java))
        } catch (e: RuntimeException) {
            android.util.Log.w("RideGPS", "Cannot prepare location service", e)
            rideServiceRequested = false
            rideServiceUnavailable = true
        }
    }

    private fun reconcileLocation() {
        val now = SystemClock.elapsedRealtime()
        val allowed = locationAuthorized && admittedSinceConnect && state == ConnState.CONNECTED &&
            locationPath && locationPolicy.fresh(now)
        val background = allowed && backgroundRideGps
        updateRideService(background && locationPolicy.keepService(now, appVisible))
        val next = if (allowed) locationPolicy.mode(now, appVisible, background && rideService != null)
                   else RideLocationPolicy.Mode.OFF
        val prompt = background && !appVisible && !rideServiceRequested &&
            locationPolicy.mode(now, false, true) == RideLocationPolicy.Mode.RIDE
        if (prompt != promptShown) {
            promptShown = prompt
            RideLocationService.prompt(app, prompt)
        }
        if (next != locationMode) {
            locationMode = next
            lastGpsProviderFixMs = 0L
            lastAidingSent = null
            runCatching { locationManager?.removeUpdates(locationListener) }
            if (next != RideLocationPolicy.Mode.OFF) beginLocationUpdates(next)
        }
        rideService?.showSharing(next == RideLocationPolicy.Mode.RIDE)

        // Ride frames arrive every second. Keep one deadline, advancing it
        // only when it fires or when a new, earlier deadline appears.
        val delayMs = if (allowed) locationPolicy.nextCheck(now) else null
        if (delayMs == null || now + delayMs < locationDeadline) {
            locationWatchdog?.cancel()
            locationDeadline = Long.MAX_VALUE
            if (delayMs != null) {
                locationDeadline = now + delayMs
                locationWatchdog = scope.launch {
                    delay(delayMs)
                    locationDeadline = Long.MAX_VALUE
                    reconcileLocation()
                }
            }
        }
    }

    private fun stopLocationStream() {
        locationPolicy = RideLocationPolicy()
        reconcileLocation()
    }

    private var lastGpsProviderFixMs = 0L

    private val locationListener = object : LocationListener {
        override fun onLocationChanged(location: Location) {
            // Delivered on main. A queued fix can outlive the service or link.
            reconcileLocation()
            if (locationMode == RideLocationPolicy.Mode.OFF || !location.hasAccuracy() ||
                !RideLocationPolicy.usable(SystemClock.elapsedRealtimeNanos() - location.elapsedRealtimeNanos,
                    location.accuracy)) return
            val now = SystemClock.elapsedRealtime()
            if (location.provider == LocationManager.GPS_PROVIDER) {
                lastGpsProviderFixMs = now
            } else if (lastGpsProviderFixMs != 0L && now - lastGpsProviderFixMs < 10_000L) {
                return
            }
            lastLocation = location
            transmitAiding(location)
        }

        @Deprecated("Required by the pre-30 interface")
        override fun onStatusChanged(provider: String?, statusCode: Int, extras: Bundle?) = Unit
        override fun onProviderEnabled(provider: String) = Unit
        override fun onProviderDisabled(provider: String) = Unit
    }

    private fun beginLocationUpdates(mode: RideLocationPolicy.Mode) {
        val lm = locationManager ?: return
        val interval = if (mode == RideLocationPolicy.Mode.RIDE) 1000L else 3000L
        for (provider in listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER)) {
            // Register even when temporarily disabled so updates can resume
            // when the rider switches location back on.
            runCatching {
                lm.requestLocationUpdates(provider, interval, 0f, locationListener, Looper.getMainLooper())
            }
        }
    }

    private fun transmitAiding(loc: Location) {
        if (!locationPath) return
        // Throttle so we don't flood the link with position updates.
        val minGap = if (status.recording) 1000L else 3000L
        val last = lastAidingSent
        val now = System.currentTimeMillis()
        if (last != null && now - last < minGap) return

        if (linkReady) {
            val b = PhoneLocation.newBuilder()
                .setLatE7((loc.latitude * 1e7).roundToLong().toInt())
                .setLonE7((loc.longitude * 1e7).roundToLong().toInt())
                .setUtc((now / 1000).toInt())
                .setAltM(loc.altitude.roundToInt().coerceIn(-2000, 9000))
            // Absent = unknown, where the legacy packet needed sentinels.
            if (loc.hasAccuracy() && loc.accuracy > 0) b.setAccuracyM(loc.accuracy.roundToInt().coerceIn(1, 9999))
            if (loc.hasSpeed() && loc.speed >= 0f) b.setSpeedCms((loc.speed * 100f).roundToInt())
            if (loc.hasBearing()) {
                b.setCourseCdeg(((loc.bearing % 360f + 360f) % 360f * 100f).roundToInt().coerceIn(0, 35999))
            }
            if (link.send(PhoneMsg.newBuilder().setLocation(b), numbered = false)) lastAidingSent = now
            return
        }
        val p = Packet(21)
        p.u8(0x08)
        p.i32((loc.latitude * 1e7).roundToLong().toInt())
        p.i32((loc.longitude * 1e7).roundToLong().toInt())
        p.i32((now / 1000).toInt())                      // current UTC
        // Extended fields (the device parses them when present): altitude + accuracy.
        p.i16(loc.altitude.roundToInt().coerceIn(-2000, 9000))
        val acc = if (loc.hasAccuracy() && loc.accuracy > 0) loc.accuracy.toDouble() else 200.0
        p.i16(acc.roundToInt().coerceIn(1, 9999))
        // Speed (cm/s) and bearing (0.01 deg): the device shows them while this
        // is its position source. 0xFFFF = none (no speed/bearing on the fix,
        // e.g. stationary or a network fix); the device then derives or holds.
        // Firmware before this ignores the trailing bytes.
        p.i16(if (loc.hasSpeed() && loc.speed >= 0f)
            (loc.speed * 100f).roundToInt().coerceIn(0, 0xFFFE) else 0xFFFF)
        p.i16(if (loc.hasBearing())
            ((loc.bearing % 360f + 360f) % 360f * 100f).roundToInt().coerceIn(0, 35999) else 0xFFFF)
        writeChar(routeChar, p.bytes())
        lastAidingSent = now
    }

    // MARK: - phone link: session and pushes

    private fun linkHello(): Hello = Hello.newBuilder()
        .setProto(ProtoVersion.PROTO_VERSION_CURRENT_VALUE)
        .setPlatform(Platform.PLATFORM_ANDROID)
        .setAppVersion(LinkText.cut("${BuildConfig.VERSION_NAME} (${BuildConfig.VERSION_CODE})", 31))
        // The device's media buttons drive this phone's players (MediaRemote):
        // Android has no AMS for the device to relay them over.
        .addFeatures(Feature.FEATURE_MEDIA_COMMAND_HANDLER)
        .addFeatures(Feature.FEATURE_SENSOR_BATTERIES)
        .setUnixMs(System.currentTimeMillis())   // the device's clock until GPS has a fix
        .build()

    private fun onLinkReady(h: DeviceHello) {
        // Also after a legacy fallback (a late DeviceHello): the legacy
        // characteristics stay bound but every feature checks linkReady first,
        // and dispatch ignores them outside LEGACY mode.
        linkMode = LinkMode.LINK
        linkFeatures = h.featuresList.toSet()
        deviceHello = h
        linkReady = true
        markAdmitted()
        onFirmwareVersion(h.firmware)
        // Everything the legacy protocol inferred from silence or packet
        // lengths, the device now just says.
        deviceSupportsPois = has(Feature.FEATURE_MAP_POI)
        deviceKeepsVersions = has(Feature.FEATURE_MAP_TILE_VERSIONS)
        // Remembered from an older firmware on this device; this one says.
        if (!has(Feature.FEATURE_MAP_LAYERS)) mapLayersSupported = false
        if (has(Feature.FEATURE_DASH)) noteDashMaxPages(h.dashMaxPages)
        // The device pushes settings, dashboard, map layers, workout status and
        // live frames by itself after Hello; these it only answers.
        if (has(Feature.FEATURE_SENSORS)) refreshSensors()
        if (has(Feature.FEATURE_MESH)) refreshMesh()
        if (has(Feature.FEATURE_WORKOUTS)) refreshWorkouts()
        // The cached tile list is one global key, not per device or card:
        // confirm it on every connect, as the legacy path does.
        if (has(Feature.FEATURE_MAP_TILES) || has(Feature.FEATURE_MAP_POI)) refreshDeviceTiles()
        segmentsSupported = has(Feature.FEATURE_SEGMENTS)
        if (has(Feature.FEATURE_SEGMENTS)) {
            deviceSegmentVersion = maxOf(1, h.segmentsVersion)
            querySegments()   // the count, for Settings > Accounts
        }
        if (liveExtraTopics.isNotEmpty()) sendLiveSubscribe()
        updateMediaRemote()
    }

    private fun onLinkFallback(reason: String) {
        android.util.Log.i(LINK_TAG, "legacy fallback for this connection: $reason")
        val service = gatt?.getService(BikeUuid.service) ?: return
        bindLegacy(service)
    }

    /** Pushes, and answers no request callback claimed. */
    private fun onLinkMessage(m: DeviceMsg) {
        when (m.bodyCase) {
            DeviceMsg.BodyCase.SETTINGS -> onLinkSettings(m.settings)
            DeviceMsg.BodyCase.LIVE -> onLiveFrame(m.live)
            DeviceMsg.BodyCase.MAP_LAYERS -> handleMapLayersNotify(m.mapLayers.mask)
            DeviceMsg.BodyCase.DASH -> adoptDashText(m.dash.text)
            DeviceMsg.BodyCase.MEDIA_TRACK -> deviceMediaTrack = m.mediaTrack
            // A device button with no AMS behind it: this phone's player acts.
            DeviceMsg.BodyCase.MEDIA_COMMAND -> mediaRemote.handleCommand(m.mediaCommand.cmdValue)
            DeviceMsg.BodyCase.WORKOUT_STATUS -> workoutStatus = LinkCodec.workoutStatus(m.workoutStatus)
            DeviceMsg.BodyCase.SEGMENTS -> onSegmentsInfo(m.segments)
            DeviceMsg.BodyCase.SENSOR_LIST -> publishSensors(m.sensorList.sensorsList.mapNotNull(LinkCodec::sensor))
            DeviceMsg.BodyCase.MESH_STATE ->
                meshState = LinkCodec.meshState(m.meshState, has(Feature.FEATURE_MESH_RADIO_CONFIG))
            DeviceMsg.BodyCase.MESH_HISTORY -> {
                val now = System.currentTimeMillis()
                m.meshHistory.messagesList.mapTo(meshMessagesBuilding) { LinkCodec.meshMessage(it, now) }
                if (m.meshHistory.last) {
                    meshMessages = meshMessagesBuilding.toList()
                    meshMessagesBuilding.clear()
                }
            }
            DeviceMsg.BodyCase.MESH_NODES -> {
                val now = System.currentTimeMillis()
                m.meshNodes.nodesList.mapTo(meshNodesBuilding) { LinkCodec.meshNode(it, now) }
                if (m.meshNodes.last) {
                    meshNodes = meshNodesBuilding.sortedByDescending { it.lastHeardMs }
                    meshNodesBuilding.clear()
                }
            }
            DeviceMsg.BodyCase.MESH_STATS -> meshStats = LinkCodec.meshStats(m.meshStats)
            DeviceMsg.BodyCase.MESH_PRESETS -> meshPresets = m.meshPresets.presetsList.map(LinkCodec::meshPreset)
            DeviceMsg.BodyCase.MESH_CHANNELS ->
                meshChannels = m.meshChannels.channelsList.map(LinkCodec::meshChannel).sortedBy { it.index }
            DeviceMsg.BodyCase.MESH_REGIONS -> meshRegions = m.meshRegions.regionsList.map(LinkCodec::meshRegion)
            DeviceMsg.BodyCase.MESH_CHANGED -> refreshMesh()
            DeviceMsg.BodyCase.MESH_QUEUED -> meshSendRejected = false
            DeviceMsg.BodyCase.MAP_COVERAGE -> deviceMaps = m.mapCoverage.mapsList.map(LinkCodec::deviceMap)
            DeviceMsg.BodyCase.RESULT -> Unit   // a fire-and-forget command's answer (errors logged by the client)
            else -> android.util.Log.i(LINK_TAG, "unhandled push ${m.bodyCase}")
        }
    }

    // MARK: lists and deletes

    /**
     * A file list, all pages. [done] gets the entries, or null when the device
     * refused (RECORDING, NO_SD...) or didn't answer.
     */
    private fun listFiles(kind: ListKind, done: (List<com.raemond.opentrailpaper.link.proto.FileEntry>?) -> Unit) {
        val acc = ArrayList<com.raemond.opentrailpaper.link.proto.FileEntry>()
        link.request(
            PhoneMsg.newBuilder().setList(ListRequest.newBuilder().setKind(kind)),
            onFail = { _, _ -> done(null) },
        ) { m ->
            when {
                m.hasFileList() -> {
                    acc += m.fileList.filesList
                    if (m.fileList.last) done(acc)
                    m.fileList.last
                }
                m.hasResult() -> {
                    done(null)
                    true
                }
                else -> false
            }
        }
    }

    /** Tile / POI ids, all pages: id -> version record ("" when unknown). */
    private fun listTiles(kind: ListKind, done: (Map<String, String>?) -> Unit) {
        val acc = LinkedHashMap<String, String>()
        link.request(
            PhoneMsg.newBuilder().setList(ListRequest.newBuilder().setKind(kind)),
            // Deferred by the device until the SD card is free (recording).
            timeoutMs = LinkClient.SD_DEFERRED_TIMEOUT_MS,
            onFail = { _, _ -> done(null) },
        ) { m ->
            when {
                m.hasTileList() -> {
                    for (t in m.tileList.tilesList) acc[t.h3] = t.version
                    if (m.tileList.last) done(acc)
                    m.tileList.last
                }
                m.hasResult() -> { done(null); true }
                else -> false
            }
        }
    }

    private fun deleteFile(kind: ListKind, name: String, done: (Boolean, String) -> Unit = { _, _ -> }) {
        link.request(
            PhoneMsg.newBuilder().setDeleteFile(DeleteRequest.newBuilder().setKind(kind).setName(LinkText.cut(name, 63))),
            onFail = { _, d -> done(false, d) },
        ) { m ->
            done(m.hasResult() && m.result.code == ResultCode.RESULT_OK, if (m.hasResult()) m.result.detail else "")
            true
        }
    }

    // MARK: live state

    private var liveExtraTopics: Set<LiveTopic> = emptySet()

    /**
     * Topics on top of RIDE (always on: status, fix, ride summary). A screen
     * asks for what it draws while it is visible and drops it when it goes —
     * no keepalive, the subscription lasts until changed or disconnected.
     */
    fun setLiveTopics(extra: Set<LiveTopic>) {
        val want = extra - LiveTopic.LIVE_TOPIC_RIDE
        if (want == liveExtraTopics) return
        liveExtraTopics = want
        sendLiveSubscribe()
    }

    private fun sendLiveSubscribe() {
        if (!has(Feature.FEATURE_LIVE)) return
        val topics = listOf(LiveTopic.LIVE_TOPIC_RIDE) + liveExtraTopics.sortedBy { it.number }
        android.util.Log.i(LINK_TAG, "subscribe ${topics.joinToString { it.name.removePrefix("LIVE_TOPIC_") }}")
        link.send(PhoneMsg.newBuilder().setLiveSubscribe(LiveSubscribe.newBuilder().addAllTopics(topics)))
    }

    private fun onLiveFrame(f: LiveFrame) {
        liveFrameFlow.value = f
        if (f.hasRide()) {
            val sdBefore = status.sdCard
            status = LinkCodec.status(f.ride)
            noteSdCard(sdBefore)
            reportRideLocation()
        }
    }

    /** Start/pause, reset or lap on the device's stopwatch (no reply: the next frame shows it). */
    fun stopwatchCommand(op: StopwatchOp) {
        if (!has(Feature.FEATURE_STOPWATCH)) return
        link.send(PhoneMsg.newBuilder().setStopwatch(StopwatchCommand.newBuilder().setOp(op)), numbered = false)
    }

    /**
     * The rider moved to another page in the Ride tab's view of the device:
     * show the same page on the panel. [slot] indexes the layout the device has
     * applied, so nothing goes while a layout edit is still on its way. The
     * device follows only from a page or the map, never over a menu; the next
     * frame's view is the answer.
     */
    fun showDevicePage(slot: Int) {
        if (!has(Feature.FEATURE_SHOW_PAGE) || pendingDashConfig != null) return
        val c = dashConfig ?: return
        if (slot !in c.pages.indices) return
        link.send(PhoneMsg.newBuilder().setShowPage(ShowPage.newBuilder().setPage(slot)), numbered = false)
    }

    companion object {
        private const val LINK_TAG = "link"

        /** A tile still BUSY after LinkClient's retries goes again after this, up to this many times in a row. */
        private const val TILE_BUSY_RETRY_MS = 5_000L
        private const val TILE_BUSY_RETRIES = 6
        /** A layout write unanswered this long is shown as waiting for the device. */
        private const val DASH_WAITING_NOTICE_MS = 4_000L

        // TransferCenter ids for the one-at-a-time transfers.
        private const val OTA_TRANSFER = "ble.ota"
        private const val MAP_TRANSFER = "ble.map"

        /** A map tile this phone sent longer ago than this is offered as an
         *  update (the phone's own tile cache expires at the same age). */
        const val TILE_REFRESH_AGE_MS = 90L * 24 * 60 * 60 * 1000
        private const val TILES_TRANSFER = "ble.tiles"
        private const val ROUTE_TRANSFER = "ble.route"

        private const val INSTALL_WATCHDOG_MSG =
            "Device didn't come back after installing. Check it's powered on and nearby, " +
                "or use the SD-card method."

        private fun le16(d: ByteArray, i: Int): Int =
            (d[i].toInt() and 0xFF) or ((d[i + 1].toInt() and 0xFF) shl 8)

        private fun le32(d: ByteArray, i: Int): Int =
            (d[i].toInt() and 0xFF) or ((d[i + 1].toInt() and 0xFF) shl 8) or
                ((d[i + 2].toInt() and 0xFF) shl 16) or ((d[i + 3].toInt() and 0xFF) shl 24)

        /** The device's own cap on one mesh message, in UTF-8 bytes. */
        private const val MESH_MAX_TEXT = 200

        /** `mesh::MAX_CHANNELS` — slot 0 is the primary, 1..7 are private. */
        private const val MESH_MAX_CHANNELS = 8

        /**
         * A length-prefixed UTF-8 string, the shape every name in the mesh
         * protocol uses so the app never has to guess where a field ends.
         *
         * Returns the text AND the index just past it. Advancing by the DECODED
         * string's byte length instead would desync the rest of the packet the
         * moment a name is not valid UTF-8 — decoding substitutes U+FFFD, whose
         * own encoding is three bytes, so a single stray byte in a node name
         * would shift every field after it. Node names arrive over the air from
         * other people's radios, so that is reachable, not theoretical.
         *
         * Out-of-range or truncated reads give "" rather than throwing: this runs
         * on notifications from a device that may be older than this build.
         */
        private fun lenStringAt(d: ByteArray, at: Int): Pair<String, Int> {
            if (at < 0 || at >= d.size) return "" to d.size
            val n = d[at].toInt() and 0xFF
            if (at + 1 + n > d.size) return "" to d.size
            return String(d, at + 1, n, Charsets.UTF_8) to (at + 1 + n)
        }
    }
}

/** Little-endian packet builder — the wire order every device payload uses. */
private class Packet(capacity: Int = 32) {
    private val out = java.io.ByteArrayOutputStream(capacity)

    fun u8(v: Int) { out.write(v and 0xFF) }

    fun i16(v: Int) {
        out.write(v and 0xFF)
        out.write((v shr 8) and 0xFF)
    }

    fun i32(v: Int) {
        for (s in 0 until 32 step 8) out.write((v shr s) and 0xFF)
    }

    fun u32(v: Int) = i32(v)

    fun raw(b: ByteArray) = out.write(b, 0, b.size)

    fun bytes(): ByteArray = out.toByteArray()
}
