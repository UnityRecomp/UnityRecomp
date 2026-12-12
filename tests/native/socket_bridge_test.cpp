// Standalone loopback test of the native libc bridge, with no guest image.
#include "../../recomp/native/native_libc.cpp"

void recomp::NativeLog(const char*, ...) {}
void recomp::NativeFatal(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    exit(1);
}
recomp::Function recomp::FindFunction(uint64_t) { abort(); }
void recomp::EnterGuest(Function, Ctx&) { abort(); }
bool recomp::HybridCanRun(uint64_t) { abort(); }
uint64_t recomp::HybridThunk(uint64_t) { abort(); }
bool recomp::RunGuestAt(uint64_t, Ctx&) { abort(); }
bool recomp::GuestRunnable(uint64_t) { abort(); }
std::wstring recomp::NativeImagePath() { abort(); }
void recomp::SetGuestStackPointer(uint64_t sp)
{
    if (sp != 0) abort();
}
uint64_t recomp::g_imageBase = 0;
uint64_t recomp::g_imageSize = 0;

namespace
{
    void Check(bool condition, const char* message)
    {
        if (!condition)
        {
            fprintf(stderr, "FAIL: %s\n", message);
            exit(1);
        }
        printf("PASS: %s\n", message);
    }
}

int main()
{
    using namespace recomp;
    setvbuf(stdout, nullptr, _IONBF, 0);
    GuestAddrinfo hints{};
    hints.family = AF_INET;
    hints.socktype = SOCK_STREAM;
    hints.flags = 4;  // AI_NUMERICHOST
    GuestAddrinfo* resolved = nullptr;
    Check(Getaddrinfo("127.0.0.1", nullptr, &hints, &resolved) == 0 &&
        resolved && resolved->family == AF_INET, "guest getaddrinfo resolves IPv4 loopback");
    Freeaddrinfo(resolved);
    resolved = &hints;
    Check(Getaddrinfo("invalid", nullptr, &hints, &resolved) != 0 && resolved == nullptr,
        "numeric-only resolution fails with an empty result");
    Check(Getaddrinfo("127.0.0.1", nullptr, &hints, nullptr) == 4,
        "DNS bridge rejects a missing result pointer");

    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int endpointSize = sizeof endpoint;
    Check(listener != INVALID_SOCKET &&
        bind(listener, reinterpret_cast<sockaddr*>(&endpoint), endpointSize) == 0 &&
        listen(listener, 1) == 0 &&
        getsockname(listener, reinterpret_cast<sockaddr*>(&endpoint), &endpointSize) == 0,
        "Winsock HTTP fixture listens on loopback");

    const int fd = Socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Check(fd >= 0 && Connect(fd, nullptr, endpointSize) == -1 && t_errno == 14,
        "guest connect rejects a missing address");
    Check(Connect(fd, reinterpret_cast<const uint8_t*>(&endpoint), UINT32_MAX) == -1 && t_errno == 22,
        "guest connect rejects oversized address buffers");
    Check(Connect(fd, reinterpret_cast<const uint8_t*>(&endpoint), 1) == -1 && t_errno == 22,
        "guest connect rejects truncated address families");
    Check(fd >= 0 && Connect(fd, reinterpret_cast<const uint8_t*>(&endpoint), endpointSize) == 0,
        "guest TCP connects to the fixture");
    const SOCKET server = accept(listener, nullptr, nullptr);
    Check(server != INVALID_SOCKET, "fixture accepts guest TCP connection");

    const int64_t timeout[2] = {2, 0};
    Check(Setsockopt(fd, 1, 20, timeout, sizeof timeout) == 0, "guest receive timeout configured");
    const DWORD serverTimeout = 2000;
    Check(setsockopt(server, SOL_SOCKET, SO_RCVTIMEO,
        reinterpret_cast<const char*>(&serverTimeout), sizeof serverTimeout) == 0,
        "fixture receive timeout configured");

    const char request[] = "GET /probe HTTP/1.1\r\nHost: localhost\r\n\r\n";
    for (size_t sent = 0; sent < sizeof request - 1;)
    {
        const auto count = Write(fd, request + sent, sizeof request - 1 - sent);
        if (count <= 0) Check(false, "guest sends HTTP request");
        sent += size_t(count);
    }
    char received[sizeof request - 1]{};
    Check(recv(server, received, sizeof received, MSG_WAITALL) == sizeof received &&
        memcmp(request, received, sizeof received) == 0, "fixture receives HTTP request unchanged");
    const char response[] = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n";
    for (size_t sent = 0; sent < sizeof response - 1;)
    {
        const int count = send(server, response + sent, int(sizeof response - 1 - sent), 0);
        if (count <= 0) Check(false, "fixture sends HTTP 503");
        sent += size_t(count);
    }
    char reply[sizeof response - 1]{};
    for (size_t read = 0; read < sizeof reply;)
    {
        const auto count = Read(fd, reply + read, sizeof reply - read);
        if (count <= 0) Check(false, "guest reads HTTP response");
        read += size_t(count);
    }
    Check(memcmp(response, reply, sizeof reply) == 0, "guest receives real loopback HTTP 503 unchanged");
    closesocket(server);
    closesocket(listener);

    int crt;
    SOCKET hostSocket;
    bool dir;
    Check(LookupFd(fd, crt, hostSocket, dir), "guest fd maps to a Winsock socket");
    const int32_t enabled[2] = {1, 7};
    linger actual{};
    int optionSize = sizeof actual;
    Check(Setsockopt(fd, 1, 13, enabled, sizeof enabled) == 0 &&
        getsockopt(hostSocket, SOL_SOCKET, SO_LINGER, reinterpret_cast<char*>(&actual), &optionSize) == 0 &&
        actual.l_onoff && actual.l_linger == 7, "SO_LINGER preserves the Android delay");
    const int32_t disabled[2] = {0, 7};
    Check(Setsockopt(fd, 1, 13, disabled, sizeof disabled) == 0 &&
        getsockopt(hostSocket, SOL_SOCKET, SO_LINGER, reinterpret_cast<char*>(&actual), &optionSize) == 0 &&
        !actual.l_onoff, "SO_LINGER can be disabled");
    const int32_t tooLong[2] = {1, 65536};
    Check(Setsockopt(fd, 1, 13, tooLong, sizeof tooLong) == -1 && t_errno == 22,
        "SO_LINGER rejects an unrepresentable delay");

    const int64_t oneMicrosecond[2] = {0, 1};
    DWORD actualMs = 0;
    optionSize = sizeof actualMs;
    Check(Setsockopt(fd, 1, 20, oneMicrosecond, sizeof oneMicrosecond) == 0 &&
        getsockopt(hostSocket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&actualMs), &optionSize) == 0 &&
        actualMs == 1, "positive submillisecond timeout remains enabled");
    const int64_t invalidTimeout[2] = {0, 1000000};
    Check(Setsockopt(fd, 1, 20, invalidTimeout, sizeof invalidTimeout) == -1,
        "timeout rejects invalid microseconds");
    const int64_t overflowTimeout[2] = {MAXDWORD, 0};
    Check(Setsockopt(fd, 1, 21, overflowTimeout, sizeof overflowTimeout) == -1 && t_errno == 22,
        "timeout rejects values outside the Winsock range");
    Check(Close(fd) == 0, "guest socket closed");

    const auto pton = LibcImport("inet_pton");
    Check(pton != nullptr, "inet_pton resolves by its guest import name");
    in6_addr ipv6{};
    Ctx call{};
    call.x[0] = 10;  // Android AF_INET6
    call.x[1] = reinterpret_cast<uint64_t>("::1");
    call.x[2] = reinterpret_cast<uint64_t>(&ipv6);
    pton(call);
    Check(call.x[0] == 1 && memcmp(&ipv6, &in6addr_loopback, sizeof ipv6) == 0,
        "inet_pton converts IPv6 using the Android family number");
    call.x[0] = AF_INET;
    call.x[1] = reinterpret_cast<uint64_t>("invalid");
    pton(call);
    Check(call.x[0] == 0, "inet_pton distinguishes malformed addresses");
}
