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
                if (changed && path != null) sampleMemory(forceMinimum = false)
            }
        }
    }

    private fun sampleMemory(forceMinimum: Boolean) = synchronized(lock) {
        val model = engineController.loadedModel() ?: return@synchronized
        val config = model.config
        if (config.cacheMode != CacheMode.AUTO || config.mmapBaseline) return@synchronized
        val manager = activityManager ?: return@synchronized
        val memory = ActivityManager.MemoryInfo()
        manager.getMemoryInfo(memory)

        // During a turn, use the last queued target. Native reads are serialized with generation and only
        // attempted when EngineController reports the session idle.
        val currentBudget = engineController.adaptiveCacheBudgetMb() ?: lastRequestedBudgetMb ?: return@synchronized
        val ceiling = if (config.cacheCeilMb > 0) config.cacheCeilMb else Int.MAX_VALUE
        val target = AdaptiveCacheBudgetPolicy.targetBudgetMb(
            currentBudgetMb = currentBudget,
            totalBytes = memory.totalMem,
            availableBytes = memory.availMem,
            lowMemoryThresholdBytes = memory.threshold,
            configuredFreeFloorMb = config.cacheFloorMb,
            lowMemory = memory.lowMemory,
            forceMinimum = forceMinimum,
            ceilingMb = ceiling
        ) ?: return@synchronized

        val emergency = forceMinimum || memory.lowMemory
        if (!AdaptiveCacheBudgetPolicy.shouldApply(currentBudget, target, emergency)) return@synchronized
        val now = SystemClock.elapsedRealtime()
        if (!emergency && target > currentBudget && now - lastRequestAtMs < RECOVERY_COOLDOWN_MS) return@synchronized

        if (engineController.requestAdaptiveCacheBudgetMb(target)) {
            lastRequestedBudgetMb = target
            lastRequestAtMs = now
            Log.i(TAG, "Queued adaptive expert-cache budget: " + target + " MiB (current=" + currentBudget +
                " MiB, available=" + memory.availMem / MIB_BYTES + " MiB, lowMemory=" + memory.lowMemory +
                ", forceMinimum=" + forceMinimum + ")")
        }
    }

    override fun onTrimMemory(level: Int) {
        val forceMinimum = level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW ||
            level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL ||
            level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND
        val isPressureSignal = level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_MODERATE ||
            level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW ||
            level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL ||
            level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND
        if (isPressureSignal) sampleMemory(forceMinimum)
    }

    override fun onLowMemory() = sampleMemory(forceMinimum = true)
    override fun onConfigurationChanged(newConfig: Configuration) = Unit
    override fun onActivityResumed(activity: Activity) = sampleMemory(forceMinimum = false)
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
