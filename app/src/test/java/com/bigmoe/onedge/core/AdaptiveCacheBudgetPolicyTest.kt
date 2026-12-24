package com.bigmoe.onedge.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AdaptiveCacheBudgetPolicyTest {
    private val mib = 1024L * 1024L

    @Test
    fun ampleHeadroomCanReachConfiguredCeiling() {
        val budget = AdaptiveCacheBudgetPolicy.targetBudgetMb(16L * 1024L * mib, 10L * 1024L * mib,
            1L * 1024L * mib, false, false, 1536, 3072)
        assertEquals(3072, budget)
    }

    @Test
    fun lowMemoryAndTrimPressureClampToFloor() {
        val low = AdaptiveCacheBudgetPolicy.targetBudgetMb(8L * 1024L * mib, 2L * 1024L * mib,
            512L * mib, true, false, 1536, 3072)
        val pressure = AdaptiveCacheBudgetPolicy.targetBudgetMb(8L * 1024L * mib, 4L * 1024L * mib,
            512L * mib, false, true, 1536, 3072)
        assertEquals(1536, low)
        assertEquals(1536, pressure)
    }

    @Test
    fun invalidSamplesAreIgnored() {
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(0, 0, 0, false, false, 1536, 3072))
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(1024, -1, 0, false, false, 1536, 3072))
        assertNull(AdaptiveCacheBudgetPolicy.targetBudgetMb(1024, 512, 0, false, false, 3072, 1536))
    }

    @Test
    fun smallChangesAreFilteredButEmergencyChangesAreAllowed() {
        assertFalse(AdaptiveCacheBudgetPolicy.shouldApply(2000, 1900, false))
        assertTrue(AdaptiveCacheBudgetPolicy.shouldApply(2000, 1800, false))
        assertTrue(AdaptiveCacheBudgetPolicy.shouldApply(2000, 1900, true))
        assertFalse(AdaptiveCacheBudgetPolicy.shouldApply(1900, 1900, true))
        assertTrue(AdaptiveCacheBudgetPolicy.shouldApply(null, 1536, false))
    }
}
