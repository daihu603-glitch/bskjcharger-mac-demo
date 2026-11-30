package org.chargestudio;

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
import android.hardware.usb.UsbRequest;
import android.net.Uri;
import android.os.Build;
import android.os.SystemClock;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.TimeoutException;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

public final class UsbHost {
    private static final int VENDOR = 0xffff;
    private static final int APP = 0x0449;
    private static final int BOOT = 0x0448;
    private static final int REPORT_SIZE = 64;
    private static final Set<String> pending = new HashSet<>();
    private static final Set<String> denied = new HashSet<>();
    private static boolean registered;

    private UsbHost() {}

    private static UsbManager manager(Context context) {
        return (UsbManager) context.getSystemService(Context.USB_SERVICE);
    }

    private static boolean supported(UsbDevice device) {
        return device.getVendorId() == VENDOR
                && (device.getProductId() == APP || device.getProductId() == BOOT);
    }

    public static synchronized String devices(Context context) {
        UsbManager manager = manager(context);
        JSONArray rows = new JSONArray();
        if (manager == null)
            return rows.toString();
        var devices = manager.getDeviceList();
        pending.retainAll(devices.keySet());
        denied.retainAll(devices.keySet());
        for (UsbDevice device : devices.values()) {
            if (!supported(device))
                continue;
            String serial = null;
            if (manager.hasPermission(device)) {
                try {
                    serial = device.getSerialNumber();
                } catch (SecurityException ignored) {
                    // The device can detach between the permission check and the read.
                }
            }
            try {
                rows.put(new JSONObject().put("path", device.getDeviceName())
                        .put("boot", device.getProductId() == BOOT)
                        .put("serial", serial == null ? "" : serial));
            } catch (JSONException impossible) {
                throw new IllegalStateException(impossible);
            }
        }
        return rows.toString();
    }

    public static synchronized boolean permissionPending() {
        return !pending.isEmpty();
    }

    public static synchronized void allowRetry() {
        denied.clear();
    }

    private static synchronized void request(Context context, UsbManager manager, UsbDevice device) {
        String path = device.getDeviceName();
        if (pending.contains(path) || denied.contains(path))
            return;
        Context app = context.getApplicationContext();
        String action = app.getPackageName() + ".USB_PERMISSION";
        if (!registered) {
            BroadcastReceiver receiver = new BroadcastReceiver() {
                @Override public void onReceive(Context context, Intent intent) {
                    Uri data = intent.getData();
                    if (data == null)
                        return;
                    String path = data.getQueryParameter("device");
                    synchronized (UsbHost.class) {
                        pending.remove(path);
                        UsbManager current = manager(context);
                        UsbDevice device = current.getDeviceList().get(path);
                        if (device != null && !current.hasPermission(device))
                            denied.add(path);
                    }
                }
            };
            IntentFilter filter = new IntentFilter(action);
            filter.addDataScheme("chargestudio");
            if (Build.VERSION.SDK_INT >= 33)
                app.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
            else
                app.registerReceiver(receiver, filter);
            registered = true;
        }
        Uri uri = new Uri.Builder().scheme("chargestudio").authority("usb")
                .appendQueryParameter("device", path).build();
        Intent intent = new Intent(action, uri).setPackage(app.getPackageName());
        PendingIntent result = PendingIntent.getBroadcast(app, device.getDeviceId(), intent,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_CANCEL_CURRENT);
        pending.add(path);
        try {
            manager.requestPermission(device, result);
        } catch (RuntimeException error) {
            pending.remove(path);
            denied.add(path);
        }
    }

