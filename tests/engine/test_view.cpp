#include "test.h"

#include "listing/dirview.h"

#include <algorithm>
#include <set>

using namespace qtx;

namespace {

struct File {
    std::string name;
    uint64_t size = 0;
    int64_t mtimeMs = 0;
    uint16_t attrs = 0;
    uint64_t id = 0;
};

ListingPtr listingOf(const std::vector<File> &files)
{
    auto l = std::make_shared<DirListing>();
    l->path = "x";
    l->complete = true;
    for (const File &f : files) {
        l->entries.push_back({f.size, f.size, f.id, f.mtimeMs, f.mtimeMs / 2, uint32_t(l->names.size()),
                              uint16_t(f.name.size()), f.attrs});
        l->names += f.name;
    }
    return l;
}

std::vector<std::string> names(const ViewPtr &v)
{
    std::vector<std::string> out;
    for (const uint32_t row : v->rows)
        out.emplace_back(v->listing->name(row));
    return out;
}

using Names = std::vector<std::string>;

} // namespace

TEST(view, natural_order)
{
    const Names ordered = {"",        " x",      "1",       "01",       "1 b",    "2",       "2a",
                           "10",      "10.txt",  "_",       "a",        "A",      "a b",     "a1",
                           "a01",     "a1b",     "a2",      "a10",      "a10b",   "a100",    "a18446744073709551616",
                           "a99999999999999999999999", "ab", "b",       "file 9", "File 10", "file10", "é", "É1"};
    for (size_t i = 0; i < ordered.size(); ++i) {
        for (size_t j = 0; j < ordered.size(); ++j) {
            const bool less = naturalKey(ordered[i]) < naturalKey(ordered[j]);
            if (less != (i < j))
                test::fail(__FILE__, __LINE__, ordered[i] + " vs " + ordered[j]);
        }
    }
    // More digits than one length byte can hold.
    CHECK(naturalKey("a" + std::string(300, '9')) < naturalKey("a1" + std::string(300, '0')));
    CHECK(naturalKey("a" + std::string(255, '9')) < naturalKey("a1" + std::string(255, '0')));
}

TEST(view, keys_of_distinct_names_differ)
{
    std::mt19937 random(3);
    const std::string_view alphabet = "aA01. ";
    std::set<std::string> seenNames, seenKeys;
    for (int i = 0; i < 20000; ++i) {
        std::string s(random() % 6, ' ');
        for (char &c : s)
            c = alphabet[random() % alphabet.size()];
        seenNames.insert(s);
        seenKeys.insert(naturalKey(s));
    }
    CHECK_EQ(seenNames.size(), seenKeys.size());
}

TEST(view, sorting_and_grouping)
{
    const auto l = listingOf({{"b10.txt", 5, 300},
                              {"dir2", 0, 50, kDir},
                              {"b9.TXT", 7, 100},
                              {"a.cpp", 5, 200},
                              {"dir10", 0, 60, kDir},
                              {".secret", 9, 1, kHidden}});
    const CancelToken t;
    const auto view = [&](ViewSpec s, std::vector<uint64_t> sizes = {}) {
        return names(buildView(l, s, sizes, t));
    };
    CHECK(view({}) == Names({"dir2", "dir10", "a.cpp", "b9.TXT", "b10.txt"}));
    CHECK(view({.descending = true}) == Names({"dir10", "dir2", "b10.txt", "b9.TXT", "a.cpp"}));
    CHECK(view({.dirsFirst = false}) == Names({"a.cpp", "b9.TXT", "b10.txt", "dir2", "dir10"}));
    CHECK(view({.key = SortKey::Size}) == Names({"dir2", "dir10", "a.cpp", "b10.txt", "b9.TXT"}));
    CHECK(view({.key = SortKey::Size, .descending = true})
          == Names({"dir2", "dir10", "b9.TXT", "a.cpp", "b10.txt"}));
    CHECK(view({.key = SortKey::Size}, {5, 90, 7, 5, kUnknownSize, 9})
          == Names({"dir10", "dir2", "a.cpp", "b10.txt", "b9.TXT"}));
    CHECK(view({.key = SortKey::Modified}) == Names({"dir2", "dir10", "b9.TXT", "a.cpp", "b10.txt"}));
    CHECK(view({.key = SortKey::Created, .descending = true})
          == Names({"dir10", "dir2", "b10.txt", "a.cpp", "b9.TXT"}));
    CHECK(view({.key = SortKey::Type}) == Names({"dir2", "dir10", "a.cpp", "b9.TXT", "b10.txt"}));
    CHECK(view({.key = SortKey::Type, .descending = true})
          == Names({"dir2", "dir10", "b9.TXT", "b10.txt", "a.cpp"}));
    CHECK(view({.filter = "TXT"}) == Names({"b9.TXT", "b10.txt"}));
    CHECK(view({.filter = "zzz"}).empty());

    const ViewPtr all = buildView(l, {.showHidden = true}, {}, t);
    CHECK_EQ(all->files, 4u);
    CHECK_EQ(all->dirs, 2u);
    CHECK_EQ(all->bytes, 26u);
    CHECK(buildView(listingOf({}), {}, {}, t)->rows.empty());
    const CancelToken cancelled;
    cancelled.cancel();
    CHECK(!buildView(l, {}, {}, cancelled));
}

TEST(view, matches_a_plain_sort_by_key)
{
    std::mt19937 random(5);
    for (int round = 0; round < 30; ++round) {
        std::vector<File> files;
        const std::string prefix(random() % 20, 'p');
        for (int i = 0; i < (round % 3 ? 400 : 5000); ++i)
            files.push_back({prefix + (random() % 2 ? "IMG_" : "img_") + std::to_string(random() % 500)
                                 + (random() % 4 ? "-" : " a rather long common part ") + std::to_string(i),
                             random() % 20, int64_t(random() % 20) - 10});
        const auto l = listingOf(files);
        Names expected;
        for (const File &f : files)
            expected.push_back(f.name);
        std::ranges::sort(expected, {}, naturalKey);
        CHECK(names(buildView(l, {}, {}, {})) == expected);

        std::ranges::sort(files, [](const File &a, const File &b) {
            return a.mtimeMs != b.mtimeMs ? a.mtimeMs < b.mtimeMs : naturalKey(a.name) < naturalKey(b.name);
        });
        Names byTime;
        for (const File &f : files)
            byTime.push_back(f.name);
        CHECK(names(buildView(l, {.key = SortKey::Modified}, {}, {})) == byTime);
    }
}

TEST(view, map_rows)
{
    const auto before = listingOf({{"keep", 0, 0, 0, 1},
                                   {"old name", 0, 0, 0, 2},
                                   {"deleted", 0, 0, 0, 3},
                                   {"saved", 0, 0, 0, 4},
                                   {"link a", 0, 0, 0, 5},
                                   {"link b", 0, 0, 0, 5},
                                   {"no id", 0, 0, 0, 0}});
    const auto after = listingOf({{"saved", 0, 0, 0, 44},
                                  {"no id", 0, 0, 0, 0},
                                  {"new name", 0, 0, 0, 2},
                                  {"keep", 0, 0, 0, 1},
                                  {"link a", 0, 0, 0, 5},
                                  {"added", 0, 0, 0, 9}});
    const std::vector<uint32_t> expected = {3, 2, UINT32_MAX, 0, 4, UINT32_MAX, 1};
    CHECK(mapRows(*before, *after) == expected);
}
