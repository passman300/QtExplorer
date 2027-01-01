#pragma once

#include "core/jobs.h"

// The token of the latest request of one kind. Asking again, or the owner's death, cancels
// the earlier request, so its callback never arrives.
class ScopedToken {
public:
    ScopedToken() = default;
    ~ScopedToken() { token_.cancel(); }
    ScopedToken(const ScopedToken &) = delete;
    ScopedToken &operator=(const ScopedToken &) = delete;

    qtx::CancelToken renew() { return *this = qtx::CancelToken(); }
    ScopedToken &operator=(qtx::CancelToken next)
    {
        token_.cancel();
        token_ = std::move(next);
        return *this;
    }
    operator qtx::CancelToken() const { return token_; }
    void cancel() const { token_.cancel(); }

private:
    qtx::CancelToken token_;
};
