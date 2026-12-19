package com.openstation.launcher

import android.content.Context
import android.graphics.ImageDecoder
import android.graphics.drawable.Animatable
import android.graphics.drawable.AnimatedImageDrawable
import android.graphics.drawable.Drawable
import android.os.Build
import android.view.View
import android.view.ViewParent
import android.widget.ImageView
import java.lang.ref.WeakReference
import java.util.WeakHashMap

/**
 * Decodes animated sprite resources (animated GIF/WebP on API 28+) cleanly while falling back
 * to static drawables where unsupported.
 *
 * Strictly gates [AnimatedImageDrawable.start] / [AnimatedImageDrawable.stop] on true visibility,
 * attachment, non-zero alpha, and active window state so hidden overlays (apps drawer, closed
 * control center, closed player sheet, screensaver-covered home) never spin Android's
 * AnimatedImageThread at 60 FPS in the background.
 */
object AnimatedSpriteHelper {

    private class SpriteEntry(
        val resId: Int,
        val drawable: Drawable
    )

    private val entries = WeakHashMap<ImageView, SpriteEntry>()
    private val attachedViews = ArrayList<WeakReference<ImageView>>(12)
    @Volatile
    private var globalWindowActive = true
    private var exclusiveVisibleRoot: WeakReference<View>? = null

    fun loadDrawable(context: Context, resId: Int, autoStart: Boolean = true): Drawable? {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            try {
                val src = ImageDecoder.createSource(context.resources, resId)
                val d = ImageDecoder.decodeDrawable(src)
                if (d is AnimatedImageDrawable) {
                    d.repeatCount = AnimatedImageDrawable.REPEAT_INFINITE
                    if (autoStart) d.start() else d.stop()
                }
                return d
            } catch (_: Throwable) {
            }
        }
        return context.getDrawable(resId)
    }

    private val attachmentListener = object : View.OnAttachStateChangeListener {
        override fun onViewAttachedToWindow(v: View) {
            if (v is ImageView) entries[v]?.let { syncView(v, it.drawable) }
        }

        override fun onViewDetachedFromWindow(v: View) {
            if (v is ImageView) (entries[v]?.drawable as? Animatable)?.stop()
        }
    }

    fun attach(view: ImageView, resId: Int) {
        val prev = entries[view]
        if (prev != null && prev.resId == resId) {
            // Album artwork may have replaced this ImageView's drawable directly.
            // Restore the cached sprite before reusing it.
            if (view.drawable !== prev.drawable) view.setImageDrawable(prev.drawable)
            syncView(view, prev.drawable)
            return
        }
        (prev?.drawable as? Animatable)?.stop()

        val d = loadDrawable(view.context, resId, autoStart = false)
        view.setImageDrawable(d)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P && d is AnimatedImageDrawable) {
            val isNewView = !entries.containsKey(view)
            entries[view] = SpriteEntry(resId, d)
            if (isNewView) {
                attachedViews.add(WeakReference(view))
                view.addOnAttachStateChangeListener(attachmentListener)
            }
            view.post {
                entries[view]?.let { syncView(view, it.drawable) }
            }
        } else if (entries.remove(view) != null) {
            view.removeOnAttachStateChangeListener(attachmentListener)
            attachedViews.removeAll { it.get() == null || it.get() === view }
        }
    }

    fun syncAll(windowActive: Boolean = globalWindowActive) {
        globalWindowActive = windowActive
        val it = attachedViews.iterator()
        while (it.hasNext()) {
            val v = it.next().get()
            if (v == null) {
                it.remove()
                continue
            }
            val entry = entries[v]
            if (entry != null) {
                syncView(v, entry.drawable)
            }
        }
    }

    // A full-screen screensaver covers the home UI but contains its own sprites.
    // Keep only sprites inside that overlay running until it closes.
    fun setExclusiveVisibleRoot(root: View?) {
        if (exclusiveVisibleRoot?.get() === root) return
        exclusiveVisibleRoot = root?.let { WeakReference(it) }
        syncAll()
    }

    private fun syncView(view: ImageView, drawable: Drawable) {
        if (drawable !is Animatable) return
        val shouldAnimate = view.drawable === drawable &&
            globalWindowActive &&
            view.isAttachedToWindow &&
            view.windowVisibility == View.VISIBLE &&
            isEffectivelyVisible(view)
        if (shouldAnimate) {
            if (!drawable.isRunning) drawable.start()
        } else {
            if (drawable.isRunning) drawable.stop()
        }
    }

    private fun isEffectivelyVisible(view: View): Boolean {
        if (view.visibility != View.VISIBLE || view.alpha <= 0.02f) return false
        val requiredRoot = exclusiveVisibleRoot?.get()
        var inRequiredRoot = requiredRoot == null || view === requiredRoot
        var p: ViewParent? = view.parent
        while (p is View) {
            if (p === requiredRoot) inRequiredRoot = true
            if (p.visibility != View.VISIBLE || p.alpha <= 0.02f) return false
            p = (p as View).parent
        }
        return inRequiredRoot
    }
}

fun ImageView.setSpriteDrawable(resId: Int) {
    AnimatedSpriteHelper.attach(this, resId)
}
