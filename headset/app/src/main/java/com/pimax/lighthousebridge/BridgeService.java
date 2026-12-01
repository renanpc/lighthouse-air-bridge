package com.pimax.lighthousebridge;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.SharedPreferences;
import android.os.Build;
import android.os.IBinder;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;

public final class BridgeService extends Service implements UsbHardwareController.Listener {
    static final String ACTION_START = "com.pimax.lighthousebridge.START";
    static final String ACTION_PREPARE_ROUTE = "com.pimax.lighthousebridge.PREPARE_ROUTE";
    static final String ACTION_STOP = "com.pimax.lighthousebridge.STOP";
    static final String ACTION_PAIR_LEFT = "com.pimax.lighthousebridge.PAIR_LEFT";
    static final String ACTION_PAIR_RIGHT = "com.pimax.lighthousebridge.PAIR_RIGHT";
    private static final String TAG = "PimaxLHBridge";
    private static final String CHANNEL_ID = "lighthouse_bridge";
    private static final String ROUTE_PREFERENCES = "lighthouse-route-state";
    private static final String ROUTE_RESTORE_REQUIRED = "restore-required";
    private static final int NOTIFICATION_ID = 415;
    private static volatile BridgeService instance;

    private UsbHardwareController hardware;
    private PacketStreamServer packetServer;
    private PowerManager.WakeLock wakeLock;
    private volatile String routeError = "";
    private volatile boolean routePrepared;
    private volatile boolean routeRestoreRequired;
    private final Handler statusHandler = new Handler(Looper.getMainLooper());
    private final Runnable statusHeartbeat = new Runnable() {
        @Override
        public void run() {
            if (hardware == null) return;
            onHardwareStatusChanged();
            statusHandler.postDelayed(this, 1000L);
        }
    };

    static BridgeService getInstance() {
        return instance;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        instance = this;
        routeRestoreRequired = routePreferences().getBoolean(ROUTE_RESTORE_REQUIRED, false);
        if (routeRestoreRequired) {
            routeError = "A previous Lighthouse route switch was not confirmed restored; Stop will normalize it";
        }
        createNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent == null ? ACTION_START : intent.getAction();
        if (ACTION_STOP.equals(action)) {
            stopBridge(true);
            stopSelf();
            return START_NOT_STICKY;
        }
        if (ACTION_PAIR_LEFT.equals(action)) {
            if (hardware != null) hardware.pair("left");
            return START_STICKY;
        }
        if (ACTION_PAIR_RIGHT.equals(action)) {
            if (hardware != null) hardware.pair("right");
            return START_STICKY;
        }
        if (ACTION_PREPARE_ROUTE.equals(action)) {
            startBridge();
            if (hardware != null) prepareLighthouseRoute();
            return START_STICKY;
        }
        startBridge();
        return START_STICKY;
    }

    private synchronized void startBridge() {
        if (hardware != null) return;
        if (routeRestoreRequired) {
            restoreLighthouseRoute(false);
            if (routeRestoreRequired) {
                writeStatusFile(statusText());
                stopSelf();
                return;
            }
        }
        startForeground(NOTIFICATION_ID, buildNotification("Starting faceplate hardware…"));
        PowerManager power = (PowerManager) getSystemService(POWER_SERVICE);
        wakeLock = power.newWakeLock(PowerManager.SCREEN_DIM_WAKE_LOCK
                | PowerManager.ACQUIRE_CAUSES_WAKEUP, "PimaxLHBridge:HardwareSession");
        wakeLock.acquire();
        /* Airlink already exposes the faceplate and Watchman USB devices. Calling
           pmx_hw enableLighthouse(true) here switches the headset's global
           tracking route and tears down an active wireless streaming session.
           The bridge must only consume the devices that Android already exposes. */
        if (!routeRestoreRequired) routeError = "";
        Log.i(TAG, "Airlink-safe start: leaving Pimax tracking route unchanged");
        packetServer = new PacketStreamServer();
        try {
            packetServer.start();
        } catch (Exception error) {
            routeError = "Could not start control socket: " + error.getMessage();
            Log.e(TAG, routeError, error);
        }
        hardware = new UsbHardwareController(this, this, packetServer);
        hardware.startDiscovery();
        statusHandler.removeCallbacks(statusHeartbeat);
        statusHandler.postDelayed(statusHeartbeat, 1000L);
        onHardwareStatusChanged();
    }

    private synchronized void stopBridge(boolean forceRouteRestore) {
        statusHandler.removeCallbacks(statusHeartbeat);
        if (hardware != null) {
            hardware.close();
            hardware = null;
        }
        if (packetServer != null) {
            packetServer.close();
            packetServer = null;
        }
        restoreLighthouseRoute(forceRouteRestore);
        if (wakeLock != null && wakeLock.isHeld()) wakeLock.release();
        wakeLock = null;
        onHardwareStatusChanged();
        stopForeground(true);
    }

