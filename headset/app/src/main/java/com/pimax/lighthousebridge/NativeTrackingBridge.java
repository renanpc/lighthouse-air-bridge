package com.pimax.lighthousebridge;

import android.util.Log;

final class NativeTrackingBridge implements AutoCloseable {
    private static final String TAG = "PimaxLHNative";
    private static final boolean LIBRARIES_LOADED;
    private static final String LOAD_ERROR;

    static {
        boolean loaded = false;
        String error = "";
        try {
            System.loadLibrary("usb1.0");
            System.loadLibrary("survive");
            System.loadLibrary("poser_mpfit");
            System.loadLibrary("disambiguator_statebased");
            System.loadLibrary("driver_global_scene_solver");
            System.loadLibrary("driver_vive");
            System.loadLibrary("pimax_lighthouse_native");
            loaded = true;
        } catch (Throwable failure) {
            error = failure.toString();
            Log.e(TAG, "Could not load native tracking stack", failure);
        }
        LIBRARIES_LOADED = loaded;
        LOAD_ERROR = error;
    }

    private volatile boolean running;
    private final PacketStreamServer packetServer;

    NativeTrackingBridge(PacketStreamServer packetServer) {
        this.packetServer = packetServer;
    }

    boolean start(String configDirectory) {
        if (!LIBRARIES_LOADED) return false;
        try {
            running = nativeStart(configDirectory);
        } catch (Throwable failure) {
            Log.e(TAG, "Could not start native tracking", failure);
            running = false;
        }
        return running;
    }

    boolean isRunning() {
        return running && nativeIsRunning();
    }

    int adoptUsbFd(int fileDescriptor) {
        return isRunning() ? nativeAdoptUsbFd(fileDescriptor) : -1;
    }

    void releaseUsbFd(int fileDescriptor) {
        if (running) nativeReleaseUsbFd(fileDescriptor);
    }

    boolean hasUsbFd(int fileDescriptor) {
        return isRunning() && nativeHasUsbFd(fileDescriptor);
    }

    String statusText() {
        if (!LIBRARIES_LOADED) return "Native solver unavailable: " + LOAD_ERROR;
        if (!running) return "Native solver inactive";
        try {
            return nativeStatus();
        } catch (Throwable failure) {
            return "Native solver status error: " + failure;
        }
    }

    @SuppressWarnings("unused") // Called by the native libsurvive pose callback.
    private void publishNativePose(int source, long lighthouseTimecode,
                                   double x, double y, double z,
                                   double qw, double qx, double qy, double qz) {
        if (running && packetServer != null) {
            packetServer.publishTrackedPose(source, lighthouseTimecode,
                    x, y, z, qw, qx, qy, qz);
        }
    }

    @SuppressWarnings("unused") // Called by the native libsurvive button callback and state heartbeat.
    private void publishNativeControllerInput(int source, int eventType, int buttons, int touches,
                                              int battery, int connected, double[] axes) {
        if (running && packetServer != null) {
            packetServer.publishControllerInput(source, eventType, buttons, touches,
                    battery, connected, axes);
        }
    }

    @Override
    public void close() {
        if (!running) return;
        running = false;
        nativeStop();
    }

    private native boolean nativeStart(String configDirectory);
    private static native int nativeAdoptUsbFd(int fileDescriptor);
    private static native void nativeReleaseUsbFd(int fileDescriptor);
    private static native boolean nativeHasUsbFd(int fileDescriptor);
    private static native boolean nativeIsRunning();
    private static native String nativeStatus();
    private static native void nativeStop();
}
