package io.bigmoeonedge.app.data

import java.util.Locale

private val UNITS = listOf("B", "KiB", "MiB", "GiB", "TiB")

/**
 * A size as every UI of this project writes it (the web's `formatBytes`, ui/src/lib/format.ts):
 * binary units, one decimal below 100 and none from 100 up, none for bytes. One rule, so the same
 * file reads "16.1 GiB" on the desktop and on the phone; ui/src/lib/parity.json holds the cases.
 */
fun formatBytes(bytes: Long): String = formatBytes(bytes.toDouble())

fun formatBytes(bytes: Double): String {
    if (!bytes.isFinite() || bytes < 0) return "?"
    var v = bytes
    var u = 0
    while (v >= 1024 && u < UNITS.size - 1) {
        v /= 1024
        u++
    }
    return String.format(Locale.US, if (u == 0 || v >= 100) "%.0f %s" else "%.1f %s", v, UNITS[u])
}

/** A size given in MiB, written as [formatBytes] writes it. */
fun formatMib(mib: Double): String = formatBytes(mib * 1024 * 1024)