    private synchronized void prepareLighthouseRoute() {
        // Persist before entering the vendor service. If the process dies after the
        // hardware switch but before the reply, the next service run still knows
        // that it must request the inverse operation.
        if (!setRouteRestoreRequired(true)) {
            routeError = "Lighthouse USB preparation skipped: could not save the restoration marker";
            onHardwareStatusChanged();
            return;
        }
        try {
            routePrepared = PmxHwBridge.enableLighthouse(true);
            if (routePrepared) {
                routeError = "";
            } else {
                // A failed call does not confirm the prior hardware state.
                routeError = "Pimax rejected Lighthouse USB preparation; restore the normal route";
            }
            Log.i(TAG, "Cold-boot Lighthouse USB preparation result=" + routePrepared);
        } catch (Exception error) {
            routePrepared = false;
            // The Binder call may have reached the hardware service before the
            // exception. Keep the durable restore marker until false succeeds.
            routeError = "Lighthouse USB preparation was uncertain and must be restored: "
                    + error.getMessage();
            Log.e(TAG, routeError, error);
        }
        onHardwareStatusChanged();
    }

    private void restoreLighthouseRoute(boolean force) {
        if (!force && !routePrepared && !routeRestoreRequired) return;
        try {
            boolean restored = PmxHwBridge.enableLighthouse(false);
            if (restored) {
                routePrepared = false;
                routeError = setRouteRestoreRequired(false)
                        ? "" : "Normal USB route restored, but the recovery marker could not be cleared";
                Log.i(TAG, "Normal Pimax USB route restored");
            } else {
                setRouteRestoreRequired(true);
                routeError = "Pimax rejected restoration of the normal USB route";
                Log.e(TAG, routeError);
            }
        } catch (Exception error) {
            setRouteRestoreRequired(true);
            routeError = "Could not restore the normal USB route: " + error.getMessage();
            Log.e(TAG, routeError, error);
        }
    }

    private SharedPreferences routePreferences() {
        return getSharedPreferences(ROUTE_PREFERENCES, MODE_PRIVATE);
    }

    private boolean setRouteRestoreRequired(boolean required) {
        if (required) routeRestoreRequired = true;
        if (!routePreferences().edit().putBoolean(ROUTE_RESTORE_REQUIRED, required).commit()) {
            Log.e(TAG, "Could not persist Lighthouse route restoration state");
            return false;
        }
        routeRestoreRequired = required;
        return true;
    }

    boolean canPair(String role) {
        return hardware != null && hardware.canPair(role);
    }

    String statusText() {
        StringBuilder text = new StringBuilder();
        text.append(routePrepared
                ? "Faceplate route: prepared after cold boot; reconnect Airlink"
                : routeRestoreRequired
                    ? "Faceplate route: restoration required"
                    : "Faceplate route: normal").append('\n');
        if (!routeError.isEmpty()) text.append("Route error: ").append(routeError).append('\n');
        text.append(hardware == null ? "Bridge stopped" : hardware.statusText());
        if (packetServer != null) {
            text.append("\nDesktop stream: ")
                    .append(packetServer.isClientConnected() ? "connected" : "waiting")
                    .append(", sent=").append(packetServer.transmittedCount())
                    .append(", dropped=").append(packetServer.droppedCount());
        }
        return text.toString();
    }

    @Override
    public void onHardwareStatusChanged() {
        String status = statusText();
        NotificationManager manager = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        manager.notify(NOTIFICATION_ID, buildNotification(status.split("\\n", 2)[0]));
        writeStatusFile(status);
        MainActivity activity = MainActivity.getInstance();
        if (activity != null) activity.refreshStatus();
    }

    private void writeStatusFile(String status) {
        File file = new File(getFilesDir(), "bridge-status.txt");
        try (FileOutputStream stream = new FileOutputStream(file, false)) {
            stream.write(status.getBytes(StandardCharsets.UTF_8));
        } catch (Exception error) {
            Log.e(TAG, "Could not write status file", error);
        }
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                    "Lighthouse bridge", NotificationManager.IMPORTANCE_LOW);
            ((NotificationManager) getSystemService(NOTIFICATION_SERVICE))
                    .createNotificationChannel(channel);
        }
    }

    private Notification buildNotification(String detail) {
        Intent show = new Intent(this, MainActivity.class);
        PendingIntent content = PendingIntent.getActivity(this, 0, show,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this, CHANNEL_ID)
                .setContentTitle("Pimax Lighthouse Bridge")
                .setContentText(detail)
                .setSmallIcon(R.drawable.ic_lighthouse)
                .setOngoing(true)
                .setContentIntent(content)
                .build();
    }

    @Override
    public void onDestroy() {
        stopBridge(false);
        instance = null;
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
