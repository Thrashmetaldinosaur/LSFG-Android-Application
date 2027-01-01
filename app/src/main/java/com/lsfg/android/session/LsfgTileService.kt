package com.lsfg.android.session

import android.annotation.SuppressLint
import android.app.PendingIntent
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import android.widget.Toast
import com.lsfg.android.R
import com.lsfg.android.prefs.CaptureSource
import com.lsfg.android.prefs.LsfgPreferences
import com.lsfg.android.ui.MainActivity
import com.lsfg.android.ui.ProjectionRequestActivity

/**
 * Quick Settings tile that turns LSFG on or off over the game that is already
 * running. With root capture it uses the app in front; otherwise the target app
 * selected on the home screen, and without one it opens the app to pick it.
 */
class LsfgTileService : TileService() {

    override fun onTileAdded() {
        super.onTileAdded()
        LsfgPreferences(this).setTileAdded(true)
    }

    override fun onTileRemoved() {
        super.onTileRemoved()
        LsfgPreferences(this).setTileAdded(false)
    }

    override fun onStartListening() {
        super.onStartListening()
        // Also covers a tile that was added with an older version of the app.
        LsfgPreferences(this).setTileAdded(true)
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
        val prefs = LsfgPreferences(this).load()
        if (prefs.captureSource != CaptureSource.ROOT) {
            startFor(prefs.targetPackage)
            return
        }
        // Root capture follows one app: use the one in front instead of the one
        // chosen in LSFG, so the tile works in any game.
        Thread({
            val front = RootAccess.foregroundPackage()
            Handler(Looper.getMainLooper()).post {
                when {
                    front == null -> startFor(prefs.targetPackage)
                    front == packageName || front == homePackage() ->
                        Toast.makeText(this, R.string.tile_open_game_first, Toast.LENGTH_LONG).show()
                    else -> startFor(front)
                }
            }
        }, "lsfg-tile").start()
    }

    private fun homePackage(): String? = packageManager.resolveActivity(
        Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME),
        PackageManager.MATCH_DEFAULT_ONLY,
    )?.activityInfo?.packageName

    private fun startFor(target: String?) {
        if (target != null &&
            LsfgForegroundService.startWithoutPrompt(this, target, LsfgPreferences(this).load())
        ) {
            RootAccess.closeQuickSettings()
            return
        }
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
