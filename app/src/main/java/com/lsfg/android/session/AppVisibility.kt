package com.lsfg.android.session

import android.app.ActivityManager
import android.content.Context

/**
 * Whether an app is on a screen, for the root service: only the system and root are told about
 * other apps' tasks. True when it can't be told.
 */
@Suppress("DEPRECATION")
internal class AppVisibility(ctx: Context) {
    private val manager = ctx.getSystemService(ActivityManager::class.java)
    private val packages = ctx.packageManager

    /** Hidden field of TaskInfo, Android 12 and later. */
    private val visible = runCatching {
        Class.forName("android.app.TaskInfo").getField("isVisible")
    }.getOrNull()

    fun isVisible(uid: Int): Boolean = runCatching {
        val own = packages.getPackagesForUid(uid) ?: return true
        val tasks = manager.getRunningTasks(MAX_TASKS)
        if (tasks.isEmpty()) return true
        val shown = if (visible != null) tasks.filter { visible.getBoolean(it) } else tasks.take(1)
        // Nothing visible at all: the screen is off or locked. Leave everything as it is.
        shown.isEmpty() || shown.any { it.topActivity?.packageName in own }
    }.getOrDefault(true)

    private companion object {
        const val MAX_TASKS = 12
    }
}
