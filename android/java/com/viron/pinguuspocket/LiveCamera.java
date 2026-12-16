package com.viron.pinguuspocket;

import android.content.Context;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Range;
import android.view.Surface;
import java.util.Collections;

// The phone's camera, live, small (320x240 YUV), for the LIVE CAMERA pad. Each
// frame goes to the C++ side (nativeCamFrame), which turns it into a picture.
final class LiveCamera {
    private final PocketActivity act;
    private HandlerThread thread;
    private Handler h;
    private CameraDevice dev;
    private CameraCaptureSession session;
    private ImageReader reader;
    boolean front = false;
    private boolean wanted = false;
    private long lastFrame = 0;

    LiveCamera(PocketActivity a) { act = a; }

    void start(boolean useFront) { front = useFront; wanted = true; open(); }
    void stop() { wanted = false; close(); }
    void pause() { close(); }
    void resume() { if (wanted) open(); }

    private void open() {
        close();
        try {
            CameraManager cm = (CameraManager) act.getSystemService(Context.CAMERA_SERVICE);
            String id = null; int sensor = 90;
            for (String c : cm.getCameraIdList()) {
                CameraCharacteristics ch = cm.getCameraCharacteristics(c);
                Integer f = ch.get(CameraCharacteristics.LENS_FACING);
                if (f != null && f == (front ? CameraCharacteristics.LENS_FACING_FRONT : CameraCharacteristics.LENS_FACING_BACK)) { id = c; Integer so = ch.get(CameraCharacteristics.SENSOR_ORIENTATION); sensor = so == null ? 90 : so; break; }
            }
            if (id == null) { String[] all = cm.getCameraIdList(); if (all.length == 0) { act.toast("No camera"); return; } id = all[0]; }
            final int sensorDeg = sensor;
            thread = new HandlerThread("pocket-cam"); thread.start();
            h = new Handler(thread.getLooper());
            reader = ImageReader.newInstance(320, 240, ImageFormat.YUV_420_888, 3);
            reader.setOnImageAvailableListener(r -> {
                Image im = null;
                try {
                    im = r.acquireLatestImage();
                    if (im == null) return;
                    long now = System.nanoTime();
                    if (now - lastFrame < 45_000_000L) return;   // ~20 frames a second is plenty
                    lastFrame = now;
                    Image.Plane[] p = im.getPlanes();
                    int rot = act.displayRotation();
                    int deg = front ? (sensorDeg + rot) % 360 : (sensorDeg - rot + 360) % 360;
                    PocketActivity.nativeCamFrame(p[0].getBuffer(), p[1].getBuffer(), p[2].getBuffer(), im.getWidth(), im.getHeight(),
                        p[0].getRowStride(), p[1].getRowStride(), p[1].getPixelStride(), deg, front);
                } catch (Throwable t) { }
                finally { if (im != null) im.close(); }
            }, h);
            cm.openCamera(id, new CameraDevice.StateCallback() {
                @Override public void onOpened(CameraDevice d) {
                    dev = d;
                    try {
                        Surface s = reader.getSurface();
                        d.createCaptureSession(Collections.singletonList(s), new CameraCaptureSession.StateCallback() {
                            @Override public void onConfigured(CameraCaptureSession cs) {
                                session = cs;
                                try {
                                    CaptureRequest.Builder b = d.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
                                    b.addTarget(s);
                                    b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, new Range<>(15, 30));
                                    cs.setRepeatingRequest(b.build(), null, h);
                                } catch (Exception e) { }
                            }
                            @Override public void onConfigureFailed(CameraCaptureSession cs) { act.toast("The camera did not start"); }
                        }, h);
                    } catch (Exception e) { act.toast("The camera did not start"); }
                }
                @Override public void onDisconnected(CameraDevice d) { d.close(); dev = null; }
                @Override public void onError(CameraDevice d, int e) { d.close(); dev = null; }
            }, h);
        } catch (SecurityException e) { act.toast("The camera permission is needed"); }
        catch (Exception e) { act.toast("The camera did not start"); }
    }

    private void close() {
        try { if (session != null) session.close(); } catch (Exception e) { }
        try { if (dev != null) dev.close(); } catch (Exception e) { }
        try { if (reader != null) reader.close(); } catch (Exception e) { }
        session = null; dev = null; reader = null;
        if (thread != null) { thread.quitSafely(); thread = null; h = null; }
    }
}
