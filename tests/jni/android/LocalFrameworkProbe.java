package dur.android;

import android.hardware.display.DisplayManager;
import android.hardware.display.DisplayManagerGlobal;
import android.hardware.display.IDisplayManager;
import android.hardware.display.IDisplayManagerCallback;
import android.os.Binder;
import android.os.IBinder;
import android.os.IServiceManager;
import android.os.Parcel;
import android.os.RemoteException;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;

/** Exercises the local, test-only implementations on the Android framework. */
public final class LocalFrameworkProbe {
    private static void check(boolean ok, String description) {
        if (!ok) throw new AssertionError(description);
        System.out.println("PASS " + description);
    }

    public static void run() throws RemoteException {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInt(7);
            data.writeLong(Long.MIN_VALUE + 1);
            data.writeString("ação 😀");
            data.writeString(null);
            data.writeString("");
            check(data.dataPosition() == 44 && data.dataSize() == 44, "Parcel UTF-16 terminators and four-byte padding");
            data.setDataPosition(0);
            data.writeInt(9);
            check(data.dataSize() == 44 && data.dataAvail() == 40, "Parcel overwrite preserves the tail");
            Binder binder = new Binder() {
                @Override protected boolean onTransact(int code, Parcel request, Parcel response, int flags) {
                    if (code != FIRST_CALL_TRANSACTION) return false;
                    check(request.dataPosition() == 0 && request.readInt() == 9 && request.readLong() == Long.MIN_VALUE + 1,
                            "local Binder receives a rewound Parcel with exact numbers");
                    check("ação 😀".equals(request.readString()) && request.readString() == null
                            && "".equals(request.readString()) && request.dataAvail() == 0,
                            "local Binder reads UTF-16, null and empty strings");
                    response.writeInt(42);
                    return true;
                }
            };
            check(binder.transact(IBinder.FIRST_CALL_TRANSACTION, data, reply, 0) && reply.readInt() == 42,
                    "the Binder reply uses a real local round trip and is rewound");
            check(!binder.transact(5, data, reply, 0), "unhandled Binder transaction returns false");
            reply.setDataSize(0);
            check(reply.dataPosition() == 0 && reply.readInt() == 0 && reply.readString() == null,
                    "undersized reads do not consume memory outside the Parcel");
            reply.writeFloat(-0.0f);
            reply.writeDouble(-123.125);
            reply.setDataPosition(0);
            check(Float.floatToRawIntBits(reply.readFloat()) == 0x80000000 &&
                    reply.readDouble() == -123.125 && reply.dataAvail() == 0,
                    "Parcel round-trips floating-point values with sign and alignment");
            reply.setDataSize(4);
            reply.setDataPosition(0);
            check(reply.readDouble() == 0 && reply.dataPosition() == 0,
                    "truncated double leaves the cursor intact");
        } finally {
            data.recycle();
            reply.recycle();
        }
        Parcel reused = Parcel.obtain();
        try {
            check(reused.dataSize() == 0 && reused.dataPosition() == 0, "recycled Parcel has no prior data");
        } finally {
            reused.recycle();
        }

        Binder binder = new Binder();
        IServiceManager registry = IServiceManager.Stub.asInterface(HostServiceManager.contextObject());
        registry.addService("dur.test.local_priority", binder, false, IServiceManager.DUMP_FLAG_PRIORITY_HIGH);
        check(registry.checkService("dur.test.local_priority") == binder, "ServiceManager returns the registered local Binder");
        check(List.of(registry.listServices(IServiceManager.DUMP_FLAG_PRIORITY_HIGH)).contains("dur.test.local_priority")
                && !List.of(registry.listServices(IServiceManager.DUMP_FLAG_PRIORITY_DEFAULT)).contains("dur.test.local_priority"),
                "ServiceManager honors the dump-priority mask");
        var observed = new AtomicReference<HostDisplaySnapshot.Geometry>();
        var events = new ArrayList<Integer>();
        try (var display = new HostDisplayEventService(observed::get, binder, false)) {
            binder.attachInterface(display.api(), IDisplayManager.Stub.DESCRIPTOR);
            var api = IDisplayManager.Stub.asInterface(binder);
            check(api == display.api() && api.getDisplayIds(false).length == 0, "display Binder reports no observed monitor");
            var cb = new IDisplayManagerCallback.Stub() {
                @Override public void onDisplayEvent(int id, int event) { events.add(event); }
            };
            api.registerCallbackWithEventMask(cb, DisplayManager.EVENT_FLAG_DISPLAY_ADDED | DisplayManager.EVENT_FLAG_DISPLAY_REMOVED);
            observed.set(new HostDisplaySnapshot.Geometry(640, 480, 96, 60));
            display.poll();
            check(api.getDisplayInfo(0).logicalWidth == 640 && api.getDisplayInfo(7) == null,
                    "display Binder exposes only the observed fixture geometry");
            observed.set(new HostDisplaySnapshot.Geometry(800, 480, 96, 60));
            display.poll();
            observed.set(null);
            display.poll();
            check(events.equals(List.of(DisplayManagerGlobal.EVENT_DISPLAY_ADDED, DisplayManagerGlobal.EVENT_DISPLAY_REMOVED)),
                    "masked display callback receives only add and remove");
            display.close();
            observed.set(new HostDisplaySnapshot.Geometry(640, 480, 96, 60));
            display.poll();
            check(events.size() == 2, "a closed display observer dispatches no further events");
        }
    }
}
