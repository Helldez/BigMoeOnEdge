package com.bigmoe.onedge.core

import android.app.Activity
import android.app.ActivityManager
import android.app.Application
import android.content.ComponentCallbacks2
import android.content.res.Configuration
import android.os.Bundle
import android.os.SystemClock
import android.util.Log
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.collect
import kotlinx.coroutines.launch

/** Bridges Android memory-pressure callbacks to the engine's between-turn cache-budget API. */
class AdaptiveMemoryGovernor(context: Application, private val engineController: EngineController) :
    ComponentCallbacks2, Application.ActivityLifecycleCallbacks {
    private val app = context.applicationContext
    private val activityManager = app.getSystemService(Activity.ACTIVITY_SERVICE) as? ActivityManager
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val lock = Any()
    private var observedModelPath: String? = null
    private var lastRequestedBudgetMb: Int? = null
    private var lastRequestAtMs: Long = 0L

    fun start() {
        scope.launch {
            engineController.state.collect { state ->
                val path = (state as? EngineState.Ready)?.info?.path
                val changed = synchronized(lock) {
                    if (path != observedModelPath) {
                        observedModelPath = path
                        lastRequestedBudgetMb = null
                        lastRequestAtMs = 0L
                        true
                    } else false
                }
                if (changed && path != null) sampleMemory(forceFloor = false)
            }
        }
    }

    private fun sampleMemory(forceFloor: Boolean) = synchronized(lock) {
        val model = engineController.loadedModel() ?: return@synchronized
        val config = model.config
        if (config.cacheMode != CacheMode.AUTO || config.mmapBaseline) return@synchronized
        val manager = activityManager ?: return@synchronized
        val memory = ActivityManager.MemoryInfo()
        manager.getMemoryInfo(memory)
        val floor = config.cacheFloorMb
        val ceiling = if (config.cacheCeilMb > 0) config.cacheCeilMb else config.cacheMb
        val target = AdaptiveCacheBudgetPolicy.targetBudgetMb(
            totalBytes = memory.totalMem, availableBytes = memory.availMem,
            lowMemoryThresholdBytes = memory.threshold, lowMemory = memory.lowMemory,
            forceFloor = forceFloor, floorMb = floor, ceilingMb = ceiling
        ) ?: return@synchronized

        val emergency = forceFloor || memory.lowMemory
        if (!AdaptiveCacheBudgetPolicy.shouldApply(lastRequestedBudgetMb, target, emergency)) return@synchronized
        val now = SystemClock.elapsedRealtime()
        val previous = lastRequestedBudgetMb
        if (!emergency && previous != null && target > previous && now - lastRequestAtMs < RECOVERY_COOLDOWN_MS) return@synchronized

        if (engineController.requestAdaptiveCacheBudgetMb(target)) {
            lastRequestedBudgetMb = target
            lastRequestAtMs = now
            Log.i(TAG, "Queued adaptive expert-cache budget: " + target + " MiB (available=" +
                memory.availMem / MIB_BYTES + " MiB, lowMemory=" + memory.lowMemory + ", forceFloor=" + forceFloor + ")")
        }
    }

    override fun onTrimMemory(level: Int) {
        val forceFloor = level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW ||
            level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL ||
            level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND
        val isPressureSignal = level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_MODERATE ||
            level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW ||
            level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL ||
            level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND
        if (isPressureSignal) sampleMemory(forceFloor)
    }

    override fun onLowMemory() = sampleMemory(forceFloor = true)
    override fun onConfigurationChanged(newConfig: Configuration) = Unit
    override fun onActivityResumed(activity: Activity) = sampleMemory(forceFloor = false)
    override fun onActivityCreated(activity: Activity, savedInstanceState: Bundle?) = Unit
    override fun onActivityStarted(activity: Activity) = Unit
    override fun onActivityPaused(activity: Activity) = Unit
    override fun onActivityStopped(activity: Activity) = Unit
    override fun onActivitySaveInstanceState(activity: Activity, outState: Bundle) = Unit
    override fun onActivityDestroyed(activity: Activity) = Unit

    private companion object {
        const val TAG = "AdaptiveMemoryGovernor"
        const val MIB_BYTES = 1024L * 1024L
        const val RECOVERY_COOLDOWN_MS = 30_000L
    }
}
