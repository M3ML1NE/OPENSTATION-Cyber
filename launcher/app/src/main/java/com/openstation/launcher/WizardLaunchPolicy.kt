package com.openstation.launcher

/**
 * Decides when the launcher should bring up the setup wizard automatically.
 * Kept pure so the reflash/OTA rules can be unit-tested without Android classes.
 */
internal object WizardLaunchPolicy {
    const val KEY_SEEN_UPDATE_TIME = "launcher_seen_update_time"

    /** A newer wizard layout opens once for users who already dismissed an older one. */
    fun shouldOpenWizard(
        dismissedWizardVersion: Int,
        currentWizardVersion: Int,
        postOtaPending: Boolean,
    ): Boolean = !postOtaPending && dismissedWizardVersion < currentWizardVersion

    /**
     * Flashing OpenStation again reinstalls the launcher APK, which changes the package
     * update timestamp even when the version code is unchanged. OTA updates set
     * postOtaPending and keep their own confirmation screen.
     */
    fun shouldForceSetupAfterInstall(
        seenUpdateTime: Long,
        currentUpdateTime: Long,
        postOtaPending: Boolean,
    ): Boolean = !postOtaPending && currentUpdateTime > 0L && seenUpdateTime != currentUpdateTime
}
