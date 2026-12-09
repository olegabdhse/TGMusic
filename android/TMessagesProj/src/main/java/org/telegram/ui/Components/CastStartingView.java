package org.telegram.ui.Components;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.animation.ValueAnimator;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.SweepGradient;
import android.os.SystemClock;
import android.view.View;
import android.widget.TextView;

import androidx.annotation.NonNull;

/**
 * TGMusic cast: the mark over a cover while the chosen song starts on the other device. A soft shade comes over the
 * cover, a comet ring turns in its middle (its tail breathing), and when the song really plays the ring blooms out and
 * the shade lifts. The curves and timings are those of the news tab (EASE_OUT_QUINT, 280-420 ms).
 *
 * Also the two small helpers the players share: a light running along a seek line while it starts, and the change of
 * a text with a short slide.
 */
public class CastStartingView extends View {

    private final Paint shade = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint ring = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint track = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint bloom = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF arc = new RectF();
    private final Matrix matrix = new Matrix();
    private SweepGradient comet;
    private float radius;
    private boolean starting;
    private float shown; // 0..1: the shade and the ring
    private float bloomed = 1f; // 0..1: the ring going out when the song plays (1: nothing)
    private ValueAnimator showAnimator, bloomAnimator;
    private long startedAt;

    public CastStartingView(Context context) {
        super(context);
        ring.setStyle(Paint.Style.STROKE);
        ring.setStrokeCap(Paint.Cap.ROUND);
        track.setStyle(Paint.Style.STROKE);
        bloom.setStyle(Paint.Style.STROKE);
        setWillNotDraw(false);
        setClickable(false);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    }

    /** The corners of the cover under it, so the shade has the same shape. */
    public void setRadius(float radius) {
        this.radius = radius;
        invalidate();
    }

    public boolean isStarting() {
        return starting;
    }

