package com.viron.pinguuspocket;

import android.annotation.SuppressLint;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.media.MediaMuxer;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.view.Surface;
import android.view.WindowManager;
import java.io.File;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

// GRAB ANOTHER APP: records the phone's screen and the sound the other apps
// play (Android 10+), 30 s at most. A notification says it is recording; its
// button (or coming back to Pinguus Pocket) stops it and the clip goes to a pad.
public class GrabService extends Service {
    static final String STOP = "com.viron.pinguuspocket.GRAB_STOP";
    static GrabService running;
    private MediaProjection mp;
    private VirtualDisplay vd;
    private MediaCodec venc, aenc;
    private AudioRecord rec;
    private MediaMuxer mux;
    private int vTrack = -1, aTrack = -1, wantTracks = 1;
    private boolean muxing = false, stopping = false;
    private final List<Object[]> waiting = new ArrayList<>();
    private final Object lock = new Object();
    private long t0;
    private File out;
    private Thread vThread, aThread;
    private final Handler main = new Handler(Looper.getMainLooper());

    @Override public IBinder onBind(Intent i) { return null; }

    @SuppressLint("MissingPermission")
    @Override public int onStartCommand(Intent intent, int flags, int id) {
        if (intent != null && STOP.equals(intent.getAction())) { finish(); return START_NOT_STICKY; }
        if (running != null || intent == null) return START_NOT_STICKY;
        running = this;
        foreground();
        try {
            MediaProjectionManager pm = (MediaProjectionManager) getSystemService(Context.MEDIA_PROJECTION_SERVICE);
            mp = pm.getMediaProjection(intent.getIntExtra("code", 0), intent.getParcelableExtra("data"));
            if (mp == null) throw new IllegalStateException("no projection");
            mp.registerCallback(new MediaProjection.Callback() { @Override public void onStop() { finish(); } }, main);
            File dir = new File(getFilesDir(), "media"); dir.mkdirs();
            out = new File(dir, System.currentTimeMillis() + "_grab.mp4");
            mux = new MediaMuxer(out.getAbsolutePath(), MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4);
            t0 = System.nanoTime() / 1000;
            startVideo();
            startAudio();
            PocketActivity.nativeGrab(1);
            main.postDelayed(this::finish, 30000);
        } catch (Exception e) {
            PocketActivity.nativeToast("The grab did not start: " + e.getMessage());
            finish();
        }
        return START_NOT_STICKY;
    }

    private void foreground() {
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        nm.createNotificationChannel(new NotificationChannel("grab", "Grab another app", NotificationManager.IMPORTANCE_LOW));
        Intent back = new Intent(this, PocketActivity.class).setAction(STOP).addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT | Intent.FLAG_ACTIVITY_NEW_TASK);
        PendingIntent pi = PendingIntent.getActivity(this, 1, back, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        Notification n = new Notification.Builder(this, "grab")
            .setSmallIcon(android.R.drawable.presence_video_online)
            .setContentTitle("Pinguus Pocket is grabbing")
            .setContentText("Play the part you want, then tap here (30 s at most)")
            .setContentIntent(pi)
            .addAction(new Notification.Action.Builder(null, "STOP + ADD TO PAD", pi).build())
            .setOngoing(true).build();
        if (Build.VERSION.SDK_INT >= 29) startForeground(7, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
        else startForeground(7, n);
    }

    private void startVideo() throws Exception {
        DisplayMetrics dm = new DisplayMetrics();
        ((WindowManager) getSystemService(Context.WINDOW_SERVICE)).getDefaultDisplay().getRealMetrics(dm);
        float k = Math.min(1f, 720f / Math.min(dm.widthPixels, dm.heightPixels));
        int w = Math.round(dm.widthPixels * k) & ~15, h = Math.round(dm.heightPixels * k) & ~15;
        MediaFormat f = MediaFormat.createVideoFormat("video/avc", w, h);
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        f.setInteger(MediaFormat.KEY_BIT_RATE, 5_000_000);
        f.setInteger(MediaFormat.KEY_FRAME_RATE, 30);
        f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
        venc = MediaCodec.createEncoderByType("video/avc");
        venc.configure(f, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        Surface s = venc.createInputSurface();
        venc.start();
        vd = mp.createVirtualDisplay("pocket-grab", w, h, dm.densityDpi, DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, s, null, null);
        vThread = new Thread(() -> drain(venc, true), "grab-video");
        vThread.start();
    }

    @SuppressLint("MissingPermission")
    private void startAudio() {
        if (Build.VERSION.SDK_INT < 29) { PocketActivity.nativeToast("No sound: grabbing sound needs Android 10"); return; }
        try {
            AudioPlaybackCaptureConfiguration cfg = new AudioPlaybackCaptureConfiguration.Builder(mp)
                .addMatchingUsage(AudioAttributes.USAGE_MEDIA).addMatchingUsage(AudioAttributes.USAGE_GAME).addMatchingUsage(AudioAttributes.USAGE_UNKNOWN).build();
            AudioFormat af = new AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT).setSampleRate(44100).setChannelMask(AudioFormat.CHANNEL_IN_STEREO).build();
            int min = AudioRecord.getMinBufferSize(44100, AudioFormat.CHANNEL_IN_STEREO, AudioFormat.ENCODING_PCM_16BIT);
            rec = new AudioRecord.Builder().setAudioFormat(af).setBufferSizeInBytes(Math.max(min * 4, 16384)).setAudioPlaybackCaptureConfig(cfg).build();
            MediaFormat f = MediaFormat.createAudioFormat("audio/mp4a-latm", 44100, 2);
            f.setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC);
            f.setInteger(MediaFormat.KEY_BIT_RATE, 160000);
            f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16384);
            aenc = MediaCodec.createEncoderByType("audio/mp4a-latm");
            aenc.configure(f, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            aenc.start();
            rec.startRecording();
            wantTracks = 2;
            aThread = new Thread(this::audioLoop, "grab-audio");
            aThread.start();
        } catch (Exception e) {
            rec = null; aenc = null;
            PocketActivity.nativeToast("Only the picture: the sound could not be grabbed");
        }
    }

