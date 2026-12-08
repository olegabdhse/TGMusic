package org.telegram.ui;

import static org.telegram.messenger.AndroidUtilities.dp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;

import androidx.annotation.NonNull;

import org.telegram.messenger.MusicCast;

/**
 * The cast button of the music players: a screen with waves in its lower left corner. Lit while this device is linked to
 * another one; a tap opens the sheet of devices (or the remote, or the host line).
 */
public class MusicCastButton extends android.view.View implements MusicCast.Listener {

    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final RectF arc = new RectF();
    private final float size;
    private int color = 0xFFFFFFFF, activeColor = 0xFF4FAE4E;

    public MusicCastButton(Context context, float sizeDp) {
        super(context);
        size = dp(sizeDp);
        paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStrokeJoin(Paint.Join.ROUND);
        setOnClickListener(v -> MusicCastSheet.open(getContext()));
        setContentDescription(org.telegram.messenger.TgLang.tr("Слушать на устройстве"));
    }

    public void setColors(int color, int activeColor) {
        this.color = color;
        this.activeColor = activeColor;
        invalidate();
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        MusicCast.getInstance().addListener(this);
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        MusicCast.getInstance().removeListener(this);
    }

    @Override
    public void onCastChanged() {
        invalidate();
    }

    @Override
    protected void onDraw(@NonNull Canvas canvas) {
        final boolean linked = MusicCast.getInstance().getRole() != MusicCast.IDLE;
        paint.setColor(linked ? activeColor : color);
        final float w = size, h = size * 0.8f;
        final float l = (getWidth() - w) / 2f, t = (getHeight() - h) / 2f, r = l + w, b = t + h, c = size * 0.12f;
        paint.setStrokeWidth(size * 0.085f);
        paint.setStyle(Paint.Style.STROKE);
        // the screen, open at the lower left corner where the waves are
        path.reset();
        path.moveTo(l, t + h * 0.38f);
        path.lineTo(l, t + c);
        path.quadTo(l, t, l + c, t);
        path.lineTo(r - c, t);
        path.quadTo(r, t, r, t + c);
        path.lineTo(r, b - c);
        path.quadTo(r, b, r - c, b);
        path.lineTo(l + w * 0.48f, b);
        canvas.drawPath(path, paint);
        // the waves
        for (float radius : new float[]{w * 0.27f, w * 0.45f}) {
            arc.set(l - radius, b - radius, l + radius, b + radius);
            canvas.drawArc(arc, 270, 90, false, paint);
        }
        paint.setStyle(Paint.Style.FILL);
        canvas.drawCircle(l + w * 0.04f, b - w * 0.04f, w * 0.09f, paint);
    }
}
