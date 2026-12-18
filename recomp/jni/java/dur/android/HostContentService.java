package dur.android;

import android.content.ContentResolver;
import android.database.IContentObserver;
import android.net.Uri;
import android.os.IBinder;
import android.os.RemoteException;
import android.os.UserHandle;
import android.util.Log;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * The "content" binder service (IContentService) of the host: the content observers
 * of ContentResolver.registerContentObserver / notifyChange (Settings, DeviceConfig,
 * the app's own providers). The process is the only one there is, so the observers
 * are its own; they are matched to a change as ContentService's ObserverNode does
 * (authority and path segments; an observer of an ancestor only with
 * notifyForDescendants; a change of an ancestor reaches the observers below it unless
 * NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS) and called on a thread of their own, since
 * IContentObserver is a oneway interface. Sync status is not part of the host.
 */
final class HostContentService extends dur.android.gen.DurIContentServiceBase {
    private record Entry(Uri uri, List<String> segments, boolean descendants, IContentObserver observer, int user) {}

    private final List<Entry> observers = new ArrayList<>();
    private final ExecutorService delivery = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "ContentService");
        t.setDaemon(true);
        return t;
    });

    private static List<String> segments(Uri uri) {
        List<String> s = new ArrayList<>();
        s.add(uri.getAuthority() != null ? uri.getAuthority() : "");
        s.addAll(uri.getPathSegments());
        return s;
    }

    @Override public void registerContentObserver(Uri uri, boolean notifyForDescendants, IContentObserver observer,
            int userHandle, int targetSdkVersion) {
        if (observer == null || uri == null)
            throw new IllegalArgumentException("You must pass a valid uri and observer");
        synchronized (observers) {
            observers.add(new Entry(uri, segments(uri), notifyForDescendants, observer, userHandle));
        }
    }

    @Override public void unregisterContentObserver(IContentObserver observer) {
        if (observer == null)
            throw new IllegalArgumentException("You must pass a valid observer");
        IBinder binder = observer.asBinder();
        synchronized (observers) {
            observers.removeIf(e -> e.observer.asBinder() == binder);
        }
    }

    @Override public void notifyChange(Uri[] uris, IContentObserver observer, boolean observerWantsSelfNotifications,
            int flags, int userHandle, int targetSdkVersion, String callingPackage) {
        IBinder self = observer != null ? observer.asBinder() : null;
        // observer -> (selfChange, uris), in registration order, as ObserverCollector groups them
        Map<IContentObserver, List<Uri>> changed = new LinkedHashMap<>();
        Map<IContentObserver, Boolean> selfChange = new LinkedHashMap<>();
        synchronized (observers) {
            for (Uri uri : uris) {
                List<String> target = segments(uri);
                for (Entry e : observers) {
                    boolean isSelf = e.observer.asBinder() == self;
                    if (isSelf && !observerWantsSelfNotifications)
                        continue;
                    if (e.user != UserHandle.USER_ALL && userHandle != UserHandle.USER_ALL && e.user != userHandle)
                        continue;
                    if (!matches(e, target, flags))
                        continue;
                    changed.computeIfAbsent(e.observer, o -> new ArrayList<>()).add(uri);
                    selfChange.put(e.observer, isSelf);
                }
            }
        }
        for (var c : changed.entrySet()) {
            IContentObserver target = c.getKey();
            Uri[] list = c.getValue().toArray(new Uri[0]);
            boolean self1 = selfChange.get(target);
            delivery.execute(() -> {
                try {
                    target.onChangeEtc(self1, list, flags, userHandle);
                } catch (RemoteException | RuntimeException e) {
                    Log.w("ContentService", "Content observer failed for " + list[0], e);
                }
            });
        }
    }

    /** ObserverNode.collectObserversLocked for one registration. */
    private static boolean matches(Entry e, List<String> changed, int flags) {
        List<String> registered = e.segments;
        int common = Math.min(registered.size(), changed.size());
        for (int i = 0; i < common; i++)
            if (!registered.get(i).equals(changed.get(i)))
                return false;
        if (registered.size() < changed.size())  // an ancestor of the change
            return e.descendants;
        // the node of the change, or below it (a change of an ancestor)
        return (flags & ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS) == 0 || !e.descendants;
    }
}
