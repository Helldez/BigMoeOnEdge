package io.bigmoeonedge.app.engine

import io.bigmoeonedge.app.data.CheckState
import io.bigmoeonedge.app.data.DiscoveredModel
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

/**
 * What each entry of the Models screen's list is on this phone, asked of the server and kept for the
 * app's run (the web UI's ui/src/stores/advisor.svelte.ts): the check of every catalog entry and every
 * model the server found at its sources. Asked a few at a time, so a list of twenty does not open
 * twenty header reads at once; asked again when the phone's measurement changes or an answer ends.
 */
object Advisor {
    // Each check is a few range requests of a header: four at a time keeps a long list moving.
    private const val PARALLEL = 4

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val _checks = MutableStateFlow<Map<String, CheckState>>(emptyMap())
    val checks: StateFlow<Map<String, CheckState>> = _checks.asStateFlow()
    private val _discovered = MutableStateFlow<List<DiscoveredModel>>(emptyList())
    val discovered: StateFlow<List<DiscoveredModel>> = _discovered.asStateFlow()

    private val queue = ArrayDeque<String>()
    private var running = 0
    private var measured = ""
    // A new measurement forgets the answers: one asked before it lands in the old generation and is dropped.
    private var generation = 0

    /** Ask for [ids] not asked yet. */
    @Synchronized
    fun want(ids: List<String>) {
        for (id in ids) if (id !in _checks.value && id !in queue) queue.addLast(id)
        pump()
    }

    /** Ask the server what its sources hold now, and queue each model for the same check. */
    fun discover() {
        scope.launch {
            // Discovery is an extra: the catalog and the search stand without it.
            Engine.discover().onSuccess { found ->
                _discovered.value = found
                want(found.map { it.id })
            }
        }
    }

    /** The phone's measurement the answers were priced with (empty before any): a new one forgets
     *  them, so a list checked before the first load is asked again with its speeds. */
    @Synchronized
    fun measuredAs(key: String) {
        // A plan missing for a moment (refreshed, a load that failed) is no new measurement: only
        // another measurement forgets the answers, or every refresh would ask every model again.
        if (key == measured || key.isEmpty()) return
        val had = measured.isNotEmpty() || _checks.value.isNotEmpty()
        measured = key
        if (had) {
            generation++
            queue.clear()
            running = 0
            _checks.value = emptyMap()
        }
    }

    @Synchronized
    private fun pump() {
        while (running < PARALLEL && queue.isNotEmpty()) {
            val id = queue.removeFirst()
            if (id in _checks.value) continue
            _checks.update { it + (id to CheckState.Pending) }
            running++
            val gen = generation
            scope.launch {
                val answer = Engine.inspectEntry(id).fold({ CheckState.Done(it) }, { CheckState.Failed(it.message ?: "") })
                finished(gen, id, answer)
            }
        }
    }

    @Synchronized
    private fun finished(gen: Int, id: String, answer: CheckState) {
        if (gen != generation) return
        _checks.update { it + (id to answer) }
        running--
        pump()
    }
}
