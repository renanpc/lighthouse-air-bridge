package com.pimax.lighthousebridge;

import android.os.IBinder;
import android.os.Parcel;
import android.util.Log;

import java.lang.reflect.Method;

final class PmxHwBridge {
    private static final String TAG = "PimaxLHBridge";
    private static final String SERVICE = "pmx_hw";
    private static final String DESCRIPTOR = "android.app.pmx.IPmxHwManager";
    private static final int TRANSACTION_ENABLE_LIGHTHOUSE = 14;

    private PmxHwBridge() {}

    static boolean enableLighthouse(boolean enabled) throws Exception {
        Class<?> serviceManager = Class.forName("android.os.ServiceManager");
        Method getService = serviceManager.getDeclaredMethod("getService", String.class);
        getService.setAccessible(true);
        IBinder binder = (IBinder) getService.invoke(null, SERVICE);
        if (binder == null) {
            throw new IllegalStateException("pmx_hw service is unavailable");
        }

        Parcel request = Parcel.obtain();
        Parcel response = Parcel.obtain();
        try {
            request.writeInterfaceToken(DESCRIPTOR);
            request.writeInt(enabled ? 1 : 0);
            if (!binder.transact(TRANSACTION_ENABLE_LIGHTHOUSE, request, response, 0)) {
                throw new IllegalStateException("pmx_hw rejected Lighthouse transaction");
            }
            response.readException();
            boolean result = response.readInt() != 0;
            Log.i(TAG, "enableLighthouse(" + enabled + ")=" + result);
            return result;
        } finally {
            response.recycle();
            request.recycle();
        }
    }
}
