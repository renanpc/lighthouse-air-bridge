package com.pimax.lighthousebridge;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.os.SystemClock;
import android.util.Log;

import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

final class PacketStreamServer implements AutoCloseable {
    static final String SOCKET_NAME = "pimax.lighthousebridge.v1";
    static final int SOURCE_LEFT = 1;
    static final int SOURCE_RIGHT = 2;
    static final int SOURCE_HMD_IMU = 3;
    static final int SOURCE_HMD_LIGHT = 4;
    static final int SOURCE_HMD_INPUT = 5;

    private static final String TAG = "PimaxLHBridge";
    private static final int MAGIC = 0x504c4842; // PLHB
    private static final int VERSION = 1;
    private static final int TYPE_HELLO = 1;
    private static final int TYPE_USB_REPORT = 2;
    private static final int TYPE_TRACKED_POSE = 3;
    private static final int TYPE_CONTROLLER_INPUT = 4;
    private static final int TYPE_CLOCK_REPLY = 5;
    private static final long MAX_POSE_QUEUE_AGE_NS = 100_000_000L;
    private static final int MAX_QUEUE = 4096;

    private final ExecutorService worker = Executors.newCachedThreadPool();
    private final List<ClientConnection> clients = new ArrayList<>();
    private final AtomicInteger sequence = new AtomicInteger();
    private final AtomicLong transmitted = new AtomicLong();
    private final AtomicLong dropped = new AtomicLong();
    private volatile boolean running;
    private LocalServerSocket serverSocket;

    void start() throws IOException {
        if (running) return;
        serverSocket = new LocalServerSocket(SOCKET_NAME);
        running = true;
        worker.execute(this::serve);
        Log.i(TAG, "Control socket ready: localabstract:" + SOCKET_NAME);
    }

    void publishUsbReport(int source, int endpointAddress, byte[] data, int count) {
        if (!running || !isClientConnected() || count <= 0) return;
        int length = Math.min(count, data.length);
        byte[] copy = new byte[length];
        System.arraycopy(data, 0, copy, 0, length);
        Frame frame = new Frame(TYPE_USB_REPORT, source, endpointAddress & 0xff, sequence.incrementAndGet(),
                SystemClock.elapsedRealtimeNanos(), copy);
        enqueue(frame);
    }

    void publishTrackedPose(int source, long lighthouseTimecode,
                            double x, double y, double z,
                            double qw, double qx, double qy, double qz) {
        if (!running || !isClientConnected() || source <= 0) return;
        ByteBuffer payload = ByteBuffer.allocate(64).order(ByteOrder.BIG_ENDIAN);
        payload.putLong(lighthouseTimecode);
        payload.putDouble(x).putDouble(y).putDouble(z);
        payload.putDouble(qw).putDouble(qx).putDouble(qy).putDouble(qz);
        enqueue(new Frame(TYPE_TRACKED_POSE, source, 1, sequence.incrementAndGet(),
                SystemClock.elapsedRealtimeNanos(), payload.array()));
    }

    void publishControllerInput(int source, int eventType, int buttons, int touches,
                                int battery, int connected, double[] axes) {
        if (!running || !isClientConnected() || source <= 0 || axes == null || axes.length < 16) return;
        ByteBuffer payload = ByteBuffer.allocate(144).order(ByteOrder.BIG_ENDIAN);
        payload.putInt(buttons);
        payload.putInt(touches);
        payload.putInt(battery);
        payload.putInt(connected != 0 ? 1 : 0);
        for (int index = 0; index < 16; index++) payload.putDouble(axes[index]);
        enqueue(new Frame(TYPE_CONTROLLER_INPUT, source, eventType & 0xff,
                sequence.incrementAndGet(), SystemClock.elapsedRealtimeNanos(), payload.array()));
    }

    private void enqueue(Frame frame) {
        List<ClientConnection> snapshot;
        synchronized (clients) {
            snapshot = new ArrayList<>(clients);
        }
        for (ClientConnection client : snapshot) {
            if (!client.queue.offer(frame)) {
                client.queue.poll();
                client.queue.offer(frame);
                dropped.incrementAndGet();
            }
        }
    }

    boolean isClientConnected() {
        synchronized (clients) {
            return !clients.isEmpty();
        }
    }

    long transmittedCount() {
        return transmitted.get();
    }

    long droppedCount() {
        return dropped.get();
    }

