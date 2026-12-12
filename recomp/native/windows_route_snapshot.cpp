// Read-only Windows route observer. Stdout is a bounded protocol of interface
// indexes, media types and metrics for the host ConnectivityManager.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include <cstdio>
#include <memory>
#include <unordered_map>

#pragma comment(lib, "iphlpapi.lib")

int main()
{
    MIB_IF_TABLE2* interfaces = nullptr;
    if (const auto error = GetIfTable2(&interfaces); error != NO_ERROR)
    {
        fprintf(stderr, "GetIfTable2: %lu\n", error);
        return 2;
    }
    auto freeTable = [](void* table) { FreeMibTable(table); };
    const std::unique_ptr<MIB_IF_TABLE2, decltype(freeTable)> interfaceOwner(interfaces, freeTable);
    MIB_IPFORWARD_TABLE2* routes = nullptr;
    if (const auto error = GetIpForwardTable2(AF_UNSPEC, &routes); error != NO_ERROR)
    {
        fprintf(stderr, "GetIpForwardTable2: %lu\n", error);
        return 3;
    }
    const std::unique_ptr<MIB_IPFORWARD_TABLE2, decltype(freeTable)> routeOwner(routes, freeTable);

    std::unordered_map<NET_IFINDEX, NET_LUID> up;
    for (ULONG i = 0; i < interfaces->NumEntries; ++i)
    {
        const auto& row = interfaces->Table[i];
        if (row.OperStatus != IfOperStatusUp || row.Type == IF_TYPE_SOFTWARE_LOOPBACK || !row.InterfaceIndex)
            continue;
        if (!up.emplace(row.InterfaceIndex, row.InterfaceLuid).second)
            return 4;
        printf("IF|%lu|%u\n", row.InterfaceIndex, static_cast<unsigned>(row.PhysicalMediumType));
    }
    for (ULONG i = 0; i < routes->NumEntries; ++i)
    {
        const auto& route = routes->Table[i];
        const auto family = route.DestinationPrefix.Prefix.si_family;
        const auto adapter = up.find(route.InterfaceIndex);
        if (route.DestinationPrefix.PrefixLength != 0 || adapter == up.end() ||
            adapter->second.Value != route.InterfaceLuid.Value || (family != AF_INET && family != AF_INET6))
            continue;
        MIB_IPINTERFACE_ROW binding{};
        InitializeIpInterfaceEntry(&binding);
        binding.Family = family;
        binding.InterfaceLuid = route.InterfaceLuid;
        if (const auto error = GetIpInterfaceEntry(&binding); error != NO_ERROR)
        {
            fprintf(stderr, "GetIpInterfaceEntry: %lu\n", error);
            return 5;
        }
        if (binding.Connected)
            printf("ROUTE|%d|%lu|%llu\n", family == AF_INET ? 4 : 6, route.InterfaceIndex,
                static_cast<unsigned long long>(route.Metric) + binding.Metric);
    }
    puts("END");
    return fflush(stdout) == 0 ? 0 : 6;
}
