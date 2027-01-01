#include "ipc/pipe_win.h"

#include "core/os.h"

#include <algorithm>
#include <utility>

#include <windows.h>

#include <ntsecapi.h> // RtlGenRandom
#include <sddl.h>

namespace qtx {

namespace {

struct HandleCloser {
    void operator()(void *h) const { CloseHandle(h); }
};
using Handle = std::unique_ptr<void, HandleCloser>;
Handle adopt(HANDLE h) { return Handle(h == INVALID_HANDLE_VALUE ? nullptr : h); }

// What a client needs: read, write and synchronize. FILE_APPEND_DATA is missing, because
// on a pipe it is the right to create further instances.
constexpr DWORD kClientAccess =
    FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE;

std::wstring pipePath(std::string_view id)
{
    return L"\\\\.\\pipe\\qtx-" + std::wstring(id.begin(), id.end());
}

bool validId(std::string_view id)
{
    return id.size() == 32 && std::ranges::all_of(id, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::wstring ownSid()
{
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
        return {};
    const Handle token = adopt(raw);
    alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD bytes = 0;
    wchar_t *text = nullptr;
    if (!GetTokenInformation(token.get(), TokenUser, user, sizeof user, &bytes)
        || !ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER *>(user)->User.Sid, &text))
        return {};
    std::wstring out = text;
    LocalFree(text);
    return out;
}

DWORD toWait(std::chrono::milliseconds t)
{
    return static_cast<DWORD>(std::clamp<int64_t>(t.count(), 0, INFINITE - 1));
}

class PipeLink final : public Transport {
public:
    PipeLink(Handle pipe, Handle event) : pipe_(std::move(pipe)), event_(std::move(event)) {}

    Status read(std::span<std::byte> out, size_t &got, std::chrono::milliseconds timeout) override
    {
        got = 0;
        if (timeout.count() <= 0) { // called often by the helper: spare it a cancelled read
            DWORD waiting = 0;
            if (!PeekNamedPipe(pipe_.get(), nullptr, 0, nullptr, &waiting, nullptr))
                return lost();
            if (!waiting)
                return {};
        }
        OVERLAPPED io{};
        io.hEvent = event_.get();
        const BOOL ok =
            ReadFile(pipe_.get(), out.data(), static_cast<DWORD>(std::min<size_t>(out.size(), 1u << 30)),
                     nullptr, &io);
        DWORD n = 0;
        if (!finish(ok, io, n, timeout)) {
            if (GetLastError() == ERROR_OPERATION_ABORTED)
                return {};
            return lost();
        }
        got = n;
        return {};
    }

    Status write(std::span<const std::byte> bytes, std::chrono::milliseconds timeout) override
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!bytes.empty()) {
            OVERLAPPED io{};
            io.hEvent = event_.get();
            const auto part = static_cast<DWORD>(std::min<size_t>(bytes.size(), 1u << 20));
            const BOOL ok = WriteFile(pipe_.get(), bytes.data(), part, nullptr, &io);
            DWORD n = 0;
            if (!finish(ok, io, n,
                        std::chrono::ceil<std::chrono::milliseconds>(deadline
                                                                     - std::chrono::steady_clock::now())))
                return lost();
            bytes = bytes.subspan(n);
        }
        return {};
    }

private:
    bool finish(BOOL started, OVERLAPPED &io, DWORD &n, std::chrono::milliseconds timeout) const
    {
        if (!started && GetLastError() != ERROR_IO_PENDING)
            return false;
        if (!started && WaitForSingleObject(event_.get(), toWait(timeout)) != WAIT_OBJECT_0)
            CancelIoEx(pipe_.get(), &io); // it may complete all the same: the result decides
        return GetOverlappedResult(pipe_.get(), &io, &n, TRUE);
    }
    static Status lost() { return {Err::HelperLost, GetLastError()}; }

    Handle pipe_, event_;
};

std::unique_ptr<Transport> makeLink(Handle pipe, Status &status)
{
    Handle event = adopt(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) {
        status = lastOsStatus();
        return nullptr;
    }
    status = {};
    return std::make_unique<PipeLink>(std::move(pipe), std::move(event));
}

} // namespace

