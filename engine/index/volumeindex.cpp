#include "index/volumeindex_p.h"

#include "core/hash.h"
#include "core/os.h"

#include <unordered_map>

namespace qtx {

bool validName(std::string_view name)
{
    if (name.empty() || name.size() > kMaxNameBytes || name == "." || name == "..")
        return false;
    return std::ranges::none_of(name, [](char c) { return c == '\0' || isSeparator(c); });
}

// ---------------------------------------------------------------- Impl: layout

void VolumeIndex::Impl::allocate(size_t entries, size_t poolBytes)
{
    const size_t n = std::min<size_t>(entries + entries / 16 + (64u << 10), kNoEntry);
    for (auto *c : {&nameOff, &parent, &firstChild, &nextSibling, &clusters, &mtime, &record})
        c->allocate(n);
    size.allocate(n);
    seq.allocate(n);
    attrs.allocate(n);
    pool.allocate(std::min<size_t>(poolBytes + poolBytes / 16 + (2u << 20), UINT32_MAX));
}

void VolumeIndex::Impl::allocateRecords(uint32_t highest, size_t extra)
{
    const size_t n = std::min<size_t>(size_t(highest) + 1 + highest / 16 + (64u << 10) + extra,
                                      UINT32_MAX - 1);
    idOfRecord.allocate(n);
    idOfRecord.resize(n);
    idOfRecord.fill(kNoEntry);
    nextRecord = highest + 1;
}

bool VolumeIndex::Impl::linkRecords(bool strict, size_t extraRecords)
{
    const uint32_t n = count();
    uint32_t highest = 0;
    for (EntryId id = 0; id < n; ++id) {
        if (!(attrs[id] & kDead))
            highest = std::max(highest, record[id]);
    }
    if (highest > maxRecord(n))
        return false;
    allocateRecords(highest, extraRecords);

    for (EntryId id = 0; id < n; ++id) {
        firstChild[id] = kNoEntry;
        if (attrs[id] & kDead)
            continue;
        EntryId &primary = idOfRecord[record[id]];
        if (primary == kNoEntry) {
            primary = id;
        } else if (isDir(id) || isDir(primary) || seq[id] != seq[primary]) {
            if (strict)
                return false;
            attrs[id] |= kDead;
            ++dead;
        } else {
            // One file, one size, whatever the input says about each of its names.
            size[id] = size[primary];
            clusters[id] = clusters[primary];
            attrs[id] |= kLinkAlias;
            firstChild[id] = firstChild[primary];
            firstChild[primary] = id;
        }
    }
    return true;
}

EntryId VolumeIndex::Impl::repairChain(EntryId primary)
{
    EntryId head = kNoEntry, tail = kNoEntry;
    for (EntryId id = primary, next; id != kNoEntry; id = next) {
        next = firstChild[id];
        firstChild[id] = kNoEntry;
        if (attrs[id] & kDead)
            continue;
        if (head == kNoEntry) {
            head = id;
            attrs[id] &= static_cast<uint16_t>(~kLinkAlias);
        } else {
            firstChild[tail] = id;
        }
        tail = id;
    }
    idOfRecord[record[primary]] = head;
    return head;
}

bool VolumeIndex::Impl::linkTree(bool strict)
{
    const uint32_t n = count();
    if (!live(root) || !isDir(root))
        return false;

    // Depth of every directory. Each one is visited once, however deep the tree is.
    constexpr uint32_t kUnknown = 0, kBad = 1, kVisiting = 2, kRootDepth = 3;
    std::vector<uint32_t> depth(n, kUnknown);
    depth[root] = kRootDepth;
    uint32_t deepest = kRootDepth, dirCount = 1;
    std::vector<EntryId> trail;
    for (EntryId start = 0; start < n; ++start) {
        if (!isDir(start) || (attrs[start] & kDead) || depth[start] != kUnknown)
            continue;
        trail.clear();
        EntryId id = start;
        uint32_t d = kBad;
        for (;;) {
            depth[id] = kVisiting;
            trail.push_back(id);
            id = parent[id];
            if (!live(id) || !isDir(id) || depth[id] == kVisiting)
                break;
            if (depth[id] != kUnknown) {
                d = depth[id];
                break;
            }
        }
        for (size_t i = trail.size(); i-- > 0;) {
            if (d != kBad)
                d = d - kRootDepth >= kMaxDepth ? kBad : d + 1;
            depth[trail[i]] = d;
            if (d != kBad) {
                deepest = std::max(deepest, d);
                ++dirCount;
            }
        }
    }

    std::vector<EntryId> lostLinks;
    for (EntryId id = 0; id < n; ++id) {
        if ((attrs[id] & kDead) || id == root)
            continue;
        const bool good = isDir(id)
            ? depth[id] != kBad
            : live(parent[id]) && isDir(parent[id]) && depth[parent[id]] != kBad;
        if (good)
            continue;
        if (strict)
            return false;
        attrs[id] |= kDead;
        ++dead;
        if (isDir(id))
            idOfRecord[record[id]] = kNoEntry;
        else
            lostLinks.push_back(id);
    }
    for (const EntryId id : lostLinks) {
        if (const EntryId primary = idOfRecord[record[id]]; primary != kNoEntry)
            repairChain(primary);
    }

    nextSibling[root] = kNoEntry;
    for (EntryId id = n; id-- > 0;) {
        nextSibling[id] = kNoEntry;
        if ((attrs[id] & kDead) || id == root)
            continue;
        EntryId &head = firstChild[parent[id]];
        nextSibling[id] = head;
        head = id;
    }

    // Totals: files into their folder, then folders into their parents, deepest first.
    std::vector<uint32_t> starts(deepest + 2, 0);
    for (EntryId id = 0; id < n; ++id) {
        if (isDir(id)) {
            size[id] = 0;
            clusters[id] = 0;
            if (!(attrs[id] & kDead))
                ++starts[depth[id] + 1];
        }
    }
    for (size_t i = 1; i < starts.size(); ++i)
        starts[i] += starts[i - 1];
    std::vector<EntryId> byDepth(dirCount);
    for (EntryId id = 0; id < n; ++id) {
        if (attrs[id] & kDead)
            continue;
        if (isDir(id)) {
            byDepth[starts[depth[id]]++] = id;
        } else if (!(attrs[id] & kLinkAlias)) {
            size[parent[id]] += size[id];
            clusters[parent[id]] += clusters[id];
        }
    }
    for (size_t i = byDepth.size(); i-- > 1;) {
        const EntryId id = byDepth[i];
        size[parent[id]] += size[id];
        clusters[parent[id]] += clusters[id];
    }
    return true;
}

// --------------------------------------------------------------- Impl: queries

std::string VolumeIndex::Impl::path(EntryId id) const
{
    std::vector<EntryId> trail;
    size_t length = rootPath.size() + 1;
    for (; id != root; id = parent[id]) {
        trail.push_back(id);
        length += name(id).size() + 1;
    }
    std::string out;
    out.reserve(length);
    out = rootPath;
    for (size_t i = trail.size(); i-- > 0;) {
        if (out.back() != kSeparator)
            out.push_back(kSeparator);
        out.append(name(trail[i]));
    }
    return out;
}

EntryId VolumeIndex::Impl::childNamed(EntryId dir, std::string_view wanted) const
{
    for (EntryId id = nextLive(firstChild[dir]); id != kNoEntry; id = nextLive(nextSibling[id])) {
        if (name(id) == wanted)
            return id;
    }
    return kNoEntry;
}

EntryId VolumeIndex::Impl::find(std::string_view absPath) const
{
    const std::string normal = normalizePath(absPath);
    std::string_view rest = normal;
    if (rest.size() < rootPath.size() || !sameFileName(rest.substr(0, rootPath.size()), rootPath))
        return kNoEntry;
    rest.remove_prefix(rootPath.size());
    if (!rest.empty() && rootPath.back() != kSeparator && rest.front() != kSeparator)
        return kNoEntry;

    EntryId at = root;
    while (!rest.empty()) {
        if (rest.front() == kSeparator) {
            rest.remove_prefix(1);
            continue;
        }
        const std::string_view part = rest.substr(0, rest.find(kSeparator));
        rest.remove_prefix(part.size());
        if (!isDir(at))
            return kNoEntry;
        EntryId next = childNamed(at, part);
        if (next == kNoEntry) {
            for (next = nextLive(firstChild[at]); next != kNoEntry; next = nextLive(nextSibling[next])) {
                if (sameFileName(name(next), part))
                    break;
            }
        }
        if (next == kNoEntry)
            return kNoEntry;
        at = next;
    }
    return at;
}

// -------------------------------------------------------------- Impl: mutation

EntryId VolumeIndex::Impl::idOf(uint64_t frn) const
{
    if (!validFrn(frn) || recordOf(frn) >= idOfRecord.size())
        return kNoEntry;
    const EntryId id = idOfRecord[recordOf(frn)];
    return id != kNoEntry && seq[id] == seqOf(frn) ? id : kNoEntry;
}

bool VolumeIndex::Impl::isInside(EntryId id, EntryId ancestor) const
{
    for (; id != kNoEntry; id = id == root ? kNoEntry : parent[id]) {
        if (id == ancestor)
            return true;
    }
    return false;
}

void VolumeIndex::Impl::addToAncestors(EntryId id, uint64_t bytes, uint32_t clusterCount)
{
    for (;; id = parent[id]) {
        size[id] += bytes;
        clusters[id] += clusterCount;
        if (id == root)
            return;
    }
}

void VolumeIndex::Impl::subtractFromAncestors(EntryId id, uint64_t bytes, uint32_t clusterCount)
{
    addToAncestors(id, 0 - bytes, 0 - clusterCount); // modular, so this is exact
}

bool VolumeIndex::Impl::hasRoom(size_t nameBytes, uint32_t rec) const
{
    return nameOff.room() > 0 && pool.room() > nameBytes && rec < idOfRecord.size();
}

EntryId VolumeIndex::Impl::append(EntryId parentId, uint64_t frn, std::string_view text, uint64_t bytes,
                                  uint32_t clusterCount, uint32_t mtimeSec, uint16_t a)
{
    const EntryId id = count();
    nameOff.push(static_cast<uint32_t>(pool.size()));
    pool.append(text.data(), text.size());
    pool.push('\0');
    parent.push(parentId);
    firstChild.push(kNoEntry);
    nextSibling.push(firstChild[parentId]);
    firstChild[parentId] = id;
    size.push(bytes);
    clusters.push(clusterCount);
    mtime.push(mtimeSec);
    record.push(recordOf(frn));
    seq.push(seqOf(frn));
    attrs.push(a);
    nextRecord = std::max(nextRecord, recordOf(frn) + 1);
    return id;
}

void VolumeIndex::Impl::remove(EntryId top)
{
    if (isDir(top) || !(attrs[top] & kLinkAlias))
        subtractFromAncestors(parent[top], size[top], clusters[top]);

    std::vector<EntryId> gone{top};
    for (size_t i = 0; i < gone.size(); ++i) {
        const EntryId id = gone[i];
        attrs[id] |= kDead;
        if (!isDir(id))
            continue;
        for (EntryId c = nextLive(firstChild[id]); c != kNoEntry; c = nextLive(nextSibling[c]))
            gone.push_back(c);
        firstChild[id] = kNoEntry;
        idOfRecord[record[id]] = kNoEntry;
    }
    dead += static_cast<uint32_t>(gone.size());

    // A file whose counted link died may live on under another name.
    for (const EntryId id : gone) {
        const EntryId before = isDir(id) ? kNoEntry : idOfRecord[record[id]];
        if (before == kNoEntry)
            continue;
        const EntryId now = repairChain(before);
        if (now != kNoEntry && now != before)
            addToAncestors(parent[now], size[now], clusters[now]);
    }
}

void VolumeIndex::Impl::refresh(EntryId primary, uint64_t bytes, uint32_t clusterCount, uint32_t mtimeSec,
                                uint16_t a)
{
    if (isDir(primary)) {
        mtime[primary] = mtimeSec;
        attrs[primary] = a;
        return;
    }
    addToAncestors(parent[primary], bytes - size[primary], clusterCount - clusters[primary]);
    for (EntryId id = primary; id != kNoEntry; id = firstChild[id]) {
        size[id] = bytes;
        clusters[id] = clusterCount;
        mtime[id] = mtimeSec;
        attrs[id] = static_cast<uint16_t>(a | (attrs[id] & kLinkAlias));
    }
}

VolumeIndex::Apply VolumeIndex::Impl::addLink(EntryId parentId, uint64_t frn, std::string_view text,
                                              uint64_t bytes, uint32_t clusterCount, uint32_t mtimeSec,
                                              uint16_t a)
{
    const uint32_t rec = recordOf(frn);
    if (!hasRoom(text.size(), rec))
        return Apply::NeedsCompaction;
    EntryId known = idOfRecord[rec];
    if (known != kNoEntry && isDir(known) && isInside(parentId, known))
        return Apply::NeedsRescan;
    const bool dir = a & kDir;
    while (known != kNoEntry && (seq[known] != seqOf(frn) || isDir(known) != dir)) {
        remove(known); // the record was reused; its next hard link takes over, if any
        known = idOfRecord[rec];
    }

    if (known == kNoEntry) {
        idOfRecord[rec] = append(parentId, frn, text, bytes, clusterCount, mtimeSec, a);
        if (!dir)
            addToAncestors(parentId, bytes, clusterCount);
    } else if (!dir) {
        refresh(known, bytes, clusterCount, mtimeSec, a);
        const EntryId id = append(parentId, frn, text, bytes, clusterCount, mtimeSec,
                                  static_cast<uint16_t>(a | kLinkAlias));
        firstChild[id] = firstChild[known];
        firstChild[known] = id;
    } else {
        subtractFromAncestors(parent[known], size[known], clusters[known]);
        const EntryId id = append(parentId, frn, text, size[known], clusters[known], mtimeSec, a);
        for (EntryId c = firstChild[known]; c != kNoEntry; c = nextSibling[c])
            parent[c] = id;
        firstChild[id] = firstChild[known];
        firstChild[known] = kNoEntry;
        attrs[known] |= kDead;
        ++dead;
        idOfRecord[rec] = id;
        addToAncestors(parentId, size[id], clusters[id]);
    }
    return Apply::Ok;
}

// ----------------------------------------------------------------- VolumeIndex

VolumeIndex::VolumeIndex(std::unique_ptr<Impl> d) : d_(std::move(d)) {}
VolumeIndex::~VolumeIndex() = default;

VolumeIndex::Apply VolumeIndex::apply(std::span<const Delta> deltas)
{
    Impl &d = *d_;
    Apply result = Apply::Ok;
    constexpr size_t kChunk = 1024;

    for (size_t first = 0; first < deltas.size(); first += kChunk) {
        const auto chunk = deltas.subspan(first, std::min(kChunk, deltas.size() - first));
        const std::unique_lock lock(d.mutex);

        // Folders that this chunk touches more than once get a hash table, or a burst
        // in one huge folder would scan all of its children for every single file.
        struct Children {
            unsigned uses = 0;
            std::unique_ptr<LookupTable> table;
        };
        std::unordered_map<EntryId, Children> folders;
        const auto child = [&](EntryId dir, std::string_view name) {
            Children &c = folders[dir];
            if (++c.uses == 1)
                return d.childNamed(dir, name);
            if (!c.table) {
                size_t n = chunk.size();
                for (EntryId id = d.nextLive(d.firstChild[dir]); id != kNoEntry;
                     id = d.nextLive(d.nextSibling[id]))
                    ++n;
                c.table = std::make_unique<LookupTable>(n);
                for (EntryId id = d.nextLive(d.firstChild[dir]); id != kNoEntry;
                     id = d.nextLive(d.nextSibling[id]))
                    c.table->insert(hashBytes(d.name(id)), id);
            }
            return EntryId(c.table->find(hashBytes(name), [&](uint32_t id) {
                return d.live(id) && d.parent[id] == dir && d.name(id) == name;
            }));
        };

        for (const Delta &delta : chunk) {
            const EntryId parentId = d.idOf(delta.parentFrn);
            if (parentId == kNoEntry || !d.isDir(parentId)) {
                // Removing something from an unknown folder is already done.
                if (delta.kind == Delta::UpsertLink)
                    result = Apply::NeedsRescan;
                continue;
            }
            if (delta.kind == Delta::RemoveLink) {
                if (const EntryId id = child(parentId, delta.name); id != kNoEntry)
                    d.remove(id);
                continue;
            }
            if (!validFrn(delta.frn) || delta.frn == 0 || !validName(delta.name)) {
                result = Apply::NeedsRescan;
                continue;
            }
            const auto attrs = static_cast<uint16_t>(delta.attrs & kStoredAttrs);
            const bool dir = attrs & kDir;
            const EntryId same = child(parentId, delta.name);
            const EntryId known = d.idOf(delta.frn);
            if (same != kNoEntry && known != kNoEntry && d.record[same] == d.record[known]
                && d.isDir(known) == dir) {
                d.refresh(known, delta.size, d.toClusters(delta.allocated), toSeconds(delta.mtimeMs), attrs);
                continue;
            }
            const Apply added = d.addLink(parentId, delta.frn, delta.name, dir ? 0 : delta.size,
                                          dir ? 0 : d.toClusters(delta.allocated),
                                          toSeconds(delta.mtimeMs), attrs);
            if (added == Apply::NeedsCompaction)
                return added;
            if (added != Apply::Ok) {
                result = added;
                continue;
            }
            if (same != kNoEntry && d.live(same))
                d.remove(same);
            if (const auto it = folders.find(parentId); it != folders.end() && it->second.table)
                it->second.table->insert(hashBytes(delta.name), d.count() - 1);
        }
    }
    if (result == Apply::Ok && d.wantsCompaction())
        return Apply::NeedsCompaction;
    return result;
}

VolumeIndex::Apply VolumeIndex::reconcile(const DirListing &listing, std::vector<std::string> *newDirs)
{
    Impl &d = *d_;
    if (!listing.complete)
        return Apply::Ok;
    // This thread is the only writer, so reading needs no lock here.
    const EntryId dir = d.find(listing.path);
    if (dir == kNoEntry || !d.isDir(dir))
        return Apply::NeedsRescan;
    if (dir != d.root && (d.attrs[dir] & kReparse))
        return Apply::Ok;

    struct Refresh {
        uint32_t row;
        EntryId id;
    };
    std::vector<Refresh> refreshes;
    std::vector<uint32_t> adds;
    std::vector<EntryId> removes;
    Apply result = Apply::Ok;

    LookupTable rows(listing.entries.size());
    for (uint32_t row = 0; row < listing.entries.size(); ++row)
        rows.insert(hashBytes(listing.name(row)), row);
    std::vector<bool> matched(listing.entries.size());

    for (EntryId id = d.nextLive(d.firstChild[dir]); id != kNoEntry; id = d.nextLive(d.nextSibling[id])) {
        const std::string_view name = d.name(id);
        const uint32_t row =
            rows.find(hashBytes(name), [&](uint32_t r) { return listing.name(r) == name; });
        if (row == LookupTable::kNone || matched[row]) {
            removes.push_back(id);
            continue;
        }
        const Entry &e = listing.entries[row];
        const auto attrs = static_cast<uint16_t>(e.attrs & kStoredAttrs);
        const bool sameFile = bool(attrs & kDir) == d.isDir(id)
            && (!d.realIds || !e.fileId || e.fileId == makeFrn(d.record[id], d.seq[id]));
        if (!sameFile) {
            removes.push_back(id);
            continue;
        }
        matched[row] = true;
        const bool sameSize = d.isDir(id)
            || (d.size[id] == e.size && d.clusters[id] == d.toClusters(e.allocated));
        if (!sameSize || d.mtime[id] != toSeconds(e.mtimeMs) || (d.attrs[id] & kStoredAttrs) != attrs)
            refreshes.push_back({row, id});
    }
    size_t nameBytes = 0;
    for (uint32_t row = 0; row < listing.entries.size(); ++row) {
        if (matched[row])
            continue;
        const Entry &e = listing.entries[row];
        if (!validName(listing.name(row)) || (d.realIds && (!e.fileId || !validFrn(e.fileId)))) {
            result = Apply::NeedsRescan;
            continue;
        }
        adds.push_back(row);
        nameBytes += e.nameLen + 1u;
    }
    if (adds.size() > d.nameOff.room() || nameBytes > d.pool.room()
        || (!d.realIds && adds.size() > d.idOfRecord.size() - d.nextRecord))
        return Apply::NeedsCompaction;

    // Additions come first: with real ids a renamed folder is then moved, contents
    // and all, before its old name is removed. Every step is checked against what
    // the steps before it did, and the lock is released now and then for readers.
    const size_t total = adds.size() + refreshes.size() + removes.size();
    constexpr size_t kChunk = 1024;
    for (size_t first = 0; first < total; first += kChunk) {
        const std::unique_lock lock(d.mutex);
        for (size_t i = first; i < std::min(total, first + kChunk); ++i) {
            if (i < adds.size()) {
                const Entry &e = listing.entries[adds[i]];
                const std::string_view name = listing.name(adds[i]);
                const auto attrs = static_cast<uint16_t>(e.attrs & kStoredAttrs);
                const bool isDir = attrs & kDir;
                const uint64_t frn = d.realIds ? e.fileId : makeFrn(d.nextRecord, 0);
                const bool unseen = d.idOf(frn) == kNoEntry;
                const Apply added = d.addLink(dir, frn, name, isDir ? 0 : e.size,
                                              isDir ? 0 : d.toClusters(e.allocated),
                                              toSeconds(e.mtimeMs), attrs);
                if (added == Apply::NeedsCompaction)
                    return added;
                if (added != Apply::Ok)
                    result = added;
                else if (isDir && unseen && !(attrs & kReparse) && newDirs)
                    newDirs->push_back(joinPath(listing.path, name));
            } else if (i < adds.size() + refreshes.size()) {
                const Refresh &r = refreshes[i - adds.size()];
                const Entry &e = listing.entries[r.row];
                if (d.live(r.id))
                    d.refresh(d.idOfRecord[d.record[r.id]], e.size, d.toClusters(e.allocated),
                              toSeconds(e.mtimeMs), static_cast<uint16_t>(e.attrs & kStoredAttrs));
            } else if (const EntryId id = removes[i - adds.size() - refreshes.size()]; d.live(id)) {
                d.remove(id);
            }
        }
    }
    if (result == Apply::Ok && d.wantsCompaction())
        return Apply::NeedsCompaction;
    return result;
}

std::shared_ptr<VolumeIndex> VolumeIndex::compacted(size_t extraEntries, size_t extraNameBytes) const
{
    const Impl &from = *d_;
    const std::shared_lock lock(from.mutex);
    auto to = std::make_unique<Impl>();
    const uint32_t n = from.count();
    to->rootPath = from.rootPath;
    to->clusterBytes = from.clusterBytes;
    to->realIds = from.realIds;
    to->checkpoint = from.checkpoint;
    to->allocate(n - from.dead + extraEntries, from.pool.size() + extraNameBytes);

    std::vector<EntryId> newId(n, kNoEntry);
    for (EntryId id = 0; id < n; ++id) {
        if (from.attrs[id] & kDead)
            continue;
        newId[id] = to->count();
        const std::string_view name = from.name(id);
        to->nameOff.push(static_cast<uint32_t>(to->pool.size()));
        to->pool.append(name.data(), name.size() + 1);
        to->parent.push(from.parent[id]);
        to->size.push(from.size[id]);
        to->clusters.push(from.clusters[id]);
        to->mtime.push(from.mtime[id]);
        to->record.push(from.record[id]);
        to->seq.push(from.seq[id]);
        to->attrs.push(from.attrs[id] & kStoredAttrs);
    }
    to->firstChild.resize(to->count());
    to->nextSibling.resize(to->count());
    for (EntryId id = 0; id < to->count(); ++id) {
        if (to->parent[id] != kNoEntry)
            to->parent[id] = newId[to->parent[id]];
    }
    to->root = newId[from.root];
    [[maybe_unused]] const bool ok = to->linkRecords(true, extraEntries) && to->linkTree(true);
    assert(ok);
    return std::make_shared<VolumeIndex>(std::move(to));
}

const std::string &VolumeIndex::rootPath() const { return d_->rootPath; }

Checkpoint VolumeIndex::checkpoint() const
{
    const std::shared_lock lock(d_->mutex);
    return d_->checkpoint;
}

void VolumeIndex::setCheckpoint(Checkpoint c)
{
    const std::unique_lock lock(d_->mutex);
    d_->checkpoint = c;
}

size_t VolumeIndex::memoryBytes() const
{
    const Impl &d = *d_;
    return d.nameOff.bytes() + d.parent.bytes() + d.firstChild.bytes() + d.nextSibling.bytes()
        + d.size.bytes() + d.clusters.bytes() + d.mtime.bytes() + d.record.bytes() + d.seq.bytes()
        + d.attrs.bytes() + d.pool.bytes() + d.idOfRecord.bytes();
}

// --------------------------------------------------------------------- Builder

struct VolumeIndex::Builder::Impl {
    struct Staged {
        uint64_t frn, parentFrn, size;
        uint32_t clusters, mtime;
        uint16_t attrs, nameBytes;
    };
    struct Chunk {
        std::vector<Staged> entries;
        std::string names;
    };
    VolumeIndex::Impl shape; // path, cluster size and id kind only
    uint64_t rootFrn = 0;
    bool haveRoot = false;
    std::vector<Chunk> chunks{1};
};

VolumeIndex::Builder::Builder(std::string rootPath, uint64_t rootFrn, uint32_t clusterBytes)
    : d_(std::make_unique<Impl>())
{
    d_->shape.rootPath = normalizePath(rootPath);
    d_->shape.clusterBytes = std::max(1u, clusterBytes);
    d_->shape.realIds = seqOf(rootFrn) != 0;
    d_->rootFrn = rootFrn;
}
VolumeIndex::Builder::~Builder() = default;
VolumeIndex::Builder::Builder(Builder &&) noexcept = default;
VolumeIndex::Builder &VolumeIndex::Builder::operator=(Builder &&) noexcept = default;

bool VolumeIndex::Builder::add(const RawEntry &e)
{
    Impl &d = *d_;
    Impl::Chunk &chunk = d.chunks.back();
    const bool isRoot = e.frn == d.rootFrn;
    if (!validFrn(e.frn) || (isRoot && d.haveRoot))
        return false;
    if (!isRoot && (!validFrn(e.parentFrn) || e.frn == e.parentFrn || !validName(e.name)))
        return false;
    const std::string_view name = isRoot ? std::string_view{} : e.name;
    if (chunk.names.size() + name.size() + 1 > kMaxPoolBytes || chunk.entries.size() >= kMaxEntries)
        return false;
    d.haveRoot |= isRoot;

    const auto attrs = static_cast<uint16_t>((e.attrs & kStoredAttrs) | (isRoot ? kDir : 0));
    const bool dir = attrs & kDir;
    chunk.entries.push_back({e.frn, e.parentFrn, dir ? 0 : e.size,
                             dir ? 0 : d.shape.toClusters(e.allocated), toSeconds(e.mtimeMs), attrs,
                             static_cast<uint16_t>(name.size())});
    chunk.names.append(name);
    chunk.names.push_back('\0');
    return true;
}

void VolumeIndex::Builder::merge(Builder &&other)
{
    for (Impl::Chunk &chunk : other.d_->chunks) {
        if (!chunk.entries.empty())
            d_->chunks.insert(d_->chunks.end() - 1, std::move(chunk));
    }
    d_->haveRoot |= other.d_->haveRoot;
    other.d_->chunks.assign(1, {});
}

std::shared_ptr<VolumeIndex> VolumeIndex::Builder::finish(Checkpoint checkpoint)
{
    Impl &b = *d_;
    size_t n = 0, bytes = 0;
    for (const Impl::Chunk &chunk : b.chunks) {
        n += chunk.entries.size();
        bytes += chunk.names.size();
    }
    if (!b.haveRoot || n > kMaxEntries || bytes > kMaxPoolBytes)
        return nullptr;

    auto index = std::make_unique<VolumeIndex::Impl>();
    VolumeIndex::Impl &d = *index;
    d.rootPath = b.shape.rootPath;
    d.clusterBytes = b.shape.clusterBytes;
    d.realIds = b.shape.realIds;
    d.checkpoint = checkpoint;
    d.allocate(n, bytes);

    std::vector<uint64_t> parentFrn;
    parentFrn.reserve(n);
    const uint64_t highest = maxRecord(n);
    for (Impl::Chunk &chunk : b.chunks) {
        uint32_t offset = static_cast<uint32_t>(d.pool.size());
        d.pool.append(chunk.names.data(), chunk.names.size());
        for (const Impl::Staged &e : chunk.entries) {
            if (e.frn == b.rootFrn && d.root == kNoEntry)
                d.root = d.count();
            const bool usable = recordOf(e.frn) <= highest;
            d.dead += !usable;
            d.nameOff.push(offset);
            d.size.push(e.size);
            d.clusters.push(e.clusters);
            d.mtime.push(e.mtime);
            d.record.push(recordOf(e.frn));
            d.seq.push(seqOf(e.frn));
            d.attrs.push(static_cast<uint16_t>(e.attrs | (usable ? 0 : kDead)));
            parentFrn.push_back(e.parentFrn);
            offset += e.nameBytes + 1u;
        }
        chunk = {};
    }
    d.firstChild.resize(n);
    d.nextSibling.resize(n);
    d.parent.resize(n);
    if (!d.linkRecords(false))
        return nullptr;
    for (EntryId id = 0; id < n; ++id)
        d.parent[id] = id == d.root ? kNoEntry : d.idOf(parentFrn[id]);
    if (!d.linkTree(false))
        return nullptr;
    return std::make_shared<VolumeIndex>(std::move(index));
}

// ---------------------------------------------------------------------- Reader

VolumeIndex::Reader::Reader(const VolumeIndex &v) : v_(*v.d_), l_(v.d_->mutex) {}
uint32_t VolumeIndex::Reader::count() const { return v_.count(); }
uint32_t VolumeIndex::Reader::liveCount() const { return v_.count() - v_.dead; }
EntryId VolumeIndex::Reader::root() const { return v_.root; }
EntryId VolumeIndex::Reader::parent(EntryId id) const { return v_.parent[id]; }
EntryId VolumeIndex::Reader::firstChild(EntryId id) const
{
    return v_.isDir(id) ? v_.nextLive(v_.firstChild[id]) : kNoEntry;
}
EntryId VolumeIndex::Reader::nextSibling(EntryId id) const { return v_.nextLive(v_.nextSibling[id]); }
EntryId VolumeIndex::Reader::find(std::string_view absPath) const { return v_.find(absPath); }
std::string_view VolumeIndex::Reader::name(EntryId id) const { return v_.name(id); }
std::string VolumeIndex::Reader::path(EntryId id) const { return v_.path(id); }
uint64_t VolumeIndex::Reader::size(EntryId id) const { return v_.size[id]; }
uint64_t VolumeIndex::Reader::allocated(EntryId id) const
{
    return uint64_t(v_.clusters[id]) * v_.clusterBytes;
}
int64_t VolumeIndex::Reader::mtimeMs(EntryId id) const { return int64_t(v_.mtime[id]) * 1000; }
uint16_t VolumeIndex::Reader::attrs(EntryId id) const { return v_.attrs[id]; }

} // namespace qtx
