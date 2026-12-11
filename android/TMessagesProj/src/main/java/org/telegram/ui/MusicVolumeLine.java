package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.view.MotionEvent;
import android.view.View;

import androidx.annotation.NonNull;

import org.telegram.messenger.MusicCast;

/**
 * v2.1: the volume of the songs as a thin line with a small speaker at each end: a touch or a drag sets it. While this
 * device is the remote of a cast it is the volume of the host. The line follows the volume by itself (the volume keys,
 * the other device).
 */
public class MusicVolumeLine extends View {
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final boolean speakers;
    private float value = -1;
    private boolean dragging;
    private int color = 0xFFFFFFFF, dim = 0x99FFFFFF, track = 0x40FFFFFF;
    private Runnable onTouched;

    private final Runnable follow = new Runnable() {
        @Override
        public void run() {
            if (!dragging) setValue((float) MusicCast.getInstance().getVolume());
            if (isAttachedToWindow()) postDelayed(this, 200);
        }
    };

    public MusicVolumeLine(Context context, boolean speakers) {
        super(context);
        this.speakers = speakers;
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeCap(Paint.Cap.ROUND);
        stroke.setStrokeJoin(Paint.Join.ROUND);
        stroke.setStrokeWidth(dp(1.4f));
    }

    public void setColors(int color, int dim, int track) {
        this.color = color;
        this.dim = dim;
        this.track = track;
        invalidate();
    }

    /** Each touch of the line (to keep a panel open while the volume is set). */
    public void setOnTouched(Runnable onTouched) {
        this.onTouched = onTouched;
    }

    public void setValue(float v) {
        if (dragging || Math.abs(v - value) < 0.002f) return;
        value = v;
        invalidate();
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        removeCallbacks(follow);
        post(follow);
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        removeCallbacks(follow);
    }

    private float lineLeft() {
        return speakers ? dp(24) : dp(8);
    }

    private float lineRight() {
        return getWidth() - (speakers ? dp(26) : dp(8));
    }

    private float valueAt(MotionEvent event) {
        return Math.max(0, Math.min(1, (event.getX() - lineLeft()) / Math.max(1, lineRight() - lineLeft())));
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                dragging = true;
                if (getParent() != null) getParent().requestDisallowInterceptTouchEvent(true);
            case MotionEvent.ACTION_MOVE:
            case MotionEvent.ACTION_UP:
                value = valueAt(event);
                MusicCast.getInstance().setVolume(value);
                if (onTouched != null) onTouched.run();
                invalidate();
                if (event.getActionMasked() != MotionEvent.ACTION_UP) return true;
            case MotionEvent.ACTION_CANCEL:
                dragging = false;
                invalidate();
                return true;
        }
        return false;
    }

    private void speaker(Canvas canvas, float cx, float cy, int waves) {
        final float u = dp(0.8f);
        path.reset();
        path.moveTo(cx - 6 * u, cy - 2.5f * u);
        path.lineTo(cx - 3 * u, cy - 2.5f * u);
        path.lineTo(cx + 1 * u, cy - 6 * u);
        path.lineTo(cx + 1 * u, cy + 6 * u);
        path.lineTo(cx - 3 * u, cy + 2.5f * u);
        path.lineTo(cx - 6 * u, cy + 2.5f * u);
        path.close();
        canvas.drawPath(path, stroke);
        for (int i = 1; i <= waves; i++) {
            final float r = (2.5f + 3 * i) * u;
            canvas.drawArc(cx + u - r, cy - r, cx + u + r, cy + r, -45, 90, false, stroke);
        }
    }

    @Override
    protected void onDraw(@NonNull Canvas canvas) {
        final float v = Math.max(0, value);
        final float cy = getHeight() / 2f, h = dp(dragging ? 4 : 3), r = h / 2f;
        final float left = lineLeft(), right = lineRight();
        if (speakers) {
            stroke.setColor(dim);
            speaker(canvas, dp(10), cy, 0);
            speaker(canvas, getWidth() - dp(14), cy, 2);
        }
        paint.setColor(track);
        canvas.drawRoundRect(left, cy - r, right, cy + r, r, r, paint);
        paint.setColor(color);
        final float x = left + (right - left) * v;
        if (x > left) canvas.drawRoundRect(left, cy - r, x, cy + r, r, r, paint);
        canvas.drawCircle(x, cy, dp(dragging ? 7 : 5), paint);
    }

    /** A speaker that shows the volume (no waves when silent, one, two when loud). */
    public static class Speaker extends View {
        private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();
        private int color = 0xFFFFFFFF;
        private int waves = -1;

        private final Runnable follow = new Runnable() {
            @Override
            public void run() {
                final double volume = MusicCast.getInstance().getVolume();
                final int next = volume <= 0.001 ? 0 : volume > 0.5 ? 2 : 1;
                if (next != waves) {
                    waves = next;
                    invalidate();
                }
                if (isAttachedToWindow()) postDelayed(this, 300);
            }
        };

        public Speaker(Context context) {
            super(context);
            stroke.setStyle(Paint.Style.STROKE);
            stroke.setStrokeCap(Paint.Cap.ROUND);
            stroke.setStrokeJoin(Paint.Join.ROUND);
            stroke.setStrokeWidth(dp(1.5f));
        }

        public void setColor(int color) {
            this.color = color;
            invalidate();
        }

        @Override
        protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            removeCallbacks(follow);
            post(follow);
        }

        @Override
        protected void onDetachedFromWindow() {
            super.onDetachedFromWindow();
            removeCallbacks(follow);
        }

        @Override
        protected void onDraw(@NonNull Canvas canvas) {
            final float u = dp(0.85f), cx = getWidth() / 2f - 2 * u, cy = getHeight() / 2f;
            stroke.setColor(color);
            path.reset();
            path.moveTo(cx - 6 * u, cy - 2.5f * u);
            path.lineTo(cx - 3 * u, cy - 2.5f * u);
            path.lineTo(cx + 1 * u, cy - 6 * u);
            path.lineTo(cx + 1 * u, cy + 6 * u);
            path.lineTo(cx - 3 * u, cy + 2.5f * u);
            path.lineTo(cx - 6 * u, cy + 2.5f * u);
            path.close();
            canvas.drawPath(path, stroke);
            if (waves == 0) {
                canvas.drawLine(cx + 3.5f * u, cy - 3 * u, cx + 8.5f * u, cy + 3 * u, stroke);
                canvas.drawLine(cx + 3.5f * u, cy + 3 * u, cx + 8.5f * u, cy - 3 * u, stroke);
                return;
            }
            for (int i = 1; i <= Math.max(1, waves); i++) {
                final float r = (2.5f + 3 * i) * u;
                canvas.drawArc(cx + u - r, cy - r, cx + u + r, cy + r, -45, 90, false, stroke);
            }
        }
    }
}