    private void audioLoop() {
        byte[] buf = new byte[4096];
        long frames = 0;
        boolean eosSent = false;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (true) {
            boolean last = stopping;
            int n = last ? 0 : rec.read(buf, 0, buf.length);
            int ii = eosSent ? -1 : aenc.dequeueInputBuffer(10000);
            if (ii >= 0) {
                if (last) eosSent = true;
                ByteBuffer in = aenc.getInputBuffer(ii);
                in.clear();
                int len = Math.max(0, Math.min(n, in.remaining()));
                in.put(buf, 0, len);
                long pts = frames * 1_000_000L / 44100;
                frames += len / 4;
                aenc.queueInputBuffer(ii, 0, len, pts, last ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
            }
            if (drainOnce(aenc, false, info, last)) break;
        }
    }

    private void drain(MediaCodec c, boolean video) {
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (!drainOnce(c, video, info, false)) { }
    }

    // writes what the encoder has; true when it has ended
    private boolean drainOnce(MediaCodec c, boolean video, MediaCodec.BufferInfo info, boolean waitEnd) {
        int i = c.dequeueOutputBuffer(info, 10000);
        if (i == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
            synchronized (lock) {
                if (video) vTrack = mux.addTrack(c.getOutputFormat()); else aTrack = mux.addTrack(c.getOutputFormat());
                if ((vTrack >= 0 ? 1 : 0) + (aTrack >= 0 ? 1 : 0) == wantTracks && !muxing) {
                    mux.start(); muxing = true;
                    for (Object[] w : waiting) mux.writeSampleData((Integer) w[0] == 1 ? vTrack : aTrack, ByteBuffer.wrap((byte[]) w[1]), (MediaCodec.BufferInfo) w[2]);
                    waiting.clear();
                }
            }
            return false;
        }
        if (i < 0) return false;
        ByteBuffer b = c.getOutputBuffer(i);
        boolean end = (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
        if (info.size > 0 && (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
            MediaCodec.BufferInfo copy = new MediaCodec.BufferInfo();
            long pts = video ? Math.max(0, info.presentationTimeUs - t0) : info.presentationTimeUs;
            copy.set(0, info.size, pts, info.flags);
            byte[] data = new byte[info.size];
            b.position(info.offset); b.get(data);
            synchronized (lock) {
                if (muxing) mux.writeSampleData(video ? vTrack : aTrack, ByteBuffer.wrap(data), copy);
                else waiting.add(new Object[] { video ? 1 : 0, data, copy });
            }
        }
        c.releaseOutputBuffer(i, false);
        return end;
    }

    private void finish() {
        if (stopping || running != this) return;
        stopping = true;
        main.removeCallbacksAndMessages(null);
        new Thread(() -> {
            try { if (venc != null) venc.signalEndOfInputStream(); } catch (Exception e) { }
            try { if (vThread != null) vThread.join(3000); } catch (Exception e) { }
            try { if (aThread != null) aThread.join(3000); } catch (Exception e) { }
            boolean ok = false;
            synchronized (lock) {
                try { if (muxing) { mux.stop(); ok = true; } } catch (Exception e) { }
                try { mux.release(); } catch (Exception e) { }
            }
            try { if (rec != null) { rec.stop(); rec.release(); } } catch (Exception e) { }
            try { if (venc != null) venc.release(); } catch (Exception e) { }
            try { if (aenc != null) aenc.release(); } catch (Exception e) { }
            try { if (vd != null) vd.release(); } catch (Exception e) { }
            try { if (mp != null) mp.stop(); } catch (Exception e) { }
            PocketActivity.nativeGrab(0);
            if (ok && out != null && out.length() > 0) PocketActivity.nativePicked(out.getAbsolutePath());
            else PocketActivity.nativeToast("Nothing was grabbed");
            running = null;
            main.post(() -> { stopForeground(STOP_FOREGROUND_REMOVE); stopSelf(); });
        }, "grab-finish").start();
    }
}
