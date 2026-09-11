package com.pimax.lighthousebridge;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

final class UsbHardwareController implements AutoCloseable {
    interface Listener {
        void onHardwareStatusChanged();
    }

    private static final String TAG = "PimaxLHBridge";
    private static final String ACTION_USB_PERMISSION = "com.pimax.lighthousebridge.USB_PERMISSION";
    private static final int VALVE_VENDOR = 0x28de;
    private static final int WATCHMAN_PRODUCT = 0x2101;
    private static final int LHR_PRODUCT = 0x2300;
    private static final String KNOWN_LEFT_RECEIVER = "A20CDDE4B8";
    private static final String KNOWN_RIGHT_RECEIVER = "12A0C6DA66";

    private final Context context;
    private final UsbManager usbManager;
    private final Listener listener;
    private final PacketStreamServer packetServer;
    private final NativeTrackingBridge nativeBridge;
    private final boolean nativeMode;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService readerPool = Executors.newCachedThreadPool();
    private final ScheduledExecutorService commandPool = Executors.newSingleThreadScheduledExecutor();
    private final Map<String, DeviceSession> sessions = new LinkedHashMap<>();
    private final PendingIntent permissionIntent;
    private final AtomicLong pairingGeneration = new AtomicLong();
    private volatile boolean running;
    private volatile String lastError = "";
    private volatile String activePairingRole = "";
    private volatile long pairingEndsElapsed;
    private String permissionRequestInFlight;
    private final Set<String> deniedDevices = new HashSet<>();
    private String lastErrorDevice;
    private long nextRecoveryElapsed;
    private int recoveryAttempts;
    private final Runnable healthCheck = new Runnable() {
        @Override public void run() {
            if (!running) return;
            try {
                checkNativeHealth();
                scan();
            } catch (RuntimeException error) {
                Log.e(TAG, "Hardware health check failed", error);
            } finally {
                if (running) mainHandler.postDelayed(this, 2000L);
            }
        }
    };

