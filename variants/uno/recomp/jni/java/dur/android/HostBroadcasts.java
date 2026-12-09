package dur.android;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.os.Handler;
import android.os.Looper;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Objects;

/** Broadcast delivery between components running in the same hosted Android process. */
final class HostBroadcasts {
    private final HostContext context;
    private final IdentityHashMap<BroadcastReceiver, List<Registration>> receivers = new IdentityHashMap<>();

    private record Registration(BroadcastReceiver receiver, IntentFilter filter, String permission, Handler scheduler) {}

    HostBroadcasts(HostContext context) {
        this.context = context;
    }

    synchronized Intent register(BroadcastReceiver receiver, IntentFilter filter, String permission, Handler scheduler, int flags) {
        Objects.requireNonNull(filter, "filter");
        int visibility = Context.RECEIVER_EXPORTED | Context.RECEIVER_NOT_EXPORTED;
        if ((flags & visibility) == visibility)
            throw new IllegalArgumentException("Conflicting receiver visibility flags");
        if (receiver != null) {
            Handler target = scheduler != null ? scheduler : new Handler(Looper.getMainLooper());
            var registration = new Registration(receiver, new IntentFilter(filter), permission, target);
            receivers.computeIfAbsent(receiver, ignored -> new ArrayList<>()).add(registration);
        }
        // No sticky broadcast is present in this process.
        return null;
    }

    synchronized void unregister(BroadcastReceiver receiver) {
        if (receivers.remove(receiver) == null)
            throw new IllegalArgumentException("Receiver not registered: " + receiver);
    }

    synchronized void send(Intent intent, String permission) {
        Objects.requireNonNull(intent, "intent");
        String target = intent.getPackage();
        if (intent.getComponent() != null || (target != null && !context.getPackageName().equals(target)) ||
                !allowed(permission))
            return;
        for (var list : receivers.values()) {
            for (Registration entry : list) {
                if (allowed(entry.permission()) && entry.filter().match(intent.getAction(), intent.getType(),
                        intent.getScheme(), intent.getData(), intent.getCategories(), "dur-host") >= 0) {
                    Intent delivery = new Intent(intent);
                    entry.scheduler().post(() -> deliver(entry, delivery));
                }
            }
        }
    }

    private boolean allowed(String permission) {
        return permission == null || context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED;
    }

    private void deliver(Registration entry, Intent intent) {
        synchronized (this) {
            List<Registration> registrations = receivers.get(entry.receiver());
            if (registrations == null || !registrations.contains(entry))
                return;
        }
        entry.receiver().onReceive(context, intent);
    }
}
