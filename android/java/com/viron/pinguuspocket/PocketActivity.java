package com.viron.pinguuspocket;

import android.Manifest;
import android.app.NativeActivity;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.media.MediaRecorder;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.view.Surface;
import java.nio.ByteBuffer;
import android.net.Uri;
import android.os.Bundle;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.view.View;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;

// The native app (raylib) runs inside this activity. Java only does what the
// C++ side cannot: the file picker, the camera, the microphone, saving /
// sharing the video, files shared from other apps, vibration, MIDI (MidiHub),
// the live camera pad (LiveCamera) and grabbing another app (GrabService).
public class PocketActivity extends NativeActivity {
    static { System.loadLibrary("pinguuspocket"); }
    public static native void nativePicked(String path);
    public static native void nativeMic(int state);   // 1 recording, 0 stopped
    public static native void nativeMidi(int on, int note, int vel);
    public static native void nativeMidiBytes(byte[] b, int off, int n);
    public static native void nativeMidiName(String name);   // "" = no MIDI device
    public static native void nativeCamFrame(ByteBuffer y, ByteBuffer u, ByteBuffer v, int w, int h, int yStride, int uvStride, int uvPixel, int rotation, boolean mirror);
    public static native void nativeGrab(int state);
    public static native void nativeClip(String text);   // PASTE LINK: the clipboard's text
    public static native void nativeShareText(String text);   // Share -> Pocket of a link (YouTube)         // 1 grabbing another app, 0 done
    public static native void nativeToast(String s);
    private static final int PICK = 7, CAMERA = 8, SAVE_AS = 9, MIC_PERMISSION = 10, PICTURE = 11, PHOTO = 12,
        GRAB = 13, GRAB_PERMS = 14, CAM_PERMISSION = 15, BT_PERMS = 16;
    private MidiHub midi;
    private LiveCamera cam;
    private Vibrator vib;
    private boolean camFront = false;
    private Uri pendingPhoto;
    private String pendingSave;
    private MediaRecorder recorder;
    private File micFile;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        hideBars();
        midi = new MidiHub(this);
        midi.start();
        cam = new LiveCamera(this);
        handleIncoming(getIntent());
    }
    @Override protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        setIntent(i);
        handleIncoming(i);
    }
    @Override protected void onPause() { super.onPause(); if (cam != null) cam.pause(); }
    @Override protected void onResume() { super.onResume(); if (cam != null) cam.resume(); }

    // ---- "Share -> Pinguus Pocket" from the gallery, WhatsApp, Files...; the grab notification
    private void handleIncoming(Intent i) {
        if (i == null) return;
        if (GrabService.STOP.equals(i.getAction())) { stopGrab(); return; }
        final ArrayList<Uri> uris = new ArrayList<>();
        if (Intent.ACTION_SEND.equals(i.getAction())) { Uri u = i.getParcelableExtra(Intent.EXTRA_STREAM); if (u != null) uris.add(u); }
        else if (Intent.ACTION_SEND_MULTIPLE.equals(i.getAction())) { ArrayList<Uri> l = i.getParcelableArrayListExtra(Intent.EXTRA_STREAM); if (l != null) uris.addAll(l); }
        if (uris.isEmpty() && Intent.ACTION_SEND.equals(i.getAction())) {   // a shared link (the YouTube app's SHARE)
            String t = i.getStringExtra(Intent.EXTRA_TEXT);
            if (t != null && (t.contains("youtu.be/") || t.contains("youtube.com/"))) { i.setAction(Intent.ACTION_MAIN); nativeShareText(t); }
            return;
        }
        if (uris.isEmpty()) return;
        i.setAction(Intent.ACTION_MAIN);   // not twice (turning the phone)
        copyIn(uris, false);
        toast(uris.size() == 1 ? "Into a pad!" : uris.size() + " clips into the pads!");
    }
    private void copyIn(final ArrayList<Uri> uris, final boolean camVideo) {
        new Thread(() -> {
            File dir = new File(getFilesDir(), "media");
            dir.mkdirs();
            for (Uri u : uris) {
                try {
                    String name = camVideo ? "camera.mp4" : displayName(u);
                    File out = new File(dir, System.currentTimeMillis() + "_" + name.replaceAll("[^A-Za-z0-9._-]", "_"));
                    try (InputStream in = getContentResolver().openInputStream(u); OutputStream os = new FileOutputStream(out)) { copy(in, os); }
                    nativePicked(out.getAbsolutePath());
                } catch (Exception e) { android.util.Log.w("PinguusPocket", "copyIn " + u, e); toast("Could not read that file"); }
            }
        }).start();
    }

    // ---- a short buzz on every hit
    public void vibrate(String ms) {
        try {
            if (vib == null) vib = Build.VERSION.SDK_INT >= 31 ? ((VibratorManager) getSystemService(VIBRATOR_MANAGER_SERVICE)).getDefaultVibrator() : (Vibrator) getSystemService(VIBRATOR_SERVICE);
            int t = Math.max(5, Math.min(60, Integer.parseInt(ms.trim())));
            vib.vibrate(VibrationEffect.createOneShot(t, Math.min(255, 60 + t * 6)));
        } catch (Throwable e) { }
    }

    // ---- the live camera pad
    int displayRotation() {
        int r = getWindowManager().getDefaultDisplay().getRotation();
        return r == Surface.ROTATION_90 ? 90 : r == Surface.ROTATION_180 ? 180 : r == Surface.ROTATION_270 ? 270 : 0;
    }
    public void startCamera(String which) {
        camFront = "front".equals(which);
        runOnUiThread(() -> {
            if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) { requestPermissions(new String[] { Manifest.permission.CAMERA }, CAM_PERMISSION); return; }
            cam.start(camFront);
        });
    }
    public void stopCamera() { runOnUiThread(() -> cam.stop()); }

    // ---- MIDI out (the C++ side sends clock, start / stop and the K.O. II SysEx)
    public boolean midiSend(byte[] b) { return midi != null && midi.send(b); }

    // ---- MIDI over Bluetooth
    public void findBluetoothMidi() {
        runOnUiThread(() -> {
            String[] need = Build.VERSION.SDK_INT >= 31 ? new String[] { Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT } : new String[] { Manifest.permission.ACCESS_FINE_LOCATION };
            for (String p : need) if (checkSelfPermission(p) != PackageManager.PERMISSION_GRANTED) { requestPermissions(need, BT_PERMS); return; }
            midi.findBluetooth();
        });
    }

    // ---- GRAB ANOTHER APP: the screen and the sound of the other apps
    public void grabApp() {
        runOnUiThread(() -> {
            if (Build.VERSION.SDK_INT < 29) { toast("Grabbing another app needs Android 10"); return; }
            ArrayList<String> need = new ArrayList<>();
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) need.add(Manifest.permission.RECORD_AUDIO);
            if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) need.add(Manifest.permission.POST_NOTIFICATIONS);
            if (!need.isEmpty()) { requestPermissions(need.toArray(new String[0]), GRAB_PERMS); return; }
            MediaProjectionManager pm = (MediaProjectionManager) getSystemService(MEDIA_PROJECTION_SERVICE);
            try { startActivityForResult(pm.createScreenCaptureIntent(), GRAB); } catch (Exception e) { toast("This phone cannot grab the screen"); }
        });
    }
    // YOUTUBE: the screen grab first, then the video opens (the YouTube app or the browser)
    private String pendingYT = null;
    public void grabYouTube(String url) { pendingYT = url; grabApp(); }
    public void pasteClip() {
        runOnUiThread(() -> {
            String t = "";
            try {
                android.content.ClipboardManager cm = (android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
                if (cm != null && cm.hasPrimaryClip() && cm.getPrimaryClip().getItemCount() > 0) { CharSequence c = cm.getPrimaryClip().getItemAt(0).coerceToText(this); if (c != null) t = c.toString(); }
            } catch (Exception e) { }
            nativeClip(t);
        });
    }
    // the net, for RANDOM (called from a C++ worker thread): a download into a file, at most maxBytes
    public boolean httpGet(String url, String path, long maxBytes) {
        java.net.HttpURLConnection c = null;
        File out = new File(path);
        try {
            for (int hop = 0; hop < 6; hop++) {
                c = (java.net.HttpURLConnection) new java.net.URL(url).openConnection();
                c.setConnectTimeout(20000); c.setReadTimeout(20000); c.setInstanceFollowRedirects(false);
                c.setRequestProperty("User-Agent", "PinguusPocket/1.0");
                int code = c.getResponseCode();
                if (code >= 300 && code < 400) { String loc = c.getHeaderField("Location"); c.disconnect(); if (loc == null) return false; url = new java.net.URL(new java.net.URL(url), loc).toString(); continue; }
                if (code != 200) { c.disconnect(); return false; }
                long total = 0;
                try (InputStream in = c.getInputStream(); OutputStream os = new FileOutputStream(out)) {
                    byte[] b = new byte[65536]; int n;
                    while ((n = in.read(b)) > 0) { total += n; if (total > maxBytes) throw new java.io.IOException("too big"); os.write(b, 0, n); }
                }
                c.disconnect();
                return total > 0;
            }
        } catch (Exception e) { if (c != null) c.disconnect(); }
        out.delete();
        return false;
    }
    public void stopGrab() {
        if (GrabService.running != null) startService(new Intent(this, GrabService.class).setAction(GrabService.STOP));
    }
    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) hideBars();
    }
    private void hideBars() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }
    void toast(final String s) { runOnUiThread(() -> Toast.makeText(this, s, Toast.LENGTH_LONG).show()); }

    // ---- files: videos, GIFs, images or sounds
    public void pickMedia() {
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "video/*", "audio/*", "image/*" });
            i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
            try { startActivityForResult(i, PICK); } catch (Exception e) { toast("No file picker"); }
        });
    }
    // ---- the phone's camera app records a video
    public void captureVideo() {
        runOnUiThread(() -> {
            Intent i = new Intent(MediaStore.ACTION_VIDEO_CAPTURE);
            i.putExtra(MediaStore.EXTRA_DURATION_LIMIT, 60);
            try { startActivityForResult(i, CAMERA); } catch (Exception e) { toast("No camera app"); }
        });
    }

    // ---- a picture for a pad (its sound stays): an image, a GIF or a video
    public void pickPicture() {
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "image/*", "video/*" });
            try { startActivityForResult(i, PICTURE); } catch (Exception e) { toast("No file picker"); }
        });
    }
    // ---- the phone's camera app takes a photo (kept in Pictures/PinguusPocket)
    public void takePhoto() {
        runOnUiThread(() -> {
            try {
                ContentValues v = new ContentValues();
                v.put(MediaStore.Images.Media.DISPLAY_NAME, "PinguusPocket_" + System.currentTimeMillis() + ".jpg");
                v.put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg");
                v.put(MediaStore.Images.Media.RELATIVE_PATH, "Pictures/PinguusPocket");
                pendingPhoto = getContentResolver().insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, v);
                Intent i = new Intent(MediaStore.ACTION_IMAGE_CAPTURE);
                i.putExtra(MediaStore.EXTRA_OUTPUT, pendingPhoto);
                i.addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                startActivityForResult(i, PHOTO);
            } catch (Exception e) { toast("No camera app"); nativePicked(""); }
        });
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == GRAB) {
            String yt = pendingYT; pendingYT = null;
            if (res != RESULT_OK || data == null) { toast("Grab cancelled"); return; }
            Intent s = new Intent(this, GrabService.class).putExtra("code", res).putExtra("data", data);
            if (Build.VERSION.SDK_INT >= 26) startForegroundService(s); else startService(s);
            if (yt != null) {   // the video now, in Pocket's own player (its sound can always be recorded)
                startActivity(new Intent(this, YouTubeActivity.class).putExtra("url", yt));
            } else {
                toast("Grabbing! Open the other app and play it. Tap the notification to stop");
                moveTaskToBack(true);
            }
            return;
        }
        if (req == PHOTO) {
            final Uri u = pendingPhoto; pendingPhoto = null;
            if (res != RESULT_OK || u == null) { if (u != null) try { getContentResolver().delete(u, null, null); } catch (Exception e) { } nativePicked(""); return; }
            new Thread(() -> {
                try {
                    File dir = new File(getFilesDir(), "media"); dir.mkdirs();
                    File out = new File(dir, System.currentTimeMillis() + "_photo.jpg");
                    try (InputStream in = getContentResolver().openInputStream(u); OutputStream os = new FileOutputStream(out)) { copy(in, os); }
                    nativePicked(out.getAbsolutePath());
                } catch (Exception e) { toast("Could not read the photo"); nativePicked(""); }
            }).start();
            return;
        }
        if (res != RESULT_OK || data == null) { if (req == PICTURE) nativePicked(""); return; }
        if (req == SAVE_AS) { final Uri u = data.getData(); final String src = pendingSave; if (u != null && src != null) new Thread(() -> copyTo(src, u, "Saved")).start(); return; }
        if (req != PICK && req != CAMERA && req != PICTURE) return;
        final ArrayList<Uri> uris = new ArrayList<>();
        if (data.getClipData() != null) for (int k = 0; k < data.getClipData().getItemCount(); k++) uris.add(data.getClipData().getItemAt(k).getUri());
        else if (data.getData() != null) uris.add(data.getData());
        copyIn(uris, req == CAMERA);
    }

    private String displayName(Uri u) {
        String name = "clip";
        try (Cursor c = getContentResolver().query(u, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (c != null && c.moveToFirst()) name = c.getString(0);
        } catch (Exception e) { }
        return name;
    }
    private static void copy(InputStream in, OutputStream out) throws Exception {
        byte[] b = new byte[1 << 16];
        int n;
        while ((n = in.read(b)) > 0) out.write(b, 0, n);
    }
    private void copyTo(String src, Uri u, String done) {
        try (InputStream in = new FileInputStream(new File(src)); OutputStream os = getContentResolver().openOutputStream(u)) { copy(in, os); toast(done); }
        catch (Exception e) { toast("Could not save the video"); }
    }

    // ---- the microphone: record a sound into the next pad
    private boolean micKo = false;   // record the KO II (its USB sound) instead of the microphone
    public void startKoMic() { micKo = true; startMicNow(); }
    public void startMic() { micKo = false; startMicNow(); }
    private void startMicNow() {
        runOnUiThread(() -> {
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[] { Manifest.permission.RECORD_AUDIO }, MIC_PERMISSION);
                return;
            }
            beginRecording();
        });
    }
    @Override public void onRequestPermissionsResult(int req, String[] perms, int[] res) {
        super.onRequestPermissionsResult(req, perms, res);
        boolean all = res.length > 0; for (int r : res) all &= r == PackageManager.PERMISSION_GRANTED;
        if (req == CAM_PERMISSION) { if (all) cam.start(camFront); else toast("The camera permission is needed for the live camera pad"); return; }
        if (req == BT_PERMS) { if (all) midi.findBluetooth(); else toast("Bluetooth permission is needed to find MIDI devices"); return; }
        if (req == GRAB_PERMS) {
            boolean micOk = checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
            if (!micOk) { toast("The sound permission is needed to grab the sound of other apps"); return; }
            grabApp();
            return;
        }
        if (req != MIC_PERMISSION) return;
        if (res.length > 0 && res[0] == PackageManager.PERMISSION_GRANTED) beginRecording();
        else { toast("The microphone is needed to record a sound"); nativeMic(0); }
    }
    private void beginRecording() {
        try {
            File dir = new File(getFilesDir(), "media");
            dir.mkdirs();
            micFile = new File(dir, System.currentTimeMillis() + "_mic.m4a");
            android.media.AudioDeviceInfo usb = null;
            if (micKo) {
                android.media.AudioManager am = (android.media.AudioManager) getSystemService(AUDIO_SERVICE);
                for (android.media.AudioDeviceInfo d : am.getDevices(android.media.AudioManager.GET_DEVICES_INPUTS)) {
                    int t = d.getType();
                    if (t == android.media.AudioDeviceInfo.TYPE_USB_DEVICE || t == android.media.AudioDeviceInfo.TYPE_USB_HEADSET) { usb = d; break; }
                }
                if (usb == null) { toast("No KO II sound input: plug it with USB (OTG)"); nativeMic(0); return; }
                micFile = new File(dir, System.currentTimeMillis() + "_ko2.m4a");
            }
            recorder = new MediaRecorder();
            recorder.setAudioSource(micKo ? MediaRecorder.AudioSource.UNPROCESSED : MediaRecorder.AudioSource.MIC);
            if (usb != null) recorder.setPreferredDevice(usb);
            recorder.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
            recorder.setAudioEncoder(MediaRecorder.AudioEncoder.AAC);
            recorder.setAudioSamplingRate(44100);
            recorder.setAudioEncodingBitRate(192000);
            recorder.setAudioChannels(micKo ? 2 : 1);
            recorder.setOutputFile(micFile.getAbsolutePath());
            recorder.prepare();
            recorder.start();
            nativeMic(1);
        } catch (Exception e) {
            toast("Could not start the microphone");
            recorder = null;
            nativeMic(0);
        }
    }
    public void stopMic() {
        runOnUiThread(() -> {
            nativeMic(0);
            if (recorder == null) return;
            try { recorder.stop(); } catch (Exception e) { }
            recorder.release();
            recorder = null;
            if (micFile != null && micFile.length() > 0) nativePicked(micFile.getAbsolutePath());
        });
    }

    // ---- the video: save where you choose, into the gallery, or share
    public void saveVideoAs(final String path) {
        runOnUiThread(() -> {
            pendingSave = path;
            Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("video/mp4");
            i.putExtra(Intent.EXTRA_TITLE, "PinguusPocket_" + System.currentTimeMillis() + ".mp4");
            try { startActivityForResult(i, SAVE_AS); } catch (Exception e) { toast("No file manager"); }
        });
    }
    private Uri toGallery(String path) throws Exception {
        ContentResolver cr = getContentResolver();
        ContentValues v = new ContentValues();
        v.put(MediaStore.Video.Media.DISPLAY_NAME, "PinguusPocket_" + System.currentTimeMillis() + ".mp4");
        v.put(MediaStore.Video.Media.MIME_TYPE, "video/mp4");
        v.put(MediaStore.Video.Media.RELATIVE_PATH, "Movies/PinguusPocket");
        v.put(MediaStore.Video.Media.IS_PENDING, 1);
        Uri u = cr.insert(MediaStore.Video.Media.EXTERNAL_CONTENT_URI, v);
        try (InputStream in = new FileInputStream(new File(path)); OutputStream os = cr.openOutputStream(u)) { copy(in, os); }
        v.clear();
        v.put(MediaStore.Video.Media.IS_PENDING, 0);
        cr.update(u, v, null, null);
        return u;
    }
    public void saveToGallery(final String path) {
        new Thread(() -> {
            try { toGallery(path); toast("Saved in Movies/PinguusPocket"); }
            catch (Exception e) { toast("Could not save the video"); }
        }).start();
    }
    public void shareVideo(final String path) {
        new Thread(() -> {
            try {
                final Uri u = toGallery(path);
                runOnUiThread(() -> {
                    Intent s = new Intent(Intent.ACTION_SEND);
                    s.setType("video/mp4");
                    s.putExtra(Intent.EXTRA_STREAM, u);
                    s.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    try { startActivity(Intent.createChooser(s, "Share the video")); } catch (Exception e) { }
                });
            } catch (Exception e) { toast("Could not share the video"); }
        }).start();
    }
}
