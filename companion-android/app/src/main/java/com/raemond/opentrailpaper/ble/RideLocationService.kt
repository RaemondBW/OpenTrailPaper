package com.raemond.opentrailpaper.ble

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.util.Log
import com.raemond.opentrailpaper.R
import com.raemond.opentrailpaper.ui.MainActivity

/** Prepared by a visible activity. Only BleManager registers location listeners. */
class RideLocationService : Service() {
    interface Host { val ble: BleManager }
    private val ble get() = (application as Host).ble
    private var sharing = false

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (!ble.rideServiceRequested) {
            stopSelf(startId)
            return START_NOT_STICKY
        }
        val notification = notification(this, R.string.ride_service_ready, true)
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                startForeground(ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION)
            } else {
                startForeground(ID, notification)
            }
        } catch (e: RuntimeException) {
            // Android may revoke the while-in-use grant during the handoff.
            Log.w("RideGPS", "Location service unavailable", e)
            ble.rideServiceFailed()
            stopSelf(startId)
            return START_NOT_STICKY
        }
        sharing = false
        ble.rideServiceStarted(this)
        return START_NOT_STICKY
    }

    fun showSharing(active: Boolean) {
        if (sharing == active) return
        sharing = active
        val label = if (active) R.string.ride_service_text else R.string.ride_service_ready
        val manager = getSystemService(NotificationManager::class.java)
        if (manager.areNotificationsEnabled()) manager.notify(ID, notification(this, label, true))
    }

    override fun onDestroy() {
        ble.rideServiceStopped(this)
        super.onDestroy()
    }

    companion object {
        private const val ID = 42
        private const val PROMPT = 43
        private const val CHANNEL = "ride-recording"

        /** When the link first appears with the screen locked, offer a user-initiated start. */
        fun prompt(context: Context, show: Boolean) {
            val manager = context.getSystemService(NotificationManager::class.java)
            if (!show) manager.cancel(PROMPT)
            else if (manager.areNotificationsEnabled()) {
                manager.notify(PROMPT, notification(context, R.string.ride_service_open, false))
            }
        }

        private fun notification(context: Context, label: Int, ongoing: Boolean): Notification {
            val manager = context.getSystemService(NotificationManager::class.java)
            if (manager.getNotificationChannel(CHANNEL) == null) {
                manager.createNotificationChannel(
                    NotificationChannel(CHANNEL, context.getString(R.string.ride_service_channel),
                        NotificationManager.IMPORTANCE_LOW),
                )
            }
            val open = PendingIntent.getActivity(
                context, 0, Intent(context, MainActivity::class.java),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
            )
            return Notification.Builder(context, CHANNEL)
                .setContentTitle(context.getString(R.string.ride_service_title))
                .setContentText(context.getString(label))
                .setSmallIcon(R.drawable.ic_launcher_monochrome)
                .setContentIntent(open)
                .setOnlyAlertOnce(true)
                .setOngoing(ongoing)
                .setAutoCancel(!ongoing)
                .build()
        }
    }
}
