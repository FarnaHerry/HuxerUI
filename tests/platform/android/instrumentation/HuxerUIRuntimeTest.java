package org.huxerui;

import android.app.Activity;
import android.app.Instrumentation;
import android.os.Bundle;
import android.os.Build;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.text.Layout;
import android.text.TextPaint;

import java.lang.reflect.Method;

/** Android-runtime regression checks; host checks require the matching native HuxerUI library. */
public final class HuxerUIRuntimeTest extends Instrumentation {
    static {
        System.loadLibrary("huxerui");
    }

    @Override
    public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        start();
    }

    @Override
    public void onStart() {
        assertions = 0;
        Bundle status = new Bundle();
        status.putString("class", getClass().getName());
        status.putString("test", "androidRuntime");
        status.putInt("numtests", 1);
        status.putInt("current", 1);
        sendStatus(1, status);
        Bundle result = new Bundle();
        try {
            verifyHostFocusHighlight();
            verifyBackdropCanvases();
            verifyShadowRendererAndTranslate();
            verifyRenderNodeCache();
            verifyGradientBrushes();
            verifyGeometry();
            int notificationAssertions = HuxerUILocalNotificationTest.verify(getTargetContext());
            int systemTaskAssertions = HuxerUISystemTasksTest.verify(this);
            sendStatus(0, status);
            result.putString("stream",
                    "HuxerUI Android runtime: " + (assertions + notificationAssertions + systemTaskAssertions)
                            + " assertions passed\n");
        } catch (Throwable error) {
            String stack = android.util.Log.getStackTraceString(error);
            status.putString("stack", stack);
            sendStatus(-2, status);
            result.putString("stream", stack);
        }
        finish(Activity.RESULT_OK, result);
    }

    private static int assertions;

    private void verifyHostFocusHighlight() {
        final Throwable[] failure = new Throwable[1];
        runOnMainSync(() -> {
            try {
                HuxerUIView host = new HuxerUIView(getTargetContext());
                check(host.isFocusable(), "The host must remain focusable for keyboard input");
                check(host.isFocusableInTouchMode(), "The host must remain focusable in touch mode for IME input");
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    check(!host.getDefaultFocusHighlightEnabled(),
                            "Android default focus highlighting must not cover the HuxerUI host");
                }
            } catch (Throwable error) {
                // Report main-thread setup and assertion failures through the instrumentation result.
                failure[0] = error;
            }
        });
        if (failure[0] != null) {
            throw new AssertionError("HuxerUI host focus regression failed", failure[0]);
        }
    }

    private static void check(boolean value, String message) {
        ++assertions;
        if (!value) {
            throw new AssertionError(message);
        }
    }

    private static Method hostMethod(String name, Class<?>... parameters) throws Exception {
        Method method = HuxerUIView.class.getDeclaredMethod(name, parameters);
        method.setAccessible(true);
        return method;
    }

    private void verifyGradientBrushes() {
        final Throwable[] failure = new Throwable[1];
        runOnMainSync(() -> {
            Bitmap target = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888);
            try {
                HuxerUIView host = new HuxerUIView(getTargetContext());
                Method draw = hostMethod("drawBrushRect", Canvas.class, float.class, float.class, float.class,
                        float.class, int.class, int.class, float[].class, float[].class, int[].class, float.class);
                Canvas canvas = new Canvas(target);
                float[] geometry = {0.0F, 0.0F, 1.0F, 0.0F, 8.0F, 0.0F, 0.0F, 8.0F, 0.0F, 0.0F};
                float[] stops = {0.0F, 1.0F};
                draw.invoke(host, canvas, 0.0F, 0.0F, 8.0F, 8.0F, 2, 0, geometry, stops,
                        new int[] {0xFFFF0000, 0xFF0000FF}, 0.0F);
                check((target.getPixel(4, 4) >>> 24) == 255, "Gradient alpha comes from its stops");
                check(((target.getPixel(0, 4) >>> 16) & 255) > (target.getPixel(0, 4) & 255),
                        "Linear gradient retains its starting color");
                check((target.getPixel(7, 4) & 255) > ((target.getPixel(7, 4) >>> 16) & 255),
                        "Linear gradient retains its ending color");
                target.eraseColor(0);
                geometry[0] = 0.5F;
                geometry[1] = 0.5F;
                geometry[2] = 0.5F;
                geometry[3] = 0.5F;
                draw.invoke(host, canvas, 0.0F, 0.0F, 8.0F, 8.0F, 3, 0, geometry, stops,
                        new int[] {0x40FF0000, 0x400000FF}, 0.0F);
                check((target.getPixel(4, 4) >>> 24) == 64, "Radial gradient preserves translucent stop alpha");
            } catch (Throwable error) {
                failure[0] = error;
            } finally {
                target.recycle();
            }
        });
        if (failure[0] != null) {
            throw new AssertionError("Android gradient brush checks failed", failure[0]);
        }
    }

    private void verifyBackdropCanvases() {
        final Throwable[] failure = new Throwable[1];
        runOnMainSync(() -> {
            Bitmap target = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
            HuxerUIView host = new HuxerUIView(getTargetContext());
            host.layout(0, 0, 16, 16);
            try {
                Method begin = hostMethod("beginBackdropCanvas", Canvas.class, int.class);
                Method finish = hostMethod("finishBackdropCanvas", Canvas.class, Canvas.class, float.class);
                Method capture = hostMethod("backdropPixels", Canvas.class, int.class, int.class, int.class, int.class);
                Method makeBitmap = hostMethod("makeBackdropBitmap", int.class, int.class, java.nio.ByteBuffer.class);
                Method drawBitmap = hostMethod("drawBackdropBitmap", Canvas.class, Bitmap.class, float.class, float.class);

                Canvas parent = new Canvas(target);
                Canvas root = (Canvas) begin.invoke(host, parent, 1);
                java.nio.ByteBuffer full = (java.nio.ByteBuffer) capture.invoke(host, root, 0, 0, 16, 16);
                check(full != null && full.remaining() == 16 * 16 * 4,
                        "Full backdrop capture returns tightly packed RGBA bytes");
                check((full.get(0) & 0xFF) == 0xF7 && (full.get(1) & 0xFF) == 0xF8 && (full.get(2) & 0xFF) == 0xFA
                                && (full.get(3) & 0xFF) == 0xFF,
                        "Backdrop capture starts with the opaque background color");

                // Write a red region at [4..8, 4..8] and verify tight local region capture reads only that crop.
                java.nio.ByteBuffer patch = java.nio.ByteBuffer.allocateDirect(4 * 4 * 4);
                for (int i = 0; i < 16; ++i) {
                    patch.put((byte) 0xFF).put((byte) 0x00).put((byte) 0x00).put((byte) 0xFF);
                }
                patch.rewind();
                Bitmap filtered = (Bitmap) makeBitmap.invoke(host, 4, 4, patch);
                drawBitmap.invoke(host, root, filtered, 4.0F, 4.0F);

                java.nio.ByteBuffer crop = (java.nio.ByteBuffer) capture.invoke(host, root, 4, 4, 4, 4);
                check(crop != null && crop.remaining() == 4 * 4 * 4,
                        "Local backdrop capture allocates only the requested crop");
                check((crop.get(0) & 0xFF) == 0xFF && (crop.get(1) & 0xFF) == 0x00 && (crop.get(2) & 0xFF) == 0x00
                                && (crop.get(3) & 0xFF) == 0xFF,
                        "Local backdrop capture preserves written pixel values");
                java.nio.ByteBuffer outside = (java.nio.ByteBuffer) capture.invoke(host, root, 0, 0, 2, 2);
                check(outside != null && (outside.get(0) & 0xFF) == 0xF7 && (outside.get(3) & 0xFF) == 0xFF,
                        "Writing a cropped backdrop leaves surrounding pixels intact");

                // Nested opacity group starts transparent and returns its pooled canvas synchronously on finish.
                Canvas group = (Canvas) begin.invoke(host, root, 0);
                java.nio.ByteBuffer groupPixels = (java.nio.ByteBuffer) capture.invoke(host, group, 0, 0, 4, 4);
                check(groupPixels != null && groupPixels.get(3) == 0,
                        "Opacity group backdrop capture starts transparent");
                finish.invoke(host, root, group, 0.5F);
                finish.invoke(host, parent, root, 1.0F);

                // Reusing a pooled canvas on the next frame clears previous frame output cleanly.
                hostMethod("recycleInFlightBackdropCanvases").invoke(host);
                Canvas next = (Canvas) begin.invoke(host, parent, 1);
                java.nio.ByteBuffer nextCrop = (java.nio.ByteBuffer) capture.invoke(host, next, 4, 4, 4, 4);
                check(nextCrop != null && (nextCrop.get(0) & 0xFF) == 0xF7 && (nextCrop.get(1) & 0xFF) == 0xF8
                                && (nextCrop.get(2) & 0xFF) == 0xFA,
                        "Pooled backdrop canvas resets pixels between frames");
                finish.invoke(host, parent, next, 1.0F);
            } catch (Throwable error) {
                failure[0] = error;
            } finally {
                try {
                    hostMethod("clearBackdropFallbackPools").invoke(host);
                } catch (Throwable error) {
                    if (failure[0] == null) failure[0] = error;
                }
                target.recycle();
            }
        });
        if (failure[0] != null) {
            throw new AssertionError("Android backdrop Canvas checks failed", failure[0]);
        }
    }

    private void verifyShadowRendererAndTranslate() {
        final Throwable[] failure = new Throwable[1];
        runOnMainSync(() -> {
            Bitmap target = Bitmap.createBitmap(260, 140, Bitmap.Config.ARGB_8888);
            try {
                HuxerUIShadowRenderer shadows = new HuxerUIShadowRenderer(1.0F);
                Canvas canvas = new Canvas(target);

                // Large caster uses the 8-slice minimal ALPHA_8 mask and excludes the caster interior.
                shadows.draw(canvas, 30.0F, 30.0F, 200.0F, 80.0F, 0xFF000000, 12.0F, 12.0F);
                check((target.getPixel(130, 70) >>> 24) == 0,
                        "8-slice rect shadow must exclude the caster interior");
                check((target.getPixel(26, 70) >>> 24) > 0,
                        "8-slice rect shadow must illuminate outside the left caster edge");
                check((target.getPixel(130, 26) >>> 24) > 0,
                        "8-slice rect shadow must illuminate outside the top caster edge");
                check((target.getPixel(234, 70) >>> 24) > 0,
                        "8-slice rect shadow must illuminate outside the right caster edge");
                check((target.getPixel(130, 114) >>> 24) > 0,
                        "8-slice rect shadow must illuminate outside the bottom caster edge");
                check((target.getPixel(0, 0) >>> 24) == 0,
                        "8-slice rect shadow must stay zero far outside blur radius");

                // Small caster falls back to exact-size cached ALPHA_8 mask and also excludes its interior.
                target.eraseColor(0);
                shadows.draw(canvas, 40.0F, 40.0F, 24.0F, 24.0F, 0xFF000000, 8.0F, 6.0F);
                check((target.getPixel(52, 52) >>> 24) == 0,
                        "Small cached rect shadow must exclude the caster interior");
                check((target.getPixel(37, 52) >>> 24) > 0,
                        "Small cached rect shadow must illuminate outside the caster edge");
                shadows.clear();

                // pushTranslate shifts subsequent primitives cleanly without allocating a Matrix transform.
                target.eraseColor(0);
                HuxerUIView host = new HuxerUIView(getTargetContext());
                hostMethod("pushTranslate", Canvas.class, float.class, float.class).invoke(host, canvas, 10.0F, 20.0F);
                hostMethod("drawCircle", Canvas.class, float.class, float.class, float.class, int.class)
                        .invoke(host, canvas, 4.0F, 4.0F, 3.0F, 0xFF00FF00);
                hostMethod("popTransform", Canvas.class).invoke(host, canvas);
                check(target.getPixel(14, 24) == 0xFF00FF00, "pushTranslate offsets drawn geometry accurately");
                check(target.getPixel(4, 4) == 0, "pushTranslate leaves the untranslated origin empty");
            } catch (Throwable error) {
                failure[0] = error;
            } finally {
                target.recycle();
            }
        });
        if (failure[0] != null) {
            throw new AssertionError("Android shadow and translate checks failed", failure[0]);
        }
    }

    private void verifyRenderNodeCache() {
        final Throwable[] failure = new Throwable[1];
        runOnMainSync(() -> {
            Bitmap softwareTarget = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
            try {
                HuxerUIView host = new HuxerUIView(getTargetContext());
                Method generation = hostMethod("renderNodeCacheGeneration", Canvas.class);
                Canvas softwareCanvas = new Canvas(softwareTarget);
                check(((Integer) generation.invoke(host, softwareCanvas)) == 0,
                        "Software canvases must disable RenderNode display-list caching");

                if (Build.VERSION.SDK_INT >= 29) {
                    android.graphics.RenderNode parentNode = new android.graphics.RenderNode("test-parent");
                    parentNode.setClipToBounds(false);
                    parentNode.setPosition(0, 0, 64, 64);
                    Canvas hwCanvas = parentNode.beginRecording();
                    try {
                        int gen1 = (Integer) generation.invoke(host, hwCanvas);
                        check(gen1 > 0, "Hardware canvas on API 29+ enables RenderNode caching");

                        Method beginNode = hostMethod("beginCachedRenderNode", long.class);
                        Method endNode = hostMethod("endCachedRenderNode", Canvas.class, long.class, boolean.class);
                        Method drawNode = hostMethod("drawCachedRenderNode", Canvas.class, long.class);
                        Method evictNode = hostMethod("evictCachedRenderNode", long.class);

                        // Nested subtree + leaf drawing recording must balance its recording stack.
                        Canvas subtreeCanvas = (Canvas) beginNode.invoke(host, 100L);
                        check(subtreeCanvas != null && subtreeCanvas.isHardwareAccelerated(),
                                "Cached subtree recording yields a hardware RecordingCanvas");
                        Canvas leafCanvas = (Canvas) beginNode.invoke(host, 101L);
                        check(leafCanvas != null && leafCanvas.isHardwareAccelerated(),
                                "Nested leaf recording yields a hardware RecordingCanvas");
                        hostMethod("drawCircle", Canvas.class, float.class, float.class, float.class, int.class)
                                .invoke(host, leafCanvas, 8.0F, 8.0F, 4.0F, 0xFFFF0000);
                        endNode.invoke(host, subtreeCanvas, 101L, true);
                        endNode.invoke(host, hwCanvas, 100L, true);

                        check((Boolean) drawNode.invoke(host, hwCanvas, 100L),
                                "Recorded subtree RenderNode replays on cache hit");
                        check((Boolean) drawNode.invoke(host, hwCanvas, 101L),
                                "Recorded leaf RenderNode replays on cache hit");

                        evictNode.invoke(host, 101L);
                        check(!(Boolean) drawNode.invoke(host, hwCanvas, 101L),
                                "Evicting a RenderNode removes it from the cache");

                        hostMethod("clearRenderNodeCache").invoke(host);
                        int gen2 = (Integer) generation.invoke(host, hwCanvas);
                        check(gen2 != gen1, "Clearing RenderNode cache advances its generation");
                        check(!(Boolean) drawNode.invoke(host, hwCanvas, 100L),
                                "Clearing RenderNode cache invalidates previously cached nodes");
                    } finally {
                        parentNode.endRecording();
                        parentNode.discardDisplayList();
                    }
                }
            } catch (Throwable error) {
                failure[0] = error;
            } finally {
                softwareTarget.recycle();
            }
        });
        if (failure[0] != null) {
            throw new AssertionError("Android RenderNode cache checks failed", failure[0]);
        }
    }

    private static HuxerUITextLayout layout(String text, float width, Layout.Alignment alignment, boolean wrap,
                                            int direction) {
        Typeface typeface = Typeface.MONOSPACE;
        TextPaint paint = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        paint.setTypeface(typeface);
        paint.setTextSize(20.25F);
        return new HuxerUITextLayout(text, paint, width, alignment, wrap, direction);
    }

    private static float[] caret(HuxerUITextLayout layout, int offset, boolean upstream) throws Exception {
        Method method = HuxerUITextLayout.class.getDeclaredMethod("caret", long.class, boolean.class);
        method.setAccessible(true);
        return (float[]) method.invoke(layout, (long) offset, upstream);
    }

    private static long hit(HuxerUITextLayout layout, float[] caret) throws Exception {
        Method method = HuxerUITextLayout.class.getDeclaredMethod("hitTest", float.class, float.class);
        method.setAccessible(true);
        return (long) method.invoke(layout, caret[0], caret[1] + caret[3] * 0.5F);
    }

    private static float[] range(HuxerUITextLayout layout, int start, int end) throws Exception {
        Method method = HuxerUITextLayout.class.getDeclaredMethod("range", long.class, long.class);
        method.setAccessible(true);
        return (float[]) method.invoke(layout, (long) start, (long) end);
    }

    private static void verifyGeometry() throws Exception {
        for (int direction : new int[] {1, 2}) {
            String text = direction == 1 ? "abcdefghijklm" : "אבגדהוזחטיכלמ";
            for (Layout.Alignment alignment :
                 new Layout.Alignment[] {Layout.Alignment.ALIGN_NORMAL, Layout.Alignment.ALIGN_CENTER,
                                         Layout.Alignment.ALIGN_OPPOSITE}) {
                HuxerUITextLayout layout = layout(text, 62.0F, alignment, true, direction);
                int boundary = 1;
                while (boundary < text.length() && caret(layout, boundary, false)[1] == caret(layout, 0, false)[1]) {
                    ++boundary;
                }
                check(boundary < text.length(), "Expected automatic wrapping");
                float[] before = caret(layout, boundary, true);
                float[] after = caret(layout, boundary, false);
                check(before[1] < after[1], "Upstream must stay on the preceding visual line");
                long encoded = hit(layout, before);
                check(encoded == -(long) boundary - 1L,
                      "Soft-wrap hit must preserve upstream affinity: " + direction + " / " + boundary + " / " + encoded
                              + " / " + before[0]);
            }
        }
        for (String separator : new String[] {"\n", "\r\n"}) {
            HuxerUITextLayout layout =
                    layout("abc" + separator + "xyz", 200.0F, Layout.Alignment.ALIGN_NORMAL, true, 1);
            int offset = 3 + separator.length();
            float[] before = caret(layout, offset, true);
            float[] after = caret(layout, offset, false);
            check(before[0] == after[0] && before[1] == after[1], "Hard breaks must not move the caret backwards");
        }
        String bidi = "abc אבג xyz";
        for (Layout.Alignment alignment : new Layout.Alignment[] {
                     Layout.Alignment.ALIGN_NORMAL, Layout.Alignment.ALIGN_CENTER, Layout.Alignment.ALIGN_OPPOSITE}) {
            HuxerUITextLayout layout = layout(bidi, 300.0F, alignment, false, 1);
            for (int offset = 0; offset <= bidi.length(); ++offset) {
                for (boolean upstream : new boolean[] {false, true}) {
                    float[] position = caret(layout, offset, upstream);
                    long encoded = hit(layout, position);
                    float[] resolved = caret(layout, (int) (encoded < 0 ? -encoded - 1 : encoded), encoded < 0);
                    check(Math.abs(position[0] - resolved[0]) < 0.1F && position[1] == resolved[1],
                          "Bidi caret geometry must round-trip at offset " + offset + " / " + alignment);
                }
            }
            check(range(layout, 2, 5).length >= 8, "Disjoint bidi selection fragments must remain separate");
        }
        HuxerUITextLayout emoji = layout("a\u0301👩‍💻b", 300.0F, Layout.Alignment.ALIGN_NORMAL, false, 1);
        float[] selected = range(emoji, 2, 7);
        check(selected.length >= 4 && selected[2] > 0.0F, "Emoji selection must retain nonempty geometry");
        HuxerUITextLayout fractional = layout("abc", 300.0F, Layout.Alignment.ALIGN_NORMAL, false, 1);
        float[] fragment = range(fractional, 0, 1);
        float[] leading = caret(fractional, 0, false);
        float[] trailing = caret(fractional, 1, true);
        check(fragment.length == 4 && Math.abs(fragment[0] - leading[0]) <= 1.0F / 64.0F
                      && Math.abs(fragment[0] + fragment[2] - trailing[0]) <= 1.0F / 64.0F,
              "Region conversion must preserve subpixel selection edges");
        StringBuilder longText = new StringBuilder();
        for (int line = 0; line < 1000; ++line) {
            longText.append("abc\n");
        }
        HuxerUITextLayout longLayout = layout(longText.toString(), 300.0F, Layout.Alignment.ALIGN_NORMAL, false, 1);
        float[] tail = range(longLayout, longText.length() - 4, longText.length() - 1);
        check(tail.length >= 4 && tail[1] > 10000.0F, "Selection must preserve the origin of distant lines");
    }
}
