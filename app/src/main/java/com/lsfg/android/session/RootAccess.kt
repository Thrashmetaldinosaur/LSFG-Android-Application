package com.lsfg.android.session

import com.topjohnwu.superuser.Shell

/** Root shell helpers. Call these off the main thread: su may show a prompt. */
object RootAccess {

    private const val TAG = "RootAccess"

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
}