    public static Session open(Context context, String path) {
        UsbManager manager = manager(context);
        UsbDevice device = manager == null ? null : manager.getDeviceList().get(path);
        if (device == null || !supported(device))
            return null;
        if (!manager.hasPermission(device)) {
            request(context, manager, device);
            return null;
        }
        for (int index = 0; index < device.getInterfaceCount(); ++index) {
            UsbInterface iface = device.getInterface(index);
            if (iface.getInterfaceClass() != UsbConstants.USB_CLASS_HID)
                continue;
            UsbEndpoint input = null;
            UsbEndpoint output = null;
            for (int number = 0; number < iface.getEndpointCount(); ++number) {
                UsbEndpoint endpoint = iface.getEndpoint(number);
                if (endpoint.getType() != UsbConstants.USB_ENDPOINT_XFER_INT
                        || endpoint.getMaxPacketSize() < REPORT_SIZE)
                    continue;
                if (endpoint.getDirection() == UsbConstants.USB_DIR_IN)
                    input = endpoint;
                else
                    output = endpoint;
            }
            if (input == null)
                continue;
            UsbDeviceConnection connection;
            try {
                connection = manager.openDevice(device);
            } catch (SecurityException error) {
                return null;
            }
            if (connection == null)
                return null;
            if (connection.claimInterface(iface, true))
                return new Session(connection, iface, input, output);
            connection.close();
        }
        return null;
    }

    public static final class Session {
        private final UsbDeviceConnection connection;
        private final UsbInterface iface;
        private final UsbEndpoint input;
        private final UsbEndpoint output;
        private final ArrayDeque<byte[]> received = new ArrayDeque<>();
        private UsbRequest readRequest;
        private ByteBuffer readBuffer;
        private boolean closed;

        private Session(UsbDeviceConnection connection, UsbInterface iface,
                        UsbEndpoint input, UsbEndpoint output) {
            this.connection = connection;
            this.iface = iface;
            this.input = input;
            this.output = output;
        }

        public synchronized void close() {
            if (closed)
                return;
            closed = true;
            if (readRequest != null) {
                readRequest.cancel();
                readRequest.close();
                readRequest = null;
            }
            connection.releaseInterface(iface);
            connection.close();
        }

        private void completeRead() {
            readBuffer.flip();
            byte[] data = new byte[readBuffer.remaining()];
            readBuffer.get(data);
            received.add(data);
            readRequest.close();
            readRequest = null;
        }

        public synchronized byte[] read(int timeout) {
            if (closed)
                return null;
            if (!received.isEmpty())
                return received.removeFirst();
            try {
                if (readRequest == null) {
                    readBuffer = ByteBuffer.allocateDirect(input.getMaxPacketSize());
                    readRequest = new UsbRequest();
                    if (!readRequest.initialize(connection, input) || !readRequest.queue(readBuffer)) {
                        close();
                        return null;
                    }
                }
                if (connection.requestWait(Math.max(timeout, 0)) != readRequest) {
                    close();
                    return null;
                }
                completeRead();
                return received.removeFirst();
            } catch (TimeoutException timeoutExpired) {
                return new byte[0];
            } catch (RuntimeException detached) {
                close();
                return null;
            }
        }

        public synchronized boolean write(byte[] data) {
            if (closed || data.length != REPORT_SIZE)
                return false;
            if (output == null)
                return connection.controlTransfer(0x21, 0x09, 0x0200, iface.getId(),
                        data, data.length, 1000) == data.length;
            UsbRequest request = new UsbRequest();
            boolean completed = false;
            try {
                ByteBuffer buffer = ByteBuffer.allocateDirect(data.length);
                buffer.put(data).flip();
                if (!request.initialize(connection, output) || !request.queue(buffer))
                    return false;
                long deadline = SystemClock.elapsedRealtime() + 1000;
                while (SystemClock.elapsedRealtime() < deadline) {
                    UsbRequest result = connection.requestWait(
                            Math.max(1, deadline - SystemClock.elapsedRealtime()));
                    if (result == request) {
                        completed = true;
                        return buffer.position() == data.length;
                    }
                    if (result == null || result != readRequest)
                        break;
                    completeRead();
                }
                return false;
            } catch (TimeoutException | RuntimeException error) {
                return false;
            } finally {
                if (!completed)
                    request.cancel();
                request.close();
                if (!completed)
                    close();
            }
        }
    }
}
