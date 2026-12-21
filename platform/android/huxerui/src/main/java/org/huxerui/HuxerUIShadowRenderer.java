package org.huxerui;

import android.graphics.Bitmap;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Region;
import android.os.Build;
import android.util.LruCache;

final class HuxerUIShadowRenderer {
    private static final int MINIMUM_CACHE_BYTES = 2 * 1024 * 1024;
    private static final int MAXIMUM_CACHE_BYTES = 8 * 1024 * 1024;
    private static final float MIN_ALIGNED_BLUR_PX = 32.0F;

    private final Paint shadowPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path outline = new Path();
    private final Paint bitmapPaint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Rect sourceSlice = new Rect();
    private final RectF destination = new RectF();
    private final RectF caster = new RectF();
    private final RectF bitmapCaster = new RectF();
    private final float density;
    private final int cacheBytes;
    private final LruCache<Object, Bitmap> cache;

    HuxerUIShadowRenderer(float density) {
        this.density = density;
        // The shadow mask cache is per host view, so keep its lazily populated ALPHA_8 cache proportional to app heap.
        long adaptiveBytes = Runtime.getRuntime().maxMemory() / 64L;
        cacheBytes = (int) Math.max(MINIMUM_CACHE_BYTES, Math.min(MAXIMUM_CACHE_BYTES, adaptiveBytes));
        cache = new LruCache<Object, Bitmap>(cacheBytes) {
            @Override
            protected int sizeOf(Object key, Bitmap bitmap) {
                return bitmap.getAllocationByteCount();
            }
        };
    }

    void clear() {
        cache.evictAll();
    }

    void draw(Canvas canvas, float x, float y, float width, float height, int color, float blurRadius,
            float cornerRadius, float offsetX, float offsetY, float spread, float originalRadius) {
        if (width <= 0.0F || height <= 0.0F || (color >>> 24) == 0) {
            return;
        }
        outline.rewind();
        outline.addRoundRect(x - offsetX + spread, y - offsetY + spread,
                x + width - offsetX - spread, y + height - offsetY - spread,
                originalRadius, originalRadius, Path.Direction.CW);
        caster.set(x, y, x + width, y + height);
        int saveCount = canvas.save();
        excludeOutline(canvas, outline);
        // A shifted or expanded caster can expose its center outside the original outline.
        boolean aligned = offsetX == 0.0F && offsetY == 0.0F && spread == 0.0F;
        boolean cached = blurRadius > 0.0F && (aligned || Build.VERSION.SDK_INT < Build.VERSION_CODES.P)
                && drawCachedShadow(canvas, x, y, width, height, color, blurRadius, cornerRadius, aligned);
        if (!cached && (blurRadius <= 0.0F || Build.VERSION.SDK_INT >= Build.VERSION_CODES.P)) {
            prepareShadow(canvas, caster, color, blurRadius);
            canvas.drawRoundRect(caster, cornerRadius, cornerRadius, shadowPaint);
            shadowPaint.clearShadowLayer();
        }
        canvas.restoreToCount(saveCount);
    }

    void drawPath(Canvas canvas, Path path, Path excludedPath, RectF bounds, int color, float offsetX, float offsetY,
            float blurRadius, float pixelX, float pixelY) {
        if (bounds.isEmpty() || (color >>> 24) == 0) {
            return;
        }
        int saveCount = canvas.save();
        excludeOutline(canvas, excludedPath);
        if (blurRadius > 0.0F && Build.VERSION.SDK_INT < Build.VERSION_CODES.P) {
            drawSoftwarePathShadow(canvas, path, bounds, color, offsetX, offsetY, blurRadius);
        } else {
            // HWUI can retain a separate blur mask for each fractional translation. Limit broad shadows to
            // two phases per axis after clipping the original outline, leaving sharp edges at full precision.
            if (blurRadius * density >= MIN_ALIGNED_BLUR_PX && canvas.isHardwareAccelerated()) {
                offsetX = alignedOffset(pixelX, offsetX);
                offsetY = alignedOffset(pixelY, offsetY);
            }
            canvas.translate(offsetX, offsetY);
            prepareShadow(canvas, bounds, color, blurRadius);
            canvas.drawPath(path, shadowPaint);
            shadowPaint.clearShadowLayer();
        }
        canvas.restoreToCount(saveCount);
    }

