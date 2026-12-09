// Unity 2018, legacy .NET 3.5 profile: libil2cpp's LinuxNetworkInterface icalls
// (System.Net.NetworkInformation on the Android BCL) call the Xamarin.Android
// getifaddrs replacement (external/xamarin-android/xamarin_getifaddrs.c), which
// reads interfaces through Linux netlink sockets. Windows has no netlink, so the
// call fails the way getifaddrs fails where the facility is missing: -1, errno
// ENOSYS, no list. The managed side then raises its NetworkInformationException.
// Not implemented: a list built from GetAdaptersAddresses.
#include <cerrno>
#include <cstdio>

extern "C"
{
    struct _monodroid_ifaddrs;

    void _monodroid_getifaddrs_init(void) {}

    int _monodroid_getifaddrs(_monodroid_ifaddrs** ifap)
    {
        static bool reported = false;
        if (!reported)
        {
            reported = true;
            fprintf(stderr, "UnityRecomp: getifaddrs (LinuxNetworkInterface) is not available on Windows: ENOSYS\n");
        }
        if (ifap)
            *ifap = nullptr;
        errno = ENOSYS;
        return -1;
    }

    void _monodroid_freeifaddrs(_monodroid_ifaddrs*) {}
}
