package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.drawable.Drawable
import android.os.Build
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ImageSpan
import android.util.TypedValue
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView

/**
 * Shared helpers for attaching crisp VectorDrawable / PNG sprites to TextViews, badges, pills,
 * and inline hint labels in place of plain Unicode emojis or font-dependent dingbats.
 */
object SpriteIcons {
    fun dp(ctx: Context, v: Int): Int = TypedValue.applyDimension(
        TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), ctx.resources.displayMetrics
    ).toInt().coerceAtLeast(1)

    fun scaledDrawable(ctx: Context, resId: Int, sizeDp: Int, tintColor: Int? = null): Drawable? {
        if (resId == 0) return null
        val d = ctx.getDrawable(resId)?.mutate() ?: return null
        if (tintColor != null) d.setTint(tintColor)
        val px = dp(ctx, sizeDp)
        d.setBounds(0, 0, px, px)
        return d
    }

    fun setStart(tv: TextView, resId: Int, sizeDp: Int = 16, gapDp: Int = 6, tintColor: Int? = null) {
        val d = if (resId != 0) scaledDrawable(tv.context, resId, sizeDp, tintColor) else null
        tv.setCompoundDrawablesRelative(d, null, null, null)
        tv.compoundDrawablePadding = if (d != null) dp(tv.context, gapDp) else 0
    }

    fun setBadge(
        tv: TextView,
        resId: Int,
        text: CharSequence,
        sizeDp: Int = 15,
        gapDp: Int = 6,
        tintColor: Int? = null
    ) {
        tv.text = text
        setStart(tv, resId, sizeDp, gapDp, tintColor)
    }

    fun makeIconView(ctx: Context, resId: Int, sizeDp: Int): ImageView {
        val px = dp(ctx, sizeDp)
        return ImageView(ctx).apply {
            setImageResource(resId)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(px, px)
        }
    }

    fun makeInlineText(
        ctx: Context,
        segments: List<Pair<Int, String>>,
        iconSizeDp: Int = 15
    ): CharSequence {
        val sb = SpannableStringBuilder()
        val align = if (Build.VERSION.SDK_INT >= 29) ImageSpan.ALIGN_CENTER else ImageSpan.ALIGN_BASELINE
        for ((resId, suffix) in segments) {
            if (resId != 0) {
                val d = scaledDrawable(ctx, resId, iconSizeDp)
                if (d != null) {
                    val start = sb.length
                    sb.append("\uFFFC")
                    sb.setSpan(ImageSpan(d, align), start, sb.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                }
            }
            if (suffix.isNotEmpty()) sb.append(suffix)
        }
        return sb
    }

    fun weatherDrawableRes(condition: String?): Int = when (ScreensaverScenes.weatherIconKind(condition)) {
        ScreensaverScenes.WeatherIconKind.THUNDER -> R.drawable.ic_sp_weather_thunder
        ScreensaverScenes.WeatherIconKind.SNOW -> R.drawable.ic_sp_weather_snow
        ScreensaverScenes.WeatherIconKind.RAIN -> R.drawable.ic_sp_weather_rain
        ScreensaverScenes.WeatherIconKind.FOG -> R.drawable.ic_sp_weather_fog
        ScreensaverScenes.WeatherIconKind.PARTLY -> R.drawable.ic_sp_weather_partly
        ScreensaverScenes.WeatherIconKind.CLOUD -> R.drawable.ic_sp_weather_cloud
        ScreensaverScenes.WeatherIconKind.NIGHT -> R.drawable.ic_sp_weather_night
        ScreensaverScenes.WeatherIconKind.SUN -> R.drawable.ic_sp_weather_sun
    }

    fun drawToBitmap(ctx: Context, resId: Int, sizePx: Int): Bitmap? {
        val d = ctx.getDrawable(resId)?.mutate() ?: return null
        val bmp = Bitmap.createBitmap(sizePx, sizePx, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bmp)
        d.setBounds(0, 0, sizePx, sizePx)
        d.draw(canvas)
        return bmp
    }
}
