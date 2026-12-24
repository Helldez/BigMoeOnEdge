package com.bigmoe.onedge.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AdaptiveCacheBudgetPolicyTest {
    private val mib = 1024L * 1024L

    @Test
    fun ampleHeadroomIncreasesTheExistingBudgetButHonorsCeiling() {
        val budget = AdaptiveCacheBudgetPolicy.targetBudgetMb(
            currentBudgetMb = 2000, totalBytes = 16L * 1024L * mib,
            availableBytes = 10L * 1024L * mib, lowMemoryThresholdBytes = 1L * 1024L * mib,
            configuredFreeFloorMb = 1536, lowMemory = false, forceMinimum = false, ceilingMb = 3000
        )
        assertEquals(3000, budget)
    }

    @Test
    fun pressureReducesBudgetByTheReserveDeficitWithoutConfusingMemoryFloorAndCacheFloor() {
        val budget = AdaptiveCacheBudgetPolicy.targetBudgetMb(
            currentBudgetMb = 2600, totalBytes = 8L * 1024L * mib,
            availableBytes = 1L * 1024L * mib, lowMemoryThresholdBytes = 512L * mib,
            configuredFreeFloorMb = 1536, lowMemory = false, forceMinimum = false, ceilingMb = 4096
        )
        assertEquals(1576, budget)
    }

    @Test
    fun emergencyPressureUsesEngineNonPathologicalMinimum() {
        val budget = AdaptiveCacheBudgetPolicy.targetBudgetMb(
            currentBudgetMb = 3000, totalBytes = 8L * 1024L * mib,
            availableBytes = 4L * 1024L * mib, lowMemoryThresholdBytes = 512L * mib,
            configuredFreeFloorMb = 1536, lowMemory = true, forceMinimum = false, ceilingMb = 4096
        )
        assertEquals(1500, budget)
    }

    @Test
    fun zeroCeilingMeansNoExplicitCap() {
        val budget = AdaptiveCacheBudgetPolicy.targetBudgetMb(
            currentBudgetMb = 2000, totalBytes = 16L * 1024L * mib,
            availableBytes = 10L * 1024L * mib, lowMemoryThresholdBytes = 512L * mib,
            configuredFreeFloorMb = 1536, lowMemory = false, forceMinimum = false, ceilingMb = Int.MAX_VALUE
        )
        assertTrue(budget!! > 3000)
    }

    @Test
    fun invalidSamplesAreIgnored() {
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(0, 0, 0, 0, 0, false, false, 3000))
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(1000, 1024, -1, 0, 0, false, false, 3000))
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(1000, 1024, 512, -1, 0, false, false, 3000))
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(1000, 1024, 512, 0, 0, false, false, 0))
    }

    @Test
    fun smallChangesAreFilteredButEmergencyShrinksAreAllowed() {
        assertFalse(AdaptiveCacheBudgetPolicy.shouldApply(2000, 1900, false))
        assertTrue(AdaptiveCacheBudgetPolicy.shouldApply(2000, 1800, false))
        assertTrue(AdaptiveCacheBudgetPolicy.shouldApply(2000, 1900, true))
        assertFalse(AdaptiveCacheBudgetPolicy.shouldApply(1900, 1900, true))
        assertFalse(AdaptiveCacheBudgetPolicy.shouldApply(1900, 2000, true))
    }
}
