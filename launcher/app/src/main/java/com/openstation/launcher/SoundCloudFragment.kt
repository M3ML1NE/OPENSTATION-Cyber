package com.openstation.launcher

import kotlin.math.roundToLong

/** One finite, seekable fMP4 resource. Never expose a streaming or unknown length to Stagefright. */
internal class SoundCloudFragment(private val init: ByteArray, private val media: ByteArray) {
    val size = init.size.toLong() + media.size

    init {
        require(init.isNotEmpty() && media.isNotEmpty())
    }

    fun readAt(position: Long, buffer: ByteArray, offset: Int, count: Int): Int {
        if (count == 0) return 0
        if (position !in 0 until size || count < 0 || offset < 0 || offset >= buffer.size) return -1
        // Subtract before clamping. Extractors can probe the end with very large offsets.
        val len = minOf(size - position, count.toLong(), (buffer.size - offset).toLong()).toInt()
        val prefix = minOf(len, (init.size - position).coerceAtLeast(0L).toInt())
        if (prefix > 0) System.arraycopy(init, position.toInt(), buffer, offset, prefix)
        if (len > prefix) {
            System.arraycopy(media, (position + prefix - init.size).toInt(), buffer, offset + prefix, len - prefix)
        }
        return len
    }
}

/** Preserve EXTINF precision when mapping a seek to a fragment and a decoder timestamp. */
internal class SoundCloudTimeline(durationsSec: List<Double>) {
    private val starts = LongArray(durationsSec.size + 1)
    val count = durationsSec.size
    val durationMs: Long get() = starts.last() / 1000

    init {
        require(durationsSec.isNotEmpty())
        durationsSec.forEachIndexed { index, seconds ->
            require(seconds.isFinite() && seconds > 0)
            val us = (seconds * 1_000_000.0).roundToLong()
            require(us > 0 && us <= Long.MAX_VALUE - starts[index])
            starts[index + 1] = starts[index] + us
        }
    }

    fun startUs(index: Int): Long = starts[index]

    fun segmentAt(positionMs: Long): Int {
        val found = starts.binarySearch(positionMs.coerceIn(0, durationMs) * 1000)
        return (if (found >= 0) found else -found - 2).coerceIn(0, count - 1)
    }
}
