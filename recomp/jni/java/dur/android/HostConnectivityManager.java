package dur.android;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkInfo;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.util.Enumeration;
import java.util.Locale;

/**
 * ConnectivityManager of the host: the network state is the PC's own, read from the
 * Windows network interfaces each time it is asked, the way Android reports the
 * device's. A network is connected when an interface is up, is not a loopback or
 * virtual adapter, and carries a routable (not link-local) address. Its type is Wi-Fi
 * for a wireless adapter and Ethernet otherwise; with no such interface there is no
 * active network (null), as on a device in airplane mode. Callers (SDK "is there a
 * network?" checks before login) then reach the servers, or fail, for real.
 * Methods not overridden here run the framework's code, which has no connectivity
 * service behind it; the ones the host has seen used report themselves.
 */
final class HostConnectivityManager extends ConnectivityManager {
    HostConnectivityManager(Context context) {
        // the framework requires a service object; every call that reaches it (methods not
        // overridden here) reports itself as unimplemented instead of answering
        super(context, (android.net.IConnectivityManager) java.lang.reflect.Proxy.newProxyInstance(
                android.net.IConnectivityManager.class.getClassLoader(),
                new Class<?>[] { android.net.IConnectivityManager.class },
                (proxy, method, args) -> {
                    if (method.getDeclaringClass() == Object.class)
                        return method.getName().equals("hashCode") ? System.identityHashCode(proxy)
                             : method.getName().equals("equals") ? proxy == args[0] : "HostConnectivityService";
                    throw Unimplemented.report("IConnectivityManager." + method.getName()
                            + ": the host ConnectivityManager answers getActiveNetworkInfo/getNetworkInfo/"
                            + "getAllNetworkInfo/isActiveNetworkMetered only");
                }));
    }

    /** Wi-Fi / Ethernet interface carrying a routable address, or null. */
    private static NetworkInterface activeInterface() {
        try {
            NetworkInterface wired = null;
            for (Enumeration<NetworkInterface> e = NetworkInterface.getNetworkInterfaces(); e != null && e.hasMoreElements(); ) {
                NetworkInterface ni = e.nextElement();
                if (!ni.isUp() || ni.isLoopback() || ni.isVirtual() || ni.isPointToPoint() && !routable(ni))
                    continue;
                String label = (ni.getDisplayName() + " " + ni.getName()).toLowerCase(Locale.ROOT);
                // Hyper-V / VirtualBox / VMware / WSL host-only adapters are not a way out
                if (label.contains("hyper-v") || label.contains("virtualbox") || label.contains("vmware")
                        || label.contains("vethernet") || label.contains("wsl") || label.contains("loopback"))
                    continue;
                if (!routable(ni))
                    continue;
                if (wireless(ni))
                    return ni;
                if (wired == null)
                    wired = ni;
            }
            return wired;
        } catch (java.net.SocketException e) {
            android.util.Log.w("dur-host", "ConnectivityManager: Windows network interfaces not readable: " + e);
            return null;
        }
    }

    private static boolean routable(NetworkInterface ni) {
        for (Enumeration<InetAddress> a = ni.getInetAddresses(); a.hasMoreElements(); ) {
            InetAddress ip = a.nextElement();
            if (ip.isLoopbackAddress() || ip.isLinkLocalAddress() || ip.isAnyLocalAddress())
                continue;
            if (ip instanceof Inet4Address || ip instanceof Inet6Address)
                return true;
        }
        return false;
    }

    private static boolean wireless(NetworkInterface ni) {
        String label = (ni.getDisplayName() + " " + ni.getName()).toLowerCase(Locale.ROOT);
        return label.contains("wi-fi") || label.contains("wifi") || label.contains("wireless")
                || label.contains("wlan") || label.contains("802.11");
    }

    private static NetworkInfo info(NetworkInterface ni) {
        boolean wifi = wireless(ni);
        NetworkInfo info = new NetworkInfo(wifi ? TYPE_WIFI : TYPE_ETHERNET, 0, wifi ? "WIFI" : "ETHERNET", "");
        info.setIsAvailable(true);
        info.setDetailedState(NetworkInfo.DetailedState.CONNECTED, null, null);
        return info;
    }

    @Override public NetworkInfo getActiveNetworkInfo() {
        NetworkInterface ni = activeInterface();
        return ni == null ? null : info(ni);
    }

    @Override public NetworkInfo getNetworkInfo(int networkType) {
        NetworkInterface ni = activeInterface();
        if (ni == null)
            return null;
        NetworkInfo info = info(ni);
        return info.getType() == networkType ? info : null;
    }

    @Override public NetworkInfo[] getAllNetworkInfo() {
        NetworkInfo active = getActiveNetworkInfo();
        return active == null ? new NetworkInfo[0] : new NetworkInfo[] { active };
    }

    /** Wi-Fi and Ethernet, the only types reported, are unmetered on Android by default. */
    @Override public boolean isActiveNetworkMetered() {
        return false;
    }

    @Override public Network getActiveNetwork() {
        throw Unimplemented.report("ConnectivityManager.getActiveNetwork: the host reports NetworkInfo only "
                + "(getActiveNetworkInfo); Network/NetworkCapabilities objects are not modelled");
    }

    @Override public android.net.NetworkCapabilities getNetworkCapabilities(Network network) {
        throw Unimplemented.report("ConnectivityManager.getNetworkCapabilities: Network objects are not modelled");
    }

    @Override public void registerDefaultNetworkCallback(NetworkCallback callback) {
        throw Unimplemented.report("ConnectivityManager.registerDefaultNetworkCallback: network change callbacks are not delivered");
    }
}
