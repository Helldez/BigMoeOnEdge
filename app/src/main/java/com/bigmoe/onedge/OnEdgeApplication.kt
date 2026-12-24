package com.bigmoe.onedge

import android.app.Application
import com.bigmoe.onedge.core.AdaptiveMemoryGovernor
import com.bigmoe.onedge.di.AppContainer
import com.bigmoe.onedge.core.HexagonRuntimeSetup

class OnEdgeApplication : Application() {

    lateinit var container: AppContainer
        private set

    private lateinit var adaptiveMemoryGovernor: AdaptiveMemoryGovernor

    override fun onCreate() {
        super.onCreate()
        com.bigmoe.onedge.i18n.I18n.load(this)
        // Configure FastRPC search paths before EngineNativeBridge loads the native library.
        // The ordinary CPU build contains no DSP skeleton assets; setup then safely no-ops.
        HexagonRuntimeSetup.prepare(this)
        container = AppContainer(this)
        adaptiveMemoryGovernor = AdaptiveMemoryGovernor(this, container.engineController)
        registerComponentCallbacks(adaptiveMemoryGovernor)
        registerActivityLifecycleCallbacks(adaptiveMemoryGovernor)
        adaptiveMemoryGovernor.start()
        container.autoLoadLastModelIfEnabled()
        container.startApiServerIfEnabled()
    }
}
