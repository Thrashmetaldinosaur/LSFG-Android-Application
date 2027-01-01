package com.lsfg.android.ui

import android.app.StatusBarManager
import android.content.ComponentName
import android.content.Context
import android.graphics.drawable.Icon
import android.os.Build
import androidx.annotation.RequiresApi
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LifecycleEventEffect
import com.lsfg.android.R
import com.lsfg.android.prefs.CaptureSource
import com.lsfg.android.prefs.LsfgPreferences
import com.lsfg.android.session.LsfgTileService
import com.lsfg.android.ui.components.LsfgCard
import com.lsfg.android.ui.components.LsfgSecondaryButton
import com.lsfg.android.ui.theme.LsfgPrimary

/** Explains the quick settings button and, from Android 13 on, adds it with one tap. */
@Composable
fun QuickTileCard(captureSource: CaptureSource) {
    val ctx = LocalContext.current
    val prefs = remember { LsfgPreferences(ctx) }
    var added by remember { mutableStateOf(prefs.isTileAdded()) }
    LifecycleEventEffect(Lifecycle.Event.ON_RESUME) { added = prefs.isTileAdded() }

    LsfgCard {
        Column {
            Text(
                text = stringResource(R.string.tile_card_title).uppercase(),
                style = MaterialTheme.typography.labelSmall,
                color = LsfgPrimary,
            )
            Spacer(Modifier.height(4.dp))
            Text(
                text = stringResource(
                    if (captureSource == CaptureSource.ROOT) R.string.tile_card_body_root
                    else R.string.tile_card_body_target,
                ),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            if (added) {
                Spacer(Modifier.height(8.dp))
                Text(
                    text = stringResource(R.string.tile_card_added),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurface,
                )
            } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                Spacer(Modifier.height(12.dp))
                LsfgSecondaryButton(
                    text = stringResource(R.string.tile_card_add),
                    onClick = {
                        requestTile(ctx) {
                            prefs.setTileAdded(true)
                            added = true
                        }
                    },
                    leadingIcon = Icons.Filled.Add,
                    modifier = Modifier.fillMaxWidth(),
                )
            } else {
                Spacer(Modifier.height(8.dp))
                Text(
                    text = stringResource(R.string.tile_card_manual),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurface,
                )
            }
        }
    }
}

@RequiresApi(Build.VERSION_CODES.TIRAMISU)
private fun requestTile(ctx: Context, onAdded: () -> Unit) {
    ctx.getSystemService(StatusBarManager::class.java)?.requestAddTileService(
        ComponentName(ctx, LsfgTileService::class.java),
        ctx.getString(R.string.tile_label),
        Icon.createWithResource(ctx, R.drawable.ic_qs_tile),
        ctx.mainExecutor,
    ) { result ->
        if (result == StatusBarManager.TILE_ADD_REQUEST_RESULT_TILE_ADDED ||
            result == StatusBarManager.TILE_ADD_REQUEST_RESULT_TILE_ALREADY_ADDED
        ) {
            onAdded()
        }
    }
}