    /** On while the chosen song starts on the other device; off once it plays there (the ring blooms out). */
    public void setStarting(boolean value, boolean animated) {
        if (starting == value) return;
        starting = value;
        if (value) startedAt = SystemClock.elapsedRealtime();
        if (showAnimator != null) showAnimator.cancel();
        if (bloomAnimator != null) bloomAnimator.cancel();
        if (!animated || !isAttachedToWindow()) {
            shown = value ? 1f : 0f;
            bloomed = 1f;
            invalidate();
            return;
        }
        showAnimator = ValueAnimator.ofFloat(shown, value ? 1f : 0f);
        showAnimator.addUpdateListener(a -> {
            shown = (float) a.getAnimatedValue();
            invalidate();
        });
        showAnimator.setDuration(value ? 280 : 420);
        showAnimator.setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT);
        showAnimator.start();
        if (!value) {
            bloomed = 0f;
            bloomAnimator = ValueAnimator.ofFloat(0f, 1f);
            bloomAnimator.addUpdateListener(a -> {
                bloomed = (float) a.getAnimatedValue();
                invalidate();
            });
            bloomAnimator.setDuration(520);
            bloomAnimator.setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT);
            bloomAnimator.start();
        }
        invalidate();
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        if (showAnimator != null) showAnimator.cancel();
        if (bloomAnimator != null) bloomAnimator.cancel();
        shown = starting ? 1f : 0f;
        bloomed = 1f;
    }

    @Override
    protected void onDraw(@NonNull Canvas canvas) {
        final int w = getWidth(), h = getHeight();
        if (w <= 0 || h <= 0 || shown <= 0.001f && bloomed >= 0.999f) return;
        final float cx = w / 2f, cy = h / 2f;
        final float size = Math.min(w, h);
        final float r = Math.max(dp(7), Math.min(size * 0.17f, dp(30)));
        final float stroke = Math.max(dp(2), r * 0.16f);

        // the shade: a little more in the middle, where the ring is
        if (shown > 0.001f) {
            shade.setColor(0xFF000000);
            shade.setAlpha((int) (110 * shown));
            canvas.drawRoundRect(0, 0, w, h, radius, radius, shade);
        }

        final long now = SystemClock.elapsedRealtime();
        if (shown > 0.001f) {
            final float t = (now - startedAt) / 1000f;
            final float scale = 0.82f + 0.18f * shown;
            // the faint full circle under the comet
            track.setStrokeWidth(stroke);
            track.setColor(0xFFFFFFFF);
            track.setAlpha((int) (46 * shown));
            canvas.drawCircle(cx, cy, r * scale, track);
            // the comet: a turn in 1.1 s, its tail breathing between a quarter and two thirds of the circle
            final float sweep = 95f + 145f * (0.5f - 0.5f * (float) Math.cos(t * Math.PI / 0.9f));
            final float angle = (t * 327f) % 360f;
            // transparent at the tail, white at the head; turned with the arc
            final float head01 = Math.min(0.999f, sweep / 360f);
            comet = new SweepGradient(cx, cy, new int[]{0x00FFFFFF, 0xFFFFFFFF, 0x00FFFFFF}, new float[]{0f, head01, Math.min(1f, head01 + 0.001f)});
            matrix.reset();
            matrix.postRotate(angle, cx, cy);
            comet.setLocalMatrix(matrix);
            ring.setShader(comet);
            ring.setStrokeWidth(stroke);
            ring.setAlpha((int) (255 * shown));
            final float rr = r * scale;
            arc.set(cx - rr, cy - rr, cx + rr, cy + rr);
            canvas.drawArc(arc, angle, sweep, false, ring);
            ring.setShader(null);
            // the head of the comet: a small bright dot
            final double head = Math.toRadians(angle + sweep);
            ring.setStyle(Paint.Style.FILL);
            ring.setColor(0xFFFFFFFF);
            ring.setAlpha((int) (255 * shown));
            canvas.drawCircle(cx + (float) Math.cos(head) * rr, cy + (float) Math.sin(head) * rr, stroke * 0.62f, ring);
            ring.setStyle(Paint.Style.STROKE);
            postInvalidateOnAnimation();
        }

        // the bloom: the ring grows and fades when the song plays
        if (bloomed < 0.999f) {
            final float k = bloomed;
            bloom.setColor(0xFFFFFFFF);
            bloom.setAlpha((int) (200 * (1f - k)));
            bloom.setStrokeWidth(stroke * (1f - 0.6f * k));
            canvas.drawCircle(cx, cy, r * (1f + 1.4f * k), bloom);
            postInvalidateOnAnimation();
        }
    }

    // ===================================================================== The seek line while it starts

    private static final Paint linePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static final Matrix lineMatrix = new Matrix();
    private static LinearGradient lineGradient;
    private static int lineColor;

    /**
     * A light that runs along the line (left to right, eased, one pass in 1.25 s), in the color of the played part.
     * The caller keeps invalidating while it is shown.
     */
    public static void drawStartingLine(Canvas canvas, float left, float top, float right, float bottom, int color, long startedAt) {
        final float width = right - left;
        if (width <= 0) return;
        if (lineGradient == null || lineColor != color) {
            lineColor = color;
            final int clear = color & 0x00FFFFFF;
            lineGradient = new LinearGradient(0, 0, 1, 0, new int[]{clear, color, clear}, new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP);
        }
        final float period = 1250f;
        final float t = ((SystemClock.elapsedRealtime() - startedAt) % (long) period) / period;
        final float eased = CubicBezierInterpolator.EASE_BOTH.getInterpolation(t);
        final float glow = width * 0.38f;
        final float x = left - glow + (width + glow) * eased;
        lineMatrix.reset();
        lineMatrix.setScale(glow, 1);
        lineMatrix.postTranslate(x, 0);
        lineGradient.setLocalMatrix(lineMatrix);
        linePaint.setShader(lineGradient);
        final float r = (bottom - top) / 2f;
        canvas.save();
        canvas.clipRect(left, top - r, right, bottom + r);
        canvas.drawRoundRect(Math.max(left, x), top, Math.min(right, x + glow), bottom, r, r, linePaint);
        canvas.restore();
        linePaint.setShader(null);
    }

    // ===================================================================== A text changing

    /** The old text slides up and fades, the new one comes from below (the news tab's curve). Same text: nothing. */
    public static void swapText(TextView view, CharSequence text, boolean animated) {
        final CharSequence was = view.getText();
        if (was != null && text != null && was.toString().contentEquals(text)) return;
        view.animate().cancel();
        if (!animated || !view.isAttachedToWindow() || view.getWidth() == 0) {
            view.setText(text);
            view.setAlpha(1f);
            view.setTranslationY(0);
            return;
        }
        final float shift = dp(7);
        view.animate().alpha(0f).translationY(-shift).setDuration(120).setInterpolator(CubicBezierInterpolator.EASE_IN)
                .withEndAction(() -> {
                    view.setText(text);
                    view.setTranslationY(shift);
                    view.animate().alpha(1f).translationY(0).setDuration(320).setInterpolator(CubicBezierInterpolator.EASE_OUT_QUINT)
                            .withEndAction(null).start();
                }).start();
    }
}
