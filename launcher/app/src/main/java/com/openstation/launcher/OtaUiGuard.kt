package com.openstation.launcher

enum class OtaProgressOutcome {
    PROGRESS,
    ERROR,
    SUCCESS_REBOOTING,
    ROLLED_BACK,
    WAIT
}

object OtaUiGuard {
    fun normalizeVersion(raw: String?): String {
        if (raw == null) return ""
        val trimmed = raw.trim()
        return if (trimmed.startsWith("v", ignoreCase = true)) {
            trimmed.substring(1).trim()
        } else {
            trimmed
        }
    }

    fun shouldLaunchUpdateComplete(
        postOtaPending: Boolean,
        postOtaVersion: String?,
        daemonFirmwareVersion: String?
    ): Boolean {
        if (!postOtaPending) return false
        val post = normalizeVersion(postOtaVersion)
        val fw = normalizeVersion(daemonFirmwareVersion)
        return post.isNotEmpty() && fw.isNotEmpty() && post == fw
    }

    fun isVersionMismatch(launcherVersion: String?, daemonVersion: String?): Boolean {
        val ln = normalizeVersion(launcherVersion)
        val dm = normalizeVersion(daemonVersion)
        return ln.isNotEmpty() && dm.isNotEmpty() && ln != dm
    }

    fun classifyProgressPoll(
        state: String?,
        seenUpdate: Boolean,
        seenRestarting: Boolean,
        installedVersion: String?,
        targetVersion: String?
    ): OtaProgressOutcome {
        val st = state?.trim().orEmpty()
        if (st in setOf("downloading", "verifying", "installing", "restarting")) {
            return OtaProgressOutcome.PROGRESS
        }
        if (st == "error") {
            return OtaProgressOutcome.ERROR
        }
        val inst = normalizeVersion(installedVersion)
        val target = normalizeVersion(targetVersion)
        val hasTargetMismatch = target.isNotEmpty() && inst.isNotEmpty() && inst != target

        if (seenUpdate && st == "up_to_date") {
            return if (hasTargetMismatch) OtaProgressOutcome.ROLLED_BACK else OtaProgressOutcome.SUCCESS_REBOOTING
        }
        if (seenUpdate && (st == "idle" || st == "available")) {
            return OtaProgressOutcome.ROLLED_BACK
        }
        if (seenRestarting && st == "checking" && hasTargetMismatch) {
            return OtaProgressOutcome.ROLLED_BACK
        }
        return OtaProgressOutcome.WAIT
    }
}