    private void serve() {
        while (running) {
            try {
                LocalSocket accepted = serverSocket.accept();
                ClientConnection client = new ClientConnection(accepted);
                synchronized (clients) {
                    if (clients.size() >= 4) clients.remove(0).close();
                    clients.add(client);
                }
                Log.i(TAG, "Desktop packet client connected");
                worker.execute(() -> handleClient(client));
            } catch (IOException error) {
                if (running) Log.e(TAG, "Packet socket failed", error);
            }
        }
    }

    private void handleClient(ClientConnection client) {
        try {
            worker.execute(() -> readClockProbes(client));
            streamClient(client);
        } catch (IOException error) {
            if (running) Log.i(TAG, "Pose stream client disconnected");
        } finally {
            synchronized (clients) {
                clients.remove(client);
            }
            client.close();
        }
    }

    private void readClockProbes(ClientConnection client) {
        // Old clients never send data. Closing the client socket unblocks this read.
        try {
            DataInputStream input = new DataInputStream(client.socket.getInputStream());
            while (running && !client.closed) {
                long sentQpc = input.readLong();
                long sampledAt = SystemClock.elapsedRealtimeNanos();
                byte[] echo = ByteBuffer.allocate(Long.BYTES).putLong(sentQpc).array();
                client.queue.offer(new Frame(TYPE_CLOCK_REPLY, 0, 0,
                        sequence.incrementAndGet(), sampledAt, echo));
            }
        } catch (IOException ignored) {
            client.close();
        }
    }

    private void streamClient(ClientConnection client) throws IOException {
        DataOutputStream output = new DataOutputStream(
                new BufferedOutputStream(client.socket.getOutputStream(), 32 * 1024));
        byte[] hello = ("{\"protocol\":1,\"clockSync\":true,\"socket\":\"" + SOCKET_NAME + "\"}")
                .getBytes(StandardCharsets.UTF_8);
        writeFrame(output, new Frame(TYPE_HELLO, 0, 0, sequence.incrementAndGet(),
                SystemClock.elapsedRealtimeNanos(), hello));
        output.flush();

        List<Frame> batch = new ArrayList<>(128);
        while (running && !client.closed) {
            Frame first;
            try {
                first = client.queue.poll(500, TimeUnit.MILLISECONDS);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                return;
            }
            if (first == null) continue;
            batch.clear();
            batch.add(first);
            client.queue.drainTo(batch, 127);
            for (Frame frame : batch) {
                if (frame.type == TYPE_TRACKED_POSE
                        && SystemClock.elapsedRealtimeNanos() - frame.monotonicNanos > MAX_POSE_QUEUE_AGE_NS) {
                    dropped.incrementAndGet();
                    continue;
                }
                writeFrame(output, frame);
                transmitted.incrementAndGet();
            }
            output.flush();
        }
    }

    private static void writeFrame(DataOutputStream output, Frame frame) throws IOException {
        output.writeInt(MAGIC);
        output.writeByte(VERSION);
        output.writeByte(frame.type);
        output.writeByte(frame.source);
        output.writeByte(frame.flags);
        output.writeInt(frame.sequence);
        output.writeLong(frame.monotonicNanos);
        output.writeShort(frame.payload.length);
        output.write(frame.payload);
    }

    @Override
    public synchronized void close() {
        running = false;
        synchronized (clients) {
            for (ClientConnection client : clients) client.close();
            clients.clear();
        }
        if (serverSocket != null) {
            try {
                serverSocket.close();
            } catch (IOException ignored) {
            }
            serverSocket = null;
        }
        worker.shutdownNow();
    }

    private static final class ClientConnection implements AutoCloseable {
        final LocalSocket socket;
        final ArrayBlockingQueue<Frame> queue = new ArrayBlockingQueue<>(MAX_QUEUE);
        volatile boolean closed;

        ClientConnection(LocalSocket socket) {
            this.socket = socket;
        }

        @Override
        public void close() {
            if (closed) return;
            closed = true;
            queue.clear();
            try {
                socket.close();
            } catch (IOException ignored) {
            }
        }
    }

    private static final class Frame {
        final int type;
        final int source;
        final int flags;
        final int sequence;
        final long monotonicNanos;
        final byte[] payload;

        Frame(int type, int source, int flags, int sequence, long monotonicNanos, byte[] payload) {
            this.type = type;
            this.source = source;
            this.flags = flags;
            this.sequence = sequence;
            this.monotonicNanos = monotonicNanos;
            this.payload = payload;
        }
    }
}
