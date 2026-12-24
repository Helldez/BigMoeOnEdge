package com.bigmoe.onedge.core

import kotlin.math.abs

/** Pure, conservative sizing policy for the temporary expert-cache budget. */
object AdaptiveCacheBudgetPolicy {
    private const val BYTES_PER_MIB = 1024L * 1024L
    private const val EXTRA_RESERVE_MIB = 512L
    private const val MIN_CHANGE_MIB = 128

    fun targetBudgetMb(totalBytes: Long, availableBytes: Long, lowMemoryThresholdBytes: Long,
        lowMemory: Boolean, forceFloor: Boolean, floorMb: Int, ceilingMb: Int): Int? {
        if (totalBytes <= 0L || availableBytes < 0L || floorMb <= 0 || ceilingMb < floorMb) return null
        val threshold = lowMemoryThresholdBytes.coerceAtLeast(0L)
        if (forceFloor || lowMemory || availableBytes <= threshold) return floorMb
        val reserveBytes = maxOf(threshold, totalBytes / 20L) + EXTRA_RESERVE_MIB * BYTES_PER_MIB
        val spareBytes = (availableBytes - reserveBytes).coerceAtLeast(0L)
        val additionalMb = (spareBytes / BYTES_PER_MIB / 2L)
            .coerceAtMost((ceilingMb - floorMb).toLong()).toInt()
        return floorMb + additionalMb
    }

    fun shouldApply(currentMb: Int?, targetMb: Int, emergency: Boolean): Boolean {
        if (targetMb <= 0 || currentMb == targetMb) return false
        if (currentMb == null || emergency) return true
        return abs(currentMb - targetMb) >= MIN_CHANGE_MIB
    }
}
