package dur.android;

import android.hardware.input.IInputDevicesChangedListener;
import android.view.InputDevice;
import android.view.KeyCharacterMap;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * The "input" binder service (IInputManager) of the host: what InputManagerGlobal and
 * KeyCharacterMap.load() ask. Windows keys and the mouse reach the views through the
 * windows the host draws (DurSoftwareDialog), as Android's virtual keyboard, device -1,
 * which every Android device has: that is the one input device. The device list never
 * changes, so registered listeners are kept and never called. Everything else of
 * IInputManager reports itself as not implemented (DurIInputManagerBase).
 */
final class HostInputManager extends dur.android.gen.DurIInputManagerBase {
    private static final InputDevice VIRTUAL_KEYBOARD = new InputDevice.Builder()
            .setId(KeyCharacterMap.VIRTUAL_KEYBOARD)
            .setName("Virtual")
            .setDescriptor("virtual")
            .setSources(InputDevice.SOURCE_KEYBOARD)
            .setKeyboardType(InputDevice.KEYBOARD_TYPE_ALPHABETIC)
            .setKeyCharacterMap(dur.android.natives.android.view.KeyCharacterMapNatives.virtualKeyboard())
            .build();
    private final List<IInputDevicesChangedListener> listeners = new CopyOnWriteArrayList<>();

    /** The service's permission checks are the app's own: its callers are this process. */
    HostInputManager(HostContext context) {
        super(new android.os.PermissionEnforcer(context));
    }

    @Override public int[] getInputDeviceIds() { return new int[] { KeyCharacterMap.VIRTUAL_KEYBOARD }; }

    @Override public InputDevice getInputDevice(int deviceId) {
        return deviceId == KeyCharacterMap.VIRTUAL_KEYBOARD ? VIRTUAL_KEYBOARD : null;
    }

    @Override public void registerInputDevicesChangedListener(IInputDevicesChangedListener listener) {
        if (listener == null)
            throw new IllegalArgumentException("listener must not be null");
        listeners.add(listener);
    }

    /** InputManagerService's persist.input.velocitytracker.strategy; unset, VelocityTracker's default. */
    @Override public String getVelocityTrackerStrategy() {
        String strategy = android.os.SystemProperties.get("persist.input.velocitytracker.strategy", "");
        return strategy.isEmpty() ? null : strategy;
    }
}
