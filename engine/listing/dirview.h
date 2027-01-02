#pragma once

#include "core/utf.h"
#include "listing/dirlisting.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qtx {

enum class SortKey : uint8_t { Name, Size, Modified, Created, Type };

struct ViewSpec {
    SortKey key = SortKey::Name;
    bool descending = false, dirsFirst = true;
    bool showHidden = false;
    std::string filter = {}; // substring, case folded
};

struct DirView {
    ListingPtr listing;
    ViewSpec spec;
    std::vector<uint32_t> rows; // view position -> row id
    uint32_t files = 0, dirs = 0;
    uint64_t bytes = 0; // files only
};
using ViewPtr = std::shared_ptr<const DirView>;

inline constexpr uint64_t kUnknownSize = UINT64_MAX;

// folderSizes (optional, one per row id, kUnknownSize allowed) makes SortKey::Size
// apply to directories. Equal keys fall back to ascending name order. Null only
// when cancelled.
ViewPtr buildView(ListingPtr, ViewSpec, std::span<const uint64_t> folderSizes, const CancelToken &);

// Old row id -> new row id, or UINT32_MAX. Follows a rename by file id, and a file
// that was replaced under the same name by its name.
std::vector<uint32_t> mapRows(const DirListing &from, const DirListing &to);

std::string naturalKey(std::string_view name); // memcmp order == display order
void appendNaturalKey(std::string &out, std::string_view name);

} // namespace qtx
