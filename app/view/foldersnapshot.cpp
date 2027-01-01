#include "view/foldersnapshot.h"

#include <algorithm>

FolderSnapshot makeSnapshot(qtx::ListingPtr listing, const qtx::ViewSpec &spec,
                            std::shared_ptr<const std::vector<uint64_t>> sizes, qtx::ViewPtr from,
                            bool keptRows, const qtx::CancelToken &token)
{
    FolderSnapshot s;
    s.sizes = std::move(sizes);
    s.view = qtx::buildView(std::move(listing), spec, s.sizes ? std::span(*s.sizes) : std::span<const uint64_t>(), token);
    if (!s.view)
        return s;
    for (const uint32_t row : s.view->rows) {
        if (const uint64_t size = s.sizeOf(row); size != qtx::kUnknownSize)
            s.largest = std::max(s.largest, size);
    }
    if (from && from != s.view) {
        const auto &to = s.view;
        std::vector<uint32_t> position(to->listing->entries.size(), UINT32_MAX);
        for (uint32_t i = 0; i < to->rows.size(); ++i)
            position[to->rows[i]] = i;
        auto moved = std::make_shared<std::vector<uint32_t>>(from->rows.size(), UINT32_MAX);
        const std::vector<uint32_t> rows = keptRows ? std::vector<uint32_t>() : qtx::mapRows(*from->listing, *to->listing);
        for (size_t i = 0; i < moved->size(); ++i) {
            const uint32_t row = keptRows ? from->rows[i] : rows[from->rows[i]];
            if (row != UINT32_MAX)
                (*moved)[i] = position[row];
        }
        s.moved = std::move(moved);
        s.from = std::move(from);
    }
    return s;
}
