package dur.android;

import android.hardware.display.IDisplayManager;
import android.hardware.display.IDisplayManagerCallback;
import android.hardware.display.DisplayManager;
import android.hardware.display.DisplayManagerGlobal;
import android.os.Binder;
import android.os.IBinder;
import android.view.Display;
import java.lang.reflect.Proxy;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.*;
import java.util.function.Supplier;

/** Limited, process-local read-only desktop display service for independent host applications. */
final class HostDisplayEventService implements AutoCloseable {
    private static final long ADDED = DisplayManager.EVENT_FLAG_DISPLAY_ADDED;
    private static final long REMOVED = DisplayManager.EVENT_FLAG_DISPLAY_REMOVED;
    private static final long CHANGED = DisplayManager.EVENT_FLAG_DISPLAY_CHANGED;
    private static final long SUPPORTED = ADDED | REMOVED | CHANGED;
    private final Supplier<HostDisplaySnapshot.Geometry> source;
    private final Map<IDisplayManagerCallback,Long> callbacks = new IdentityHashMap<>();
    private final ScheduledExecutorService worker;
    private final IDisplayManager api;
    private HostDisplaySnapshot.Geometry previous;
    private boolean closed;
    HostDisplayEventService(Supplier<HostDisplaySnapshot.Geometry> source, IBinder binder, boolean autoPoll) {
        this.source = Objects.requireNonNull(source);
        previous = source.get();
        api = (IDisplayManager) Proxy.newProxyInstance(IDisplayManager.class.getClassLoader(), new Class<?>[]{IDisplayManager.class}, (p,m,a)->switch(m.getName()) {
            case "asBinder" -> binder;
            case "toString" -> "HostDisplayEventService (local desktop)";
            case "hashCode" -> System.identityHashCode(p);
            case "equals" -> p == a[0];
            case "getDisplayIds" -> source.get() == null ? new int[0] : new int[]{Display.DEFAULT_DISPLAY};
            case "getDisplayInfo" -> (Integer)a[0] == Display.DEFAULT_DISPLAY ? HostDisplaySnapshot.describe(source.get()) : null;
            case "getPreferredWideGamutColorSpaceId" -> android.graphics.ColorSpace.Named.SRGB.ordinal();
            case "getOverlaySupport" -> null;
            case "registerCallback" -> { register((IDisplayManagerCallback)a[0],SUPPORTED); yield null; }
            case "registerCallbackWithEventMask" -> {register((IDisplayManagerCallback)a[0],(Long)a[1]); yield null;}
            default -> throw new UnsupportedOperationException("Local display API not implemented: "+m.getName());
        });
        worker = autoPoll ? Executors.newSingleThreadScheduledExecutor(r -> {Thread t=new Thread(r,"host-display-observer");t.setDaemon(true);return t;}) : null;
        if(worker!=null)worker.scheduleWithFixedDelay(()->{try{poll();}catch(RuntimeException ex){System.err.println("HostDisplay observation failed: "+ex.getClass().getName());}},500,500,TimeUnit.MILLISECONDS);
    }
    IDisplayManager api(){return api;}
    synchronized void register(IDisplayManagerCallback cb,long mask){
        Objects.requireNonNull(cb);
        if(closed)throw new IllegalStateException("Closed");
        if((mask & ~SUPPORTED)!=0)throw new UnsupportedOperationException("Brightness/HDR or unknown event unavailable");
        if(mask==0)callbacks.remove(cb);else callbacks.put(cb,mask);
    }
    void poll(){
        HostDisplaySnapshot.Geometry now=source.get();
        long flag; int event;
        Map<IDisplayManagerCallback,Long> snapshot;
        synchronized(this){
            if(closed||Objects.equals(previous,now))return;
            if(previous==null){flag=ADDED;event=DisplayManagerGlobal.EVENT_DISPLAY_ADDED;}
            else if(now==null){flag=REMOVED;event=DisplayManagerGlobal.EVENT_DISPLAY_REMOVED;}
            else {flag=CHANGED;event=DisplayManagerGlobal.EVENT_DISPLAY_CHANGED;}
            previous=now;
            snapshot=new IdentityHashMap<>(callbacks);
        }
        for(var entry:snapshot.entrySet()){
            synchronized(this){if(closed||(callbacks.getOrDefault(entry.getKey(),0L)&flag)==0)continue;}
            try{entry.getKey().onDisplayEvent(Display.DEFAULT_DISPLAY,event);}
            catch(android.os.RemoteException ex){synchronized(this){callbacks.remove(entry.getKey());}}
            catch(RuntimeException ex){System.err.println("HostDisplay callback failed: "+ex.getClass().getName());}
        }
    }
    /** Requires actual host JNI; does not fabricate Binder handles or remote IPC. Owner must close. */
    static HostDisplayEventService attachToLocalBinder(Binder binder){
        Objects.requireNonNull(binder);
        HostDisplayEventService service=new HostDisplayEventService(HostDisplaySnapshot::observe,binder,true);
        try{binder.attachInterface(service.api,IDisplayManager.Stub.DESCRIPTOR);return service;}
        catch(RuntimeException|Error e){service.close();throw e;}
    }
    @Override public synchronized void close(){closed=true;callbacks.clear();if(worker!=null)worker.shutdownNow();}
}
