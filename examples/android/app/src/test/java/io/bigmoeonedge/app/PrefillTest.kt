package io.bigmoeonedge.app

import io.bigmoeonedge.app.chat.Prefill
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PrefillTest {
    @Test
    fun theShareReadDrawsTheBar() {
        val p = Prefill.of(JSONObject("""{"conversation":"c","total":1000,"cached":200,"processed":400}"""))!!
        assertEquals(0.5f, p.share, 1e-6f)
        assertTrue(p.reading && p.worthABar)
        assertEquals(1f, p.copy(processed = 900).share, 1e-6f)
        // A prompt the context already held whole has nothing left to read.
        assertFalse(p.copy(cached = 1000, processed = 0).reading)
        assertFalse(p.copy(total = 300, cached = 100).worthABar)
        assertNull(Prefill.of(JSONObject("""{"conversation":"c","total":10}""")))
    }
}
