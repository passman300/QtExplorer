#pragma once

#include "core/jobs.h"
#include "ipc/transport.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace qtx {

// The unelevated app's end. It owns the pipe, so that no elevated endpoint exists that
// another process could attack.
class PipeServer {
public:
    // A new pipe with a random name, for one local client of this user or an administrator.
    static std::unique_ptr<PipeServer> create(Status &);
    ~PipeServer();

    const std::string &id() const { return id_; } // 32 hex digits, for connectPipe

    // Waits until the process `pid` connects; anybody else is turned away. Gives up when
    // that process ends. Call once.
    std::unique_ptr<Transport> accept(uint32_t pid, void *processHandle, std::chrono::milliseconds timeout,
                                      const CancelToken &, Status &);

private:
    PipeServer() = default;
    void *pipe_ = nullptr;
    std::string id_;
};

// The helper's end. Fails unless the pipe belongs to the process serverPid, which cannot
// use the connection to act as this process.
std::unique_ptr<Transport> connectPipe(std::string_view id, uint32_t serverPid,
                                       std::chrono::milliseconds timeout, Status &);

} // namespace qtx