    private final BroadcastReceiver receiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context receiverContext, Intent intent) {
            String action = intent.getAction();
            if (ACTION_USB_PERMISSION.equals(action)) {
                UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                synchronized (sessions) {
                    permissionRequestInFlight = null;
                }
                if (device != null && intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) {
                    openDevice(device);
                } else if (device != null) {
                    deniedDevices.add(device.getDeviceName());
                    lastErrorDevice = device.getDeviceName();
                    lastError = "USB permission denied for " + describe(device);
                    notifyChanged();
                }
                mainHandler.postDelayed(UsbHardwareController.this::scan, 300);
            } else if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(action)) {
                UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                if (isExpected(device)) requestOrOpen(device);
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(action)) {
                UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                if (device != null) closeSession(device.getDeviceName());
            }
        }
    };

    UsbHardwareController(Context context, Listener listener, PacketStreamServer packetServer) {
        this.context = context.getApplicationContext();
        this.listener = listener;
        this.packetServer = packetServer;
        this.nativeBridge = new NativeTrackingBridge(packetServer);
        this.nativeMode = nativeBridge.start(this.context.getFilesDir().getAbsolutePath());
        this.usbManager = (UsbManager) context.getSystemService(Context.USB_SERVICE);
        Intent permission = new Intent(ACTION_USB_PERMISSION).setPackage(context.getPackageName());
        this.permissionIntent = PendingIntent.getBroadcast(context, 0, permission,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_MUTABLE);
        IntentFilter filter = new IntentFilter(ACTION_USB_PERMISSION);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
        this.context.registerReceiver(receiver, filter);
    }

    void startDiscovery() {
        running = true;
        scan();
        mainHandler.postDelayed(healthCheck, 2000L);
    }

    private void checkNativeHealth() {
        if (!nativeMode) return;
        if (!nativeBridge.isRunning()) {
            long now = SystemClock.elapsedRealtime();
            if (now < nextRecoveryElapsed) return;
            recoveryAttempts++;
            nextRecoveryElapsed = now + Math.min(30_000L, 2000L << Math.min(4, recoveryAttempts - 1));
            Log.w(TAG, "Native poller stopped; rebuilding reader (attempt " + recoveryAttempts + ")");
            List<DeviceSession> old;
            synchronized (sessions) {
                old = new ArrayList<>(sessions.values());
                sessions.clear();
            }
            for (DeviceSession session : old) session.close();
            nativeBridge.close();
            if (!nativeBridge.start(context.getFilesDir().getAbsolutePath())) {
                lastErrorDevice = null;
                lastError = "Tracking reader stopped; recovery will retry";
            } else {
                lastError = "";
                lastErrorDevice = null;
            }
            return;
        }
        List<DeviceSession> snapshot;
        synchronized (sessions) { snapshot = new ArrayList<>(sessions.values()); }
        for (DeviceSession session : snapshot) {
            if (!nativeBridge.hasUsbFd(session.connection.getFileDescriptor())) {
                Log.w(TAG, "Native USB handle closed; scheduling authorized reopen for " + session.serial);
                closeSession(session.device.getDeviceName());
            }
        }
    }

    private void scan() {
        if (!running) return;
        if (nativeMode && !nativeBridge.isRunning()) { notifyChanged(); return; }
        for (UsbDevice device : usbManager.getDeviceList().values()) {
            if (isExpected(device)) requestOrOpen(device);
        }
        notifyChanged();
    }

    private static boolean isExpected(UsbDevice device) {
        return device != null && device.getVendorId() == VALVE_VENDOR
                && (device.getProductId() == WATCHMAN_PRODUCT || device.getProductId() == LHR_PRODUCT);
    }

    private void requestOrOpen(UsbDevice device) {
        synchronized (sessions) {
            if (sessions.containsKey(device.getDeviceName())) return;
        }
        if (usbManager.hasPermission(device)) {
            deniedDevices.remove(device.getDeviceName());
            synchronized (sessions) {
                if (device.getDeviceName().equals(permissionRequestInFlight)) {
                    permissionRequestInFlight = null;
                }
            }
            openDevice(device);
        } else {
            // Respect a denial. Detach/new enumeration allows another request;
            // the periodic health check must not create a prompt loop.
            if (deniedDevices.contains(device.getDeviceName())) return;
            synchronized (sessions) {
                if (permissionRequestInFlight != null) return;
                permissionRequestInFlight = device.getDeviceName();
            }
            usbManager.requestPermission(device, permissionIntent);
        }
    }

    private void openDevice(UsbDevice device) {
        synchronized (sessions) {
            if (!running || sessions.containsKey(device.getDeviceName())) return;
        }
        UsbDeviceConnection connection = usbManager.openDevice(device);
        if (connection == null) {
            lastErrorDevice = device.getDeviceName();
            lastError = "Could not open " + describe(device);
            notifyChanged();
            return;
        }

        if (nativeMode) {
            String serial = safeSerial(device, connection);
            DeviceSession session = new DeviceSession(device, connection,
                    new ArrayList<>(), new ArrayList<>(), serial);
            synchronized (sessions) {
                sessions.put(device.getDeviceName(), session);
            }
            int adoptResult = nativeBridge.adoptUsbFd(connection.getFileDescriptor());
            session.initialized = adoptResult == 0;
            session.lastCommandResult = adoptResult;
            if (adoptResult != 0) {
                synchronized (sessions) {
                    sessions.remove(device.getDeviceName());
                }
                session.close();
                lastErrorDevice = device.getDeviceName();
                lastError = "Native solver could not adopt " + describe(device)
                        + " (error " + adoptResult + ")";
            } else {
                clearDeviceError(device.getDeviceName());
                Log.i(TAG, "Native solver adopted " + describe(device) + " serial=" + serial
                        + " fd=" + connection.getFileDescriptor());
            }
            notifyChanged();
            return;
        }

        List<UsbInterface> claimedInterfaces = new ArrayList<>();
        List<UsbEndpoint> inputEndpoints = new ArrayList<>();
        for (int interfaceIndex = 0; interfaceIndex < device.getInterfaceCount(); interfaceIndex++) {
            UsbInterface candidate = device.getInterface(interfaceIndex);
            if (!connection.claimInterface(candidate, true)) continue;
            claimedInterfaces.add(candidate);
            inputEndpoints.addAll(findInputEndpoints(candidate));
        }
        if (claimedInterfaces.isEmpty()) {
            connection.close();
            lastError = "Could not claim a USB interface for " + describe(device);
            notifyChanged();
            return;
        }

        String serial = safeSerial(device, connection);
        DeviceSession session = new DeviceSession(device, connection, claimedInterfaces, inputEndpoints, serial);
        synchronized (sessions) {
            sessions.put(device.getDeviceName(), session);
        }

        if (device.getProductId() == WATCHMAN_PRODUCT) {
            int initResult = sendFeatureReport(connection, buildRadioInitializationReport());
            session.initialized = initResult == 64;
            session.lastCommandResult = initResult;
        } else {
            int lightModeResult = sendFeatureReport(connection,
                    new byte[] {0x04, 0x00, 0x00, 0x00, 0x00});
            int verbosityResult = sendFeatureReport(connection,
                    new byte[] {0x07, 0x03, 0x00, 0x00, 0x00});
            session.initialized = lightModeResult == 5 && verbosityResult == 5;
            session.lastCommandResult = verbosityResult;
        }
        for (UsbEndpoint endpoint : session.inputEndpoints) startReader(session, endpoint);
        Log.i(TAG, "Opened " + describe(device) + " serial=" + serial
                + " initialized=" + session.initialized + " interfaces=" + claimedInterfaces.size()
                + " inputs=" + inputEndpoints.size());
        notifyChanged();
    }

    private void clearDeviceError(String deviceName) {
        if (deviceName.equals(lastErrorDevice)) {
            lastErrorDevice = null;
            lastError = "";
        }
    }

    private void startReader(DeviceSession session, UsbEndpoint endpoint) {
        readerPool.execute(() -> {
            byte[] buffer = new byte[Math.max(64, endpoint.getMaxPacketSize())];
            while (running && !session.closed.get()) {
                int count = session.connection.bulkTransfer(endpoint, buffer, buffer.length, 300);
                if (count > 0) {
                    session.packetCount.incrementAndGet();
                    session.lastPacketElapsed.set(SystemClock.elapsedRealtime());
                    if (packetServer != null) {
                        packetServer.publishUsbReport(sourceFor(session, endpoint), endpoint.getAddress(), buffer, count);
                    }
                    if (session.packetCount.get() <= 5 || session.packetCount.get() % 500 == 0) {
                        Log.i(TAG, "Packet " + session.serial + " count=" + session.packetCount.get()
                                + " bytes=" + count + " report=0x"
                                + Integer.toHexString(buffer[0] & 0xff)
                                + " endpoint=0x" + Integer.toHexString(endpoint.getAddress())
                                + (session.packetCount.get() <= 5 ? " data=" + hex(buffer, count) : ""));
                    }
                    notifyChanged();
                }
            }
        });
    }

    void pair(String role) {
        DeviceSession session = findReceiverForRole(role);
        if (session == null) {
            lastError = "No initialized Watchman receiver is available for " + role;
            notifyChanged();
            return;
        }
        byte[] command = new byte[] {(byte) 0xff, (byte) 0xad, 0x03, 0x01, 0x10, 0x27};
        long generation = pairingGeneration.incrementAndGet();
        activePairingRole = role;
        pairingEndsElapsed = SystemClock.elapsedRealtime() + 30_000L;
        Log.i(TAG, "Opening 30-second pairing window for " + role + " on receiver " + session.serial);
        for (int second = 0; second < 30; second++) {
            commandPool.schedule(() -> {
                if (!running || session.closed.get() || pairingGeneration.get() != generation) return;
                int result = sendFeatureReport(session.connection, command);
                session.lastCommandResult = result;
                session.lastPairElapsed.set(SystemClock.elapsedRealtime());
                Log.i(TAG, "Pair command role=" + role + " receiver=" + session.serial
                        + " result=" + result);
                notifyChanged();
            }, second, TimeUnit.SECONDS);
        }
        commandPool.schedule(() -> {
            if (pairingGeneration.compareAndSet(generation, generation + 1)) {
                activePairingRole = "";
                pairingEndsElapsed = 0;
                notifyChanged();
            }
        }, 30, TimeUnit.SECONDS);
        notifyChanged();
    }

    private DeviceSession findReceiverForRole(String role) {
        String preferred = "left".equals(role) ? KNOWN_LEFT_RECEIVER : KNOWN_RIGHT_RECEIVER;
        List<DeviceSession> receivers = new ArrayList<>();
        synchronized (sessions) {
            for (DeviceSession session : sessions.values()) {
                if (session.device.getProductId() == WATCHMAN_PRODUCT && session.initialized) {
                    if (preferred.equalsIgnoreCase(session.serial)) return session;
                    receivers.add(session);
                }
            }
        }
        receivers.sort(Comparator.comparing(item -> item.serial));
        if (receivers.isEmpty()) return null;
        if ("right".equals(role) && receivers.size() > 1) return receivers.get(1);
        return receivers.get(0);
    }

    boolean canPair(String role) {
        return findReceiverForRole(role) != null;
    }

    String statusText() {
        StringBuilder text = new StringBuilder();
        text.append(running ? "Hardware session running" : "Bridge stopped").append('\n');
        int watchmen = 0;
        int lhr = 0;
        synchronized (sessions) {
            for (DeviceSession session : sessions.values()) {
                if (session.device.getProductId() == WATCHMAN_PRODUCT) watchmen++;
                if (session.device.getProductId() == LHR_PRODUCT) lhr++;
                long last = session.lastPacketElapsed.get();
                String age = last == 0 ? "none" : (SystemClock.elapsedRealtime() - last) + " ms";
                if (nativeMode) {
                    text.append(String.format(Locale.US,
                            "%s  %s\n  permission=open, nativeAdopted=%s, command=%d\n",
                            session.device.getProductId() == WATCHMAN_PRODUCT ? "Watchman" : "LHR",
                            session.serial, session.initialized, session.lastCommandResult));
                } else {
                    text.append(String.format(Locale.US,
                            "%s  %s\n  permission=open, initialized=%s, packets=%d, last=%s, command=%d\n",
                            session.device.getProductId() == WATCHMAN_PRODUCT ? "Watchman" : "LHR",
                            session.serial, session.initialized, session.packetCount.get(), age,
                            session.lastCommandResult));
                }
            }
        }
        text.append("Devices: ").append(watchmen).append("/2 Watchman, ")
                .append(lhr).append("/1 LHR");
        text.append("\n").append(nativeBridge.statusText());
        long pairingRemaining = pairingEndsElapsed - SystemClock.elapsedRealtime();
        if (!activePairingRole.isEmpty() && pairingRemaining > 0) {
            text.append("\nPairing ").append(activePairingRole).append(": ")
                    .append((pairingRemaining + 999) / 1000).append(" seconds remaining");
        }
        if (!lastError.isEmpty()) text.append("\nError: ").append(lastError);
        return text.toString();
    }

    private static String hex(byte[] data, int count) {
        StringBuilder text = new StringBuilder(count * 3);
        int limit = Math.min(count, data.length);
        for (int i = 0; i < limit; i++) {
            if (i > 0) text.append(' ');
            text.append(String.format(Locale.US, "%02x", data[i] & 0xff));
        }
        return text.toString();
    }

    private static int sendFeatureReport(UsbDeviceConnection connection, byte[] report) {
        int reportId = report[0] & 0xff;
        return connection.controlTransfer(0x21, 0x09, 0x0300 | reportId,
                0, report, report.length, 1000);
    }

    private static byte[] buildRadioInitializationReport() {
        byte[] report = new byte[64];
        report[0] = (byte) 0xff;
        report[1] = (byte) 0x87;
        report[2] = 0x06;
        report[3] = 0x01;
        report[4] = 0x01;
        report[5] = 0x00;
        report[6] = 0x02;
        report[7] = 0x00;
        report[8] = 0x00;
        return report;
    }

    private static List<UsbEndpoint> findInputEndpoints(UsbInterface usbInterface) {
        List<UsbEndpoint> endpoints = new ArrayList<>();
        for (int i = 0; i < usbInterface.getEndpointCount(); i++) {
            UsbEndpoint endpoint = usbInterface.getEndpoint(i);
            if (endpoint.getDirection() == UsbConstants.USB_DIR_IN
                    && (endpoint.getType() == UsbConstants.USB_ENDPOINT_XFER_INT
                    || endpoint.getType() == UsbConstants.USB_ENDPOINT_XFER_BULK)) {
                endpoints.add(endpoint);
            }
        }
        return endpoints;
    }

    private static String safeSerial(UsbDevice device, UsbDeviceConnection connection) {
        try {
            String serial = connection.getSerial();
            if (serial != null && !serial.isEmpty()) return serial;
        } catch (Exception ignored) {
        }
        try {
            String serial = device.getSerialNumber();
            if (serial != null && !serial.isEmpty()) return serial;
        } catch (Exception ignored) {
        }
        return device.getDeviceName();
    }

    private static String describe(UsbDevice device) {
        return String.format(Locale.US, "%04x:%04x %s", device.getVendorId(),
                device.getProductId(), device.getDeviceName());
    }

    private static int sourceFor(DeviceSession session, UsbEndpoint endpoint) {
        if (session.device.getProductId() == LHR_PRODUCT) {
            if (endpoint.getAddress() == 0x81) return PacketStreamServer.SOURCE_HMD_IMU;
            if (endpoint.getAddress() == 0x83) return PacketStreamServer.SOURCE_HMD_LIGHT;
            return PacketStreamServer.SOURCE_HMD_INPUT;
        }
        if (KNOWN_LEFT_RECEIVER.equalsIgnoreCase(session.serial)) return PacketStreamServer.SOURCE_LEFT;
        if (KNOWN_RIGHT_RECEIVER.equalsIgnoreCase(session.serial)) return PacketStreamServer.SOURCE_RIGHT;
        return 0;
    }

    private void notifyChanged() {
        mainHandler.post(listener::onHardwareStatusChanged);
    }

    private void closeSession(String deviceName) {
        DeviceSession session;
        synchronized (sessions) {
            session = sessions.remove(deviceName);
            if (deviceName.equals(permissionRequestInFlight)) permissionRequestInFlight = null;
        }
        deniedDevices.remove(deviceName);
        clearDeviceError(deviceName);
        if (session != null) session.close();
        notifyChanged();
    }

    @Override
    public void close() {
        running = false;
        pairingGeneration.incrementAndGet();
        activePairingRole = "";
        pairingEndsElapsed = 0;
        mainHandler.removeCallbacksAndMessages(null);
        synchronized (sessions) {
            for (DeviceSession session : sessions.values()) session.close();
            sessions.clear();
            permissionRequestInFlight = null;
        }
        // Sessions request native cancellation before closing Java handles.
        // Native duplicates remain valid through libusb's asynchronous teardown.
        nativeBridge.close();
        commandPool.shutdownNow();
        readerPool.shutdownNow();
        try {
            context.unregisterReceiver(receiver);
        } catch (IllegalArgumentException ignored) {
        }
        notifyChanged();
    }

    private final class DeviceSession implements AutoCloseable {
        final UsbDevice device;
        final UsbDeviceConnection connection;
        final List<UsbInterface> usbInterfaces;
        final List<UsbEndpoint> inputEndpoints;
        final String serial;
        final AtomicBoolean closed = new AtomicBoolean();
        final AtomicLong packetCount = new AtomicLong();
        final AtomicLong lastPacketElapsed = new AtomicLong();
        final AtomicLong lastPairElapsed = new AtomicLong();
        volatile boolean initialized;
        volatile int lastCommandResult = Integer.MIN_VALUE;

        DeviceSession(UsbDevice device, UsbDeviceConnection connection,
                      List<UsbInterface> usbInterfaces, List<UsbEndpoint> inputEndpoints, String serial) {
            this.device = device;
            this.connection = connection;
            this.usbInterfaces = usbInterfaces;
            this.inputEndpoints = inputEndpoints;
            this.serial = serial;
        }

        @Override
        public void close() {
            if (!closed.compareAndSet(false, true)) return;
            if (nativeMode && initialized) nativeBridge.releaseUsbFd(connection.getFileDescriptor());
            for (UsbInterface usbInterface : usbInterfaces) {
                try {
                    connection.releaseInterface(usbInterface);
                } catch (Exception ignored) {
                }
            }
            connection.close();
        }
    }
}
