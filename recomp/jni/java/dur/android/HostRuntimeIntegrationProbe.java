package dur.android;

import android.app.ActivityManager;
import android.content.Context;
import android.content.pm.PackageManager;
import android.hardware.display.DisplayManagerGlobal;
import android.hardware.display.IDisplayManager;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.ServiceManager;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

/** Opt-in, process-local integration for an independently owned test app only. */
public final class HostRuntimeIntegrationProbe {
    public static final String TEST_PACKAGE = "org.unityrecomp.runtimeprobe";
    private static final AtomicBoolean STARTED = new AtomicBoolean();
    private static volatile HostDisplayEventService displayOwner;
    private HostRuntimeIntegrationProbe() {}
    public static void launch(Context context) {
        if (context == null || !TEST_PACKAGE.equals(context.getPackageName()) || !STARTED.compareAndSet(false,true)) return;
        Thread t = new Thread(() -> run(context), "runtime-v6-integration");
        t.setDaemon(true);
        t.start();
    }
    @FunctionalInterface private interface Check { String run() throws Exception; }
    private static void log(String message) { System.err.println("[RuntimeV6] " + message); }
    private static void check(String name, Check body) {
        try { log(name + ": " + body.run()); }
        catch (Exception | LinkageError e) { log(name + ": BLOCKED " + e.getClass().getName() + " " + e.getMessage()); }
    }
    private static void require(boolean ok, String reason) { if(!ok) throw new IllegalStateException(reason); }
    private static void run(Context context) {
        log("BEGIN own test app; no game, no authentication or remote requests");
        check("Log JNI", () -> "PASS isLoggable returned " + android.util.Log.isLoggable("RuntimeV6", android.util.Log.INFO));
        check("Parcel JNI", () -> {
            Parcel p=Parcel.obtain();
            try {p.writeInt(123456);p.writeString("probe");p.setDataPosition(0);
                require(p.readInt()==123456 && "probe".equals(p.readString()),"Parcel round-trip mismatch"); return "PASS local round-trip";
            } finally {p.recycle();}
        });
        check("Binder JNI", () -> {
            Binder b=new Binder(){@Override protected boolean onTransact(int code,Parcel data,Parcel reply,int flags){
                if(code!=IBinder.FIRST_CALL_TRANSACTION)return false; reply.writeInt(data.readInt()+1); return true;
            }};
            Parcel request=Parcel.obtain(), response=Parcel.obtain();
            try {request.writeInt(41);require(b.transact(IBinder.FIRST_CALL_TRANSACTION,request,response,0),"transact returned false");
                response.setDataPosition(0);require(response.readInt()==42,"reply mismatch");return "PASS in-process transact (not cross-process IPC)";
            } finally {request.recycle();response.recycle();}
        });
        check("Looper JNI", () -> {
            Looper main=Looper.getMainLooper();require(main!=null,"main Looper unavailable");
            CountDownLatch done=new CountDownLatch(1);AtomicBoolean correct=new AtomicBoolean();
            require(new Handler(main).post(()->{correct.set(Thread.currentThread()==main.getThread());done.countDown();}),"Handler rejected post");
            require(done.await(5,TimeUnit.SECONDS)&&correct.get(),"main-thread dispatch failed or timed out");return "PASS Handler delivered on actual main Looper";
        });
        check("ServiceManager display registration", () -> {
            IBinder existing=ServiceManager.checkService("display");
            if(existing!=null)return "SKIP existing service preserved";
            Binder b=new Binder();HostDisplayEventService candidate=HostDisplayEventService.attachToLocalBinder(b);
            // Keep ownership until the test process exits. Never replace an existing system service.
            displayOwner=candidate;
            ServiceManager.addService("display",b);
            require(ServiceManager.getService("display")==b,"registered service not returned");
            require(IDisplayManager.Stub.asInterface(b)==candidate.api(),"AIDL local lookup mismatch");
            return "PASS service registered and resolved in the test process";
        });
        check("DisplayManagerGlobal", () -> {
            DisplayManagerGlobal global=DisplayManagerGlobal.getInstance();require(global!=null,"no display service");
            int[] ids=global.getDisplayIds();
            if(ids.length==0)return "UNKNOWN geometry unavailable; no display fabricated";
            var info=global.getDisplayInfo(ids[0]);require(info!=null,"display disappeared");
            return "PASS framework query " + info.logicalWidth + "x" + info.logicalHeight;
        });
        check("ActivityManager real service", () -> {
            if(ServiceManager.checkService("activity")==null)return "UNAVAILABLE; no Android activity service";
            ActivityManager.RunningAppProcessInfo info=new ActivityManager.RunningAppProcessInfo();
            ActivityManager.getMyMemoryState(info);return "PASS returned process memory state; fields not independently validated";
        });
        check("Google Play package presence only", () -> {
            PackageManager pm=context.getPackageManager();
            return "OBSERVED Play Store=" + present(pm,"com.android.vending") + ", GMS=" + present(pm,"com.google.android.gms") + "; no authentication or certification test";
        });
        log("END; inspect individual results; no claim of full IPC or game compatibility");
    }
    private static boolean present(PackageManager pm,String name) {
        try {pm.getPackageInfo(name,0);return true;} catch(PackageManager.NameNotFoundException e){return false;}
    }
}