    private float alignedOffset(float origin, float offset) {
        float position = origin + offset * density;
        if (!Float.isFinite(position)) return offset;
        return offset + ((float) Math.rint(position * 2.0) * 0.5F - position) / density;
    }

    @SuppressWarnings("deprecation")
    private static void excludeOutline(Canvas canvas, Path excludedPath) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            canvas.clipOutPath(excludedPath);
        } else {
            canvas.clipPath(excludedPath, Region.Op.DIFFERENCE);
        }
    }

    private void prepareShadow(Canvas canvas, RectF bounds, int color, float blurRadius) {
        if (blurRadius <= 0.0F) {
            shadowPaint.setColor(color);
            return;
        }
        // Keep the opaque source outside the clip. Only the shadow is translated back into view.
        float shift = bounds.width() + blurRadius + 1.0F;
        canvas.clipRect(bounds.left - blurRadius, bounds.top - blurRadius,
                bounds.right + blurRadius, bounds.bottom + blurRadius);
        canvas.translate(shift, 0.0F);
        shadowPaint.setColor(0xFF000000);
        shadowPaint.setShadowLayer(blurRadius / 3.0F, -shift, 0.0F, color);
    }

    private boolean drawCachedShadow(Canvas canvas, float x, float y, float width, float height, int color,
            float blurRadius, float cornerRadius, boolean aligned) {
        int blurExtent = Math.max(1, (int) Math.ceil(blurRadius * density));
        int casterWidth = Math.max(1, (int) Math.ceil(width * density));
        int casterHeight = Math.max(1, (int) Math.ceil(height * density));
        int cornerRadiusPixels = Math.max(0, Math.round(cornerRadius * density));
        int standardDeviation = Math.max(1, Math.round(blurRadius * density / 3.0F));

        // When the caster is wider and taller than two blurred corners plus a 2px straight-edge strip,
        // bake one minimal square mask shared by all casters with the same (cornerRadius, blurRadius, density).
        long cornerSliceLong = (long) cornerRadiusPixels + (long) blurExtent * 2L;
        long patchCasterLong = ((long) cornerRadiusPixels + (long) blurExtent) * 2L + 2L;
        if (aligned && patchCasterLong <= Integer.MAX_VALUE && cornerSliceLong <= Integer.MAX_VALUE
                && casterWidth >= patchCasterLong && casterHeight >= patchCasterLong) {
            int patchCaster = (int) patchCasterLong;
            int cornerSlice = (int) cornerSliceLong;
            long patchBitmapDim = (long) patchCaster + (long) blurExtent * 2L;
            if (patchBitmapDim <= Integer.MAX_VALUE && patchBitmapDim * patchBitmapDim <= cacheBytes) {
                ShadowKey key = new ShadowKey(patchCaster, patchCaster, cornerRadiusPixels, blurExtent,
                        standardDeviation);
                Bitmap bitmap = getOrCreateShadowBitmap(key);
                if (bitmap != null) {
                    drawNinePatchBorder(canvas, bitmap, x, y, width, height, color, blurExtent, cornerSlice);
                    return true;
                }
                return false;
            }
        }

        long bitmapWidth = (long) casterWidth + (long) blurExtent * 2L;
        long bitmapHeight = (long) casterHeight + (long) blurExtent * 2L;
        if (bitmapWidth > Integer.MAX_VALUE || bitmapHeight > Integer.MAX_VALUE
                || bitmapWidth * bitmapHeight > cacheBytes) {
            return false;
        }

        ShadowKey key = new ShadowKey(casterWidth, casterHeight, cornerRadiusPixels, blurExtent, standardDeviation);
        Bitmap bitmap = getOrCreateShadowBitmap(key);
        if (bitmap == null) {
            return false;
        }

        destination.set(x - blurRadius, y - blurRadius, x + width + blurRadius, y + height + blurRadius);
        bitmapPaint.setColor(color);
        canvas.drawBitmap(bitmap, null, destination, bitmapPaint);
        return true;
    }

    private Bitmap getOrCreateShadowBitmap(ShadowKey key) {
        Bitmap bitmap = cache.get(key);
        if (bitmap == null) {
            try {
                bitmap = createShadowBitmap(key);
            } catch (OutOfMemoryError ignored) {
                return null;
            }
            cache.put(key, bitmap);
        }
        return bitmap;
    }

    private void drawNinePatchBorder(Canvas canvas, Bitmap bitmap, float x, float y, float width, float height,
            int color, int blurExtent, int cornerSlice) {
        int bw = bitmap.getWidth();
        int bh = bitmap.getHeight();
        float blurDp = blurExtent / density;
        float cornerDp = cornerSlice / density;
        float outerLeft = x - blurDp;
        float outerTop = y - blurDp;
        float outerRight = x + width + blurDp;
        float outerBottom = y + height + blurDp;
        float midLeft = outerLeft + cornerDp;
        float midTop = outerTop + cornerDp;
        float midRight = outerRight - cornerDp;
        float midBottom = outerBottom - cornerDp;

        bitmapPaint.setColor(color);

        // Four corners (including the rounded inner cutout).
        drawSlice(canvas, bitmap, 0, 0, cornerSlice, cornerSlice, outerLeft, outerTop, midLeft, midTop);
        drawSlice(canvas, bitmap, bw - cornerSlice, 0, bw, cornerSlice, midRight, outerTop, outerRight, midTop);
        drawSlice(canvas, bitmap, 0, bh - cornerSlice, cornerSlice, bh, outerLeft, midBottom, midLeft, outerBottom);
        drawSlice(canvas, bitmap, bw - cornerSlice, bh - cornerSlice, bw, bh, midRight, midBottom, outerRight,
                outerBottom);

        // Four straight edges strictly outside the caster interior.
        if (midRight > midLeft) {
            drawSlice(canvas, bitmap, cornerSlice, 0, bw - cornerSlice, blurExtent, midLeft, outerTop, midRight, y);
            drawSlice(canvas, bitmap, cornerSlice, bh - blurExtent, bw - cornerSlice, bh, midLeft, y + height,
                    midRight, outerBottom);
        }
        if (midBottom > midTop) {
            drawSlice(canvas, bitmap, 0, cornerSlice, blurExtent, bh - cornerSlice, outerLeft, midTop, x, midBottom);
            drawSlice(canvas, bitmap, bw - blurExtent, cornerSlice, bw, bh - cornerSlice, x + width, midTop,
                    outerRight, midBottom);
        }
    }

    private void drawSlice(Canvas canvas, Bitmap bitmap, int srcLeft, int srcTop, int srcRight, int srcBottom,
            float dstLeft, float dstTop, float dstRight, float dstBottom) {
        if (srcRight <= srcLeft || srcBottom <= srcTop || dstRight <= dstLeft || dstBottom <= dstTop) {
            return;
        }
        sourceSlice.set(srcLeft, srcTop, srcRight, srcBottom);
        destination.set(dstLeft, dstTop, dstRight, dstBottom);
        canvas.drawBitmap(bitmap, sourceSlice, destination, bitmapPaint);
    }

    private void drawSoftwarePathShadow(
            Canvas canvas, Path path, RectF bounds, int color, float offsetX, float offsetY, float blurRadius) {
        int blurExtent = Math.max(1, (int) Math.ceil(blurRadius * density));
        long bitmapWidth = Math.max(1, (int) Math.ceil(bounds.width() * density)) + (long) blurExtent * 2L;
        long bitmapHeight = Math.max(1, (int) Math.ceil(bounds.height() * density)) + (long) blurExtent * 2L;
        if (bitmapWidth > Integer.MAX_VALUE || bitmapHeight > Integer.MAX_VALUE
                || bitmapWidth * bitmapHeight > cacheBytes) {
            return;
        }

        PathShadowKey key = new PathShadowKey(
                path, (int) bitmapWidth, (int) bitmapHeight, blurExtent, Float.floatToIntBits(blurRadius));
        Bitmap bitmap = cache.get(key);
        if (bitmap == null) {
            try {
                bitmap = createPathShadowBitmap(path, bounds, key);
            } catch (OutOfMemoryError ignored) {
                return;
            }
            cache.put(key, bitmap);
        }

        destination.set(bounds.left + offsetX - blurRadius, bounds.top + offsetY - blurRadius,
                bounds.right + offsetX + blurRadius, bounds.bottom + offsetY + blurRadius);
        bitmapPaint.setColor(color);
        canvas.drawBitmap(bitmap, null, destination, bitmapPaint);
    }

    private Bitmap createShadowBitmap(ShadowKey key) {
        int bitmapWidth = key.casterWidth + key.blurExtent * 2;
        int bitmapHeight = key.casterHeight + key.blurExtent * 2;
        Bitmap bitmap = Bitmap.createBitmap(bitmapWidth, bitmapHeight, Bitmap.Config.ALPHA_8);
        Canvas canvas = new Canvas(bitmap);
        bitmapCaster.set(
                key.blurExtent, key.blurExtent, key.blurExtent + key.casterWidth, key.blurExtent + key.casterHeight);

        shadowPaint.setColor(0xFF000000);
        shadowPaint.setMaskFilter(new BlurMaskFilter(key.standardDeviation, BlurMaskFilter.Blur.NORMAL));
        canvas.drawRoundRect(bitmapCaster, key.cornerRadius, key.cornerRadius, shadowPaint);
        shadowPaint.setMaskFilter(null);
        return bitmap;
    }

    private Bitmap createPathShadowBitmap(Path path, RectF bounds, PathShadowKey key) {
        float blurRadius = Float.intBitsToFloat(key.blurRadiusBits);
        Bitmap bitmap = Bitmap.createBitmap(key.bitmapWidth, key.bitmapHeight, Bitmap.Config.ALPHA_8);
        Canvas canvas = new Canvas(bitmap);
        canvas.scale(density, density);
        canvas.translate(-bounds.left + blurRadius, -bounds.top + blurRadius);

        shadowPaint.setColor(0xFF000000);
        shadowPaint.setMaskFilter(new BlurMaskFilter(blurRadius / 3.0F, BlurMaskFilter.Blur.NORMAL));
        canvas.drawPath(path, shadowPaint);
        shadowPaint.setMaskFilter(null);
        return bitmap;
    }

    private static final class ShadowKey {
        final int casterWidth;
        final int casterHeight;
        final int cornerRadius;
        final int blurExtent;
        final int standardDeviation;

        ShadowKey(int casterWidth, int casterHeight, int cornerRadius, int blurExtent, int standardDeviation) {
            this.casterWidth = casterWidth;
            this.casterHeight = casterHeight;
            this.cornerRadius = cornerRadius;
            this.blurExtent = blurExtent;
            this.standardDeviation = standardDeviation;
        }

        @Override
        public boolean equals(Object other) {
            if (this == other) {
                return true;
            }
            if (!(other instanceof ShadowKey)) {
                return false;
            }
            ShadowKey key = (ShadowKey) other;
            return casterWidth == key.casterWidth && casterHeight == key.casterHeight
                    && cornerRadius == key.cornerRadius && blurExtent == key.blurExtent
                    && standardDeviation == key.standardDeviation;
        }

        @Override
        public int hashCode() {
            int result = casterWidth;
            result = 31 * result + casterHeight;
            result = 31 * result + cornerRadius;
            result = 31 * result + blurExtent;
            return 31 * result + standardDeviation;
        }
    }

    private static final class PathShadowKey {
        final Path path;
        final int bitmapWidth;
        final int bitmapHeight;
        final int blurExtent;
        final int blurRadiusBits;

        PathShadowKey(Path path, int bitmapWidth, int bitmapHeight, int blurExtent, int blurRadiusBits) {
            this.path = path;
            this.bitmapWidth = bitmapWidth;
            this.bitmapHeight = bitmapHeight;
            this.blurExtent = blurExtent;
            this.blurRadiusBits = blurRadiusBits;
        }

        @Override
        public boolean equals(Object other) {
            if (this == other) {
                return true;
            }
            if (!(other instanceof PathShadowKey)) {
                return false;
            }
            PathShadowKey key = (PathShadowKey) other;
            return path == key.path && bitmapWidth == key.bitmapWidth && bitmapHeight == key.bitmapHeight
                    && blurExtent == key.blurExtent && blurRadiusBits == key.blurRadiusBits;
        }

        @Override
        public int hashCode() {
            int result = System.identityHashCode(path);
            result = 31 * result + bitmapWidth;
            result = 31 * result + bitmapHeight;
            result = 31 * result + blurExtent;
            return 31 * result + blurRadiusBits;
        }
    }
}
