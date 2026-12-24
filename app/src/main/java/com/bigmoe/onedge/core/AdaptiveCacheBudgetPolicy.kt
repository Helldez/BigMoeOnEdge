package com.bigmoe.onedge.core

import kotlin.math.abs

/** Computes a delta from the cache budget already in use, not from free RAM as an absolute cache size. */
object AdaptiveCacheBudgetPolicy {
    private const val BYTES_PER_MIB = 1024L * 1024L
    private const val EXTRA_RESERVE_MIB = 512L
    private const val MIN_CHANGE_MIB = 128
    private const val DEFAULT_MIN_CACHE_MB = 1500

    fun targetBudgetMb(
        currentBudgetMb: Int,
        totalBytes: Long,
        availableBytes: Long,
        lowMemoryThresholdBytes: Long,
        configuredFreeFloorMb: Int,
        lowMemory: Boolean,
        forceMinimum: Boolean,
        ceilingMb: Int,
        minimumCacheMb: Int = DEFAULT_MIN_CACHE_MB
    ): Int? {
        if (currentBudgetMb <= 0 || totalBytes <= 0L || availableBytes < 0L ||
            lowMemoryThresholdBytes < 0L || ceilingMb <= 0) return null
        if (configuredFreeFloorMb < 0 || minimumCacheMb <= 0) return null
        val minimumBudget = minOf(minimumCacheMb, ceilingMb)
        if (forceMinimum || lowMemory) return minimumBudget

        // cacheFloorMb is RAM to leave free; it is not the expert-cache's minimum size.
        val reserveMiB = maxOf(
            lowMemoryThresholdBytes.coerceAtLeast(0L) / BYTES_PER_MIB,
            totalBytes / 20L / BYTES_PER_MIB,
            configuredFreeFloorMb.toLong()
        ) + EXTRA_RESERVE_MIB
        val headroomMiB = availableBytes / BYTES_PER_MIB - reserveMiB
        val deltaMiB = if (headroomMiB < 0L) headroomMiB else headroomMiB / 2L
        val target = (currentBudgetMb.toLong() + deltaMiB)
            .coerceIn(minimumBudget.toLong(), ceilingMb.toLong())
        return target.toInt()
    }

    fun shouldApply(currentMb: Int, targetMb: Int, emergency: Boolean): Boolean {
        if (targetMb <= 0 || currentMb <= 0 || currentMb == targetMb) return false
        if (emergency) return targetMb < currentMb
        return abs(targetMb.toLong() - currentMb.toLong()) >= MIN_CHANGE_MIB
    }
}
