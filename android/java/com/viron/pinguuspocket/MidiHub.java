package com.viron.pinguuspocket;

import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothManager;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Context;
import android.media.midi.MidiDevice;
import android.media.midi.MidiDeviceInfo;
import android.media.midi.MidiInputPort;
import android.media.midi.MidiManager;
import android.media.midi.MidiOutputPort;
import android.media.midi.MidiReceiver;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelUuid;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

// MIDI keyboards and pads (USB, or Bluetooth after FIND BLUETOOTH MIDI): every
// byte goes to the C++ side (notes, clock, start / stop, SysEx from the EP-133
// K.O. II); send() writes to the K.O. II (or the first device that takes MIDI in).
final class MidiHub {
    static final ParcelUuid BLE_MIDI = ParcelUuid.fromString("03B80E5A-EDE8-4B33-A751-6CE34EC4C700");
    private final PocketActivity act;
    private final Handler h = new Handler(Looper.getMainLooper());
    private MidiManager mm;
    private final List<MidiDevice> open = new ArrayList<>();
    private final List<Integer> openIds = new ArrayList<>();
    private MidiInputPort outPort;       // to the device (its "input port")
    private boolean outIsKo = false;
    private final Object sendLock = new Object();

    static boolean isKo(String n) { return n != null && (n.contains("EP-133") || n.contains("EP133") || n.contains("K.O.")); }
    boolean send(byte[] b) {
        synchronized (sendLock) {
            if (outPort == null) return false;
            try { outPort.send(b, 0, b.length); return true; } catch (Exception e) { return false; }
        }
    }
    private BluetoothLeScanner scanner;
    private ScanCallback scanCb;

    MidiHub(PocketActivity a) { act = a; }

    void start() {
        try {
            mm = (MidiManager) act.getSystemService(Context.MIDI_SERVICE);
            if (mm == null) { PocketActivity.nativeMidiName(""); return; }
            mm.registerDeviceCallback(new MidiManager.DeviceCallback() {
                @Override public void onDeviceAdded(MidiDeviceInfo info) { openDevice(info); }
                @Override public void onDeviceRemoved(MidiDeviceInfo info) { closeDevice(info.getId()); }
            }, h);
            for (MidiDeviceInfo info : mm.getDevices()) openDevice(info);
        } catch (Throwable t) { PocketActivity.nativeMidiName(""); }
    }

    private static String nameOf(MidiDeviceInfo info) {
        Bundle p = info.getProperties();
        String n = p.getString(MidiDeviceInfo.PROPERTY_NAME);
        if (n == null) n = p.getString(MidiDeviceInfo.PROPERTY_PRODUCT);
        return n == null ? "MIDI device" : n;
    }

    private void openDevice(MidiDeviceInfo info) {
        if ((info.getOutputPortCount() == 0 && info.getInputPortCount() == 0) || openIds.contains(info.getId())) return;
        mm.openDevice(info, dev -> {
            if (dev == null) return;
            MidiOutputPort port = info.getOutputPortCount() > 0 ? dev.openOutputPort(0) : null;
            if (port != null) port.connect(new Receiver());
            String nm = nameOf(info);
            if (info.getInputPortCount() > 0 && (outPort == null || (isKo(nm) && !outIsKo))) {   // the K.O. II wins
                MidiInputPort ip = dev.openInputPort(0);
                if (ip != null) synchronized (sendLock) { if (outPort != null) try { outPort.close(); } catch (Exception e) { } outPort = ip; outIsKo = isKo(nm); }
            }
            open.add(dev); openIds.add(info.getId());
            PocketActivity.nativeMidiName(nm);
        }, h);
    }

    private void closeDevice(int id) {
        for (int i = 0; i < open.size(); i++) if (openIds.get(i) == id) {
            synchronized (sendLock) { outPort = null; outIsKo = false; }
            try { open.get(i).close(); } catch (Exception e) { }
            open.remove(i); openIds.remove(i);
            break;
        }
        if (open.isEmpty()) PocketActivity.nativeMidiName("");
    }

    // every byte to the C++ side (it parses notes, clock and SysEx)
    private static final class Receiver extends MidiReceiver {
        @Override public void onSend(byte[] msg, int off, int count, long ts) { PocketActivity.nativeMidiBytes(msg, off, count); }
    }

    // ---- Bluetooth MIDI: look for a nearby device for 12 s and open the first one
    void findBluetooth() {
        try {
            BluetoothManager bm = (BluetoothManager) act.getSystemService(Context.BLUETOOTH_SERVICE);
            BluetoothAdapter ad = bm == null ? null : bm.getAdapter();
            if (ad == null || !ad.isEnabled()) { act.toast("Turn Bluetooth on first"); return; }
            scanner = ad.getBluetoothLeScanner();
            if (scanner == null || mm == null) { act.toast("No Bluetooth MIDI here"); return; }
            stopScan();
            scanCb = new ScanCallback() {
                @Override public void onScanResult(int type, ScanResult r) {
                    BluetoothDevice d = r.getDevice();
                    stopScan();
                    act.toast("Bluetooth MIDI: connecting...");
                    mm.openBluetoothDevice(d, dev -> {
                        if (dev == null) { act.toast("Could not connect"); return; }
                        MidiOutputPort port = dev.openOutputPort(0);
                        if (port != null) port.connect(new Receiver());
                        MidiInputPort ip = dev.getInfo().getInputPortCount() > 0 ? dev.openInputPort(0) : null;
                        if (ip != null) synchronized (sendLock) { outPort = ip; outIsKo = isKo(nameOf(dev.getInfo())); }
                        open.add(dev); openIds.add(dev.getInfo().getId());
                        PocketActivity.nativeMidiName(nameOf(dev.getInfo()));
                    }, h);
                }
            };
            ScanFilter f = new ScanFilter.Builder().setServiceUuid(BLE_MIDI).build();
            scanner.startScan(Collections.singletonList(f), new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), scanCb);
            act.toast("Looking for Bluetooth MIDI (turn the device on, pairing mode)...");
            h.postDelayed(() -> { if (scanCb != null) { stopScan(); act.toast("No Bluetooth MIDI found"); } }, 12000);
        } catch (SecurityException e) { act.toast("Bluetooth permission needed"); }
        catch (Throwable t) { act.toast("Bluetooth MIDI did not start"); }
    }
    private void stopScan() {
        try { if (scanner != null && scanCb != null) scanner.stopScan(scanCb); } catch (Throwable t) { }
        scanCb = null;
    }
}
