package android.app;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.service.notification.StatusBarNotification;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;

/** Registers app-local notification channels. The host has no notification delivery service. */
public final class DurHostNotificationManager extends NotificationManager {
    private final Map<String, NotificationChannel> channels = new ConcurrentHashMap<>();

    public DurHostNotificationManager(Context context) {
        super(context, new Handler(Looper.getMainLooper()));
    }

    @Override public void createNotificationChannel(NotificationChannel channel) {
        Objects.requireNonNull(channel, "channel");
        if (channel.getId() == null || channel.getId().isEmpty())
            throw new IllegalArgumentException("Notification channel ID is empty");
        channels.compute(channel.getId(), (id, previous) -> {
            if (previous == null)
                return channel;
            previous.setName(channel.getName());
            previous.setDescription(channel.getDescription());
            return previous;
        });
    }

    @Override public void createNotificationChannels(List<NotificationChannel> channels) {
        channels.forEach(this::createNotificationChannel);
    }

    @Override public NotificationChannel getNotificationChannel(String id) {
        return channels.get(id);
    }

    @Override public List<NotificationChannel> getNotificationChannels() {
        return new ArrayList<>(channels.values());
    }

    @Override public void deleteNotificationChannel(String id) {
        channels.remove(id);
    }

    @Override public boolean areNotificationsEnabled() {
        return false;
    }

    @Override public StatusBarNotification[] getActiveNotifications() {
        return new StatusBarNotification[0];
    }
}
