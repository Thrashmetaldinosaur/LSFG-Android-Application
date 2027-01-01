package com.lsfg.android.session

import android.annotation.SuppressLint
import android.app.PendingIntent
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.os.Build
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import com.lsfg.android.prefs.LsfgPreferences
import com.lsfg.android.ui.MainActivity
import com.lsfg.android.ui.ProjectionRequestActivity

/**
 * Quick Settings tile that turns LSFG on or off over the game that is already
 * running. It uses the target app selected on the home screen; without one it
 * opens the app so the user can pick it.
 */
class LsfgTileService : TileService() {

    override fun onStartListening() {
        super.onStartListening()
        val tile = qsTile ?: return
        tile.state = if (AutoOverlayController.sessionActive) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
        tile.updateTile()
    }

    override fun onClick() {
        super.onClick()
        if (AutoOverlayController.sessionActive) {
            LsfgForegroundService.stop(this)
            return
        }
        val target = LsfgPreferences(this).load().targetPackage
        openAndCollapse(
            if (target != null) {
                ProjectionRequestActivity.buildIntent(this, target)
            } else {
                Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            },
        )
    }

    @SuppressLint("StartActivityAndCollapseDeprecated")
    private fun openAndCollapse(intent: Intent) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            startActivityAndCollapse(
                PendingIntent.getActivity(
                    this, 0, intent,
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                ),
            )
        } else {
            @Suppress("DEPRECATION")
            startActivityAndCollapse(intent)
        }
    }

    companion object {
        /** Asks the system to re-read the tile state after a session starts or stops. */
        fun refresh(ctx: Context) {
            runCatching {
                requestListeningState(ctx, ComponentName(ctx, LsfgTileService::class.java))
            }
        }
    }
}
