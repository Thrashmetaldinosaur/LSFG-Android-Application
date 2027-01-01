package com.lsfg.android.session

import com.topjohnwu.superuser.Shell

/** Root shell helpers. Call these off the main thread: su may show a prompt. */
object RootAccess {

    private const val TAG = "RootAccess"
    private val TOP_ACTIVITY = Regex("""topResumedActivity=\S+ u\d+ ([\w.]+)/""")

    /**
     * Asks for root. libsu remembers a refusal for the life of the process, so a
     * remembered non-root shell is dropped first and su is asked again.
     */
    fun request(): Boolean = runCatching {
        Shell.getCachedShell()?.takeIf { !it.isRoot }?.close()
        Shell.getShell().isRoot
    }.getOrElse {
        LsfgLog.w(TAG, "su request failed", it)
        false
    }

    /** Package of the app in front, or null if root is refused or nothing is found. */
    fun foregroundPackage(): String? {
        if (!request()) return null
        val out = Shell.cmd("dumpsys activity activities | grep topResumedActivity=").exec().out
        return parseTopPackage(out)
    }

    /** Closes the quick settings panel, if root is already there. Apps can't otherwise. */
    fun closeQuickSettings() {
        if (Shell.getCachedShell()?.isRoot == true) Shell.cmd("cmd statusbar collapse").submit()
    }

    internal fun parseTopPackage(lines: List<String>): String? =
        lines.firstNotNullOfOrNull { TOP_ACTIVITY.find(it)?.groupValues?.get(1) }
}