std::unique_ptr<PipeServer> PipeServer::create(Status &status)
{
    std::unique_ptr<PipeServer> server(new PipeServer);
    uint8_t random[16];
    if (!RtlGenRandom(random, sizeof random)) {
        status = {Err::Io, 0};
        return nullptr;
    }
    for (const uint8_t b : random) {
        server->id_.push_back("0123456789abcdef"[b >> 4]);
        server->id_.push_back("0123456789abcdef"[b & 15]);
    }

    // Protected, so nothing is inherited: no network logons, only this user and, for an
    // elevation with another account, administrators.
    const std::wstring sid = ownSid();
    wchar_t access[16];
    wsprintfW(access, L"0x%x", kClientAccess);
    const std::wstring sddl = L"D:P(D;;GA;;;NU)(A;;" + std::wstring(access) + L";;;" + sid + L")(A;;"
        + access + L";;;BA)";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (sid.empty()
        || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor,
                                                                 nullptr)) {
        status = lastOsStatus();
        return nullptr;
    }
    SECURITY_ATTRIBUTES security{sizeof security, descriptor, FALSE};
    Handle pipe = adopt(CreateNamedPipeW(
        pipePath(server->id_).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 1u << 20, 0,
        &security));
    status = pipe ? Status{} : lastOsStatus();
    LocalFree(descriptor);
    if (!pipe)
        return nullptr;
    server->pipe_ = pipe.release();
    return server;
}

PipeServer::~PipeServer()
{
    if (pipe_)
        CloseHandle(pipe_);
}

std::unique_ptr<Transport> PipeServer::accept(uint32_t pid, void *processHandle,
                                              std::chrono::milliseconds timeout, const CancelToken &token,
                                              Status &status)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const Handle event = adopt(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event || !pipe_) {
        status = lastOsStatus();
        return nullptr;
    }
    for (;;) {
        OVERLAPPED io{};
        io.hEvent = event.get();
        ResetEvent(event.get());
        const BOOL done = ConnectNamedPipe(pipe_, &io);
        const DWORD error = done ? ERROR_PIPE_CONNECTED : GetLastError();
        if (error == ERROR_IO_PENDING) {
            const HANDLE waits[] = {event.get(), processHandle};
            Status why;
            for (DWORD w = WAIT_TIMEOUT; w != WAIT_OBJECT_0 && why;) {
                w = WaitForMultipleObjects(processHandle ? 2 : 1, waits, FALSE, 50);
                if (w == WAIT_OBJECT_0 + 1)
                    why = {Err::HelperLost, 0};
                else if (w == WAIT_FAILED)
                    why = lastOsStatus();
                else if (w == WAIT_TIMEOUT && token.cancelled())
                    why = {Err::Cancelled, 0};
                else if (w == WAIT_TIMEOUT && std::chrono::steady_clock::now() > deadline)
                    why = {Err::HelperLost, ERROR_SEM_TIMEOUT};
            }
            if (!why)
                CancelIoEx(pipe_, &io);
            DWORD none = 0;
            const BOOL connected = GetOverlappedResult(pipe_, &io, &none, TRUE);
            if (!why || !connected) {
                status = why ? lastOsStatus() : why;
                return nullptr;
            }
        } else if (error != ERROR_PIPE_CONNECTED && error != ERROR_NO_DATA) {
            status = osStatus(error);
            return nullptr;
        }

        // `processHandle` keeps the process id from being used again.
        ULONG client = 0;
        if (GetNamedPipeClientProcessId(pipe_, &client) && client == pid)
            return makeLink(Handle(std::exchange(pipe_, nullptr)), status);
        DisconnectNamedPipe(pipe_);
        if (token.cancelled() || std::chrono::steady_clock::now() > deadline) {
            status = {token.cancelled() ? Err::Cancelled : Err::HelperLost, 0};
            return nullptr;
        }
    }
}

std::unique_ptr<Transport> connectPipe(std::string_view id, uint32_t serverPid,
                                       std::chrono::milliseconds timeout, Status &status)
{
    status = {Err::NotFound, 0};
    if (!validId(id))
        return nullptr;
    const std::wstring path = pipePath(id);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        // Identification level: the server may ask who we are, but not act as us.
        Handle pipe = adopt(CreateFileW(path.c_str(), kClientAccess, 0, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                        nullptr));
        if (!pipe) {
            status = lastOsStatus();
            // Somebody else got in first. The server throws them out again.
            if (status.os != ERROR_PIPE_BUSY || std::chrono::steady_clock::now() > deadline)
                return nullptr;
            WaitNamedPipeW(path.c_str(), 100);
            continue;
        }
        ULONG server = 0;
        if (!GetNamedPipeServerProcessId(pipe.get(), &server) || server != serverPid) {
            status = {Err::AccessDenied, 0};
            return nullptr;
        }
        return makeLink(std::move(pipe), status);
    }
}

} // namespace qtx
