#include "core/os.h"
#include "core/utf.h"
#include "ops/ops_p.h"

#include <chrono>

namespace qtx::ops {

// ---- Work

void Work::problem(std::string from, std::string to, Why why, Status status)
{
    if (why == Why::NoSpace)
        fatal_ = true;
    const std::lock_guard lock(mutex);
    if (result.status)
        result.status = status ? Status{Err::Io, 0} : status;
    ++result.problemCount;
    if (result.problems.size() < kMaxProblems)
        result.problems.push_back({std::move(from), std::move(to), status, why});
}

void Work::setItem(size_t index, Why why, Status status)
{
    const std::lock_guard lock(mutex);
    if (index < result.items.size() && result.items[index].why == Why::None) {
        result.items[index].why = why;
        result.items[index].status = status;
    }
}

void Work::tick(std::string_view current)
{
    if (!emit)
        return;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    if (now - lastTick_.load(std::memory_order_relaxed) < 50)
        return;
    const std::unique_lock lock(tickMutex_, std::try_to_lock);
    if (!lock || now - lastTick_ < 50)
        return;
    lastTick_ = now;
    emit({itemsDone, itemsTotal, bytesDone, bytesTotal, std::string(current)});
}

// ---- Digest

namespace {

uint64_t mix(uint64_t h)
{
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 33);
}

void addTree(const std::string &path, const Info &info, uint64_t id, uint64_t &sum, bool &complete)
{
    const int64_t sec = info.mtimeMs >= 0 ? info.mtimeMs / 1000 : (info.mtimeMs - 999) / 1000;
    sum += Digest::entry(id, info.isDir, info.isLink, info.size, sec);
    if (!info.isDir)
        return;
    std::vector<std::pair<std::string, Info>> children;
    if (!listInfos(path, children))
        complete = false;
    for (const auto &[name, child] : children) {
        complete &= child.exists;
        addTree(joinPath(path, name), child, Digest::child(id, name), sum, complete);
    }
}

} // namespace

uint64_t Digest::root() { return 0x9e3779b97f4a7c15ull; }

uint64_t Digest::child(uint64_t parent, std::string_view name)
{
    uint64_t h = mix(parent ^ name.size());
    for (const char c : name)
        h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return mix(h);
}

uint64_t Digest::entry(uint64_t path, bool isDir, bool isLink, uint64_t size, int64_t mtimeSec)
{
    if (isDir || isLink)
        return mix(path + (isLink ? 2 : 1));
    return mix(mix(path + 3) ^ mix(size * 31 + static_cast<uint64_t>(mtimeSec >> 1)));
}

uint64_t digestTree(const std::string &path, bool &complete)
{
    uint64_t sum = 0;
    const Info info = lookup(path);
    complete = info.exists;
    addTree(path, info, Digest::root(), sum, complete);
    return sum;
}

uint64_t emptyDirDigest() { return Digest::entry(Digest::root(), true, false, 0, 0); }

Why unchanged(const Step &step)
{
    const Info info = lookup(step.to);
    if (!info.exists)
        return whyOf(info.status);
    bool complete = false;
    return digestTree(step.to, complete) == step.digest && complete ? Why::None : Why::Changed;
}

bool originalRemains(const Step &step)
{
    bool complete = false;
    return !step.from.empty() && digestTree(step.from, complete) == step.digest && complete;
}

void revertRename(Work &w, const Step &step)
{
    const Info info = lookup(step.to);
    const Why why = !info.exists                                       ? whyOf(info.status)
        : info.dev != step.dev || info.ino != step.ino ? Why::Changed
                                                                       : Why::None;
    if (why != Why::None) {
        w.result.items.push_back({step.to, step.from, {}, Why::None});
        w.setItem(w.result.items.size() - 1, why, info.status);
        w.problem(step.to, step.from, why, info.status);
        return;
    }
    OpRequest back;
    back.kind = OpKind::Rename;
    back.sources = {step.to};
    back.newName = baseName(step.from);
    rename(w, back);
}

// ---- names

std::string baseName(const std::string &path)
{
    size_t at = path.size();
    while (at > 0 && !isSeparator(path[at - 1]))
        --at;
    return path.substr(at);
}

std::string pathKey(const std::string &path)
{
    static const bool folds = sameFileName("a", "A");
    return folds ? foldCase(path) : path;
}

std::string uniquePath(const std::string &path, bool isDir, const std::unordered_set<std::string> *taken)
{
    const std::string dir = parentPath(path), name = baseName(path);
    size_t dot = isDir ? std::string::npos : name.rfind('.');
    if (dot == 0)
        dot = std::string::npos;
    if (dot != std::string::npos && dot > 4 && std::string_view(name).substr(dot - 4, 4) == ".tar")
        dot -= 4;
    const std::string extension = dot == std::string::npos ? "" : name.substr(dot);
    const std::string stem = name.substr(0, dot);
    for (uint64_t n = 2;; ++n) {
        const std::string suffix = " (" + std::to_string(n) + ")" + extension;
        std::string base = stem;
        while (!base.empty() && checkName(base + suffix) == Why::NameTooLong) {
            size_t cut = base.size() - 1; // whole code points
            while (cut > 0 && (static_cast<unsigned char>(base[cut]) & 0xC0) == 0x80)
                --cut;
            base.resize(cut);
        }
        std::string candidate = joinPath(dir, base + suffix);
        if (taken && taken->contains(pathKey(candidate)))
            continue;
        const Info info = lookup(candidate);
        if (!info.exists)
            return candidate; // also when the folder is unreadable: creating it then reports why
    }
}

std::vector<std::string> topmost(const std::vector<std::string> &sources)
{
    std::vector<std::string> out;
    std::unordered_set<std::string> all, seen;
    for (const std::string &s : sources)
        all.insert(pathKey(normalizePath(s)));
    for (const std::string &s : sources) {
        const std::string path = normalizePath(s);
        bool inside = !seen.insert(pathKey(path)).second;
        for (std::string up = parentPath(path); !inside && !up.empty(); up = parentPath(up))
            inside = all.contains(pathKey(up));
        if (!inside)
            out.push_back(path);
    }
    return out;
}

// ---- planning

namespace {

ItemInfo itemInfo(const Info &i) { return {i.isDir, i.isLink, i.size, i.mtimeMs}; }

class Planner {
public:
    Planner(const OpRequest &request, Work &work, std::vector<Collision> *collisions)
        : request_(request), work_(work), collisions_(collisions), move_(request.kind == OpKind::Move)
    {
        for (const Choice &c : request.choices)
            policies_[pathKey(normalizePath(c.from))] = c.policy;
    }

    Plan run()
    {
        const bool explicitTargets = !request_.targets.empty();
        Why destWhy = Why::None;
        Status destStatus;
        if (!explicitTargets) {
            const Info dest = lookupTarget(request_.destDir);
            if (!dest.exists) {
                destWhy = whyOf(dest.status);
                destStatus = dest.status;
            } else if (!dest.isDir) {
                destWhy = Why::NotFound;
                destStatus = {Err::NotADirectory, 0};
            }
        }
        for (size_t i = 0; i < request_.sources.size(); ++i) {
            const std::string from = normalizePath(request_.sources[i]);
            const std::string name = baseName(from);
            const std::string to = explicitTargets
                ? (i < request_.targets.size() ? normalizePath(request_.targets[i]) : std::string())
                : joinPath(normalizePath(request_.destDir), name);
            item_ = work_.result.items.size();
            work_.result.items.push_back({from, to, {}, Why::None});
            if (work_.stopped()) {
                work_.setItem(item_, Why::Cancelled);
                continue;
            }
            const Info info = lookup(from);
            if (destWhy != Why::None)
                refuse(from, to, destWhy, destStatus);
            else if (!info.exists)
                refuse(from, to, whyOf(info.status), info.status);
            else if (isRoot(from, info))
                refuse(from, to, Why::IsRoot);
            else if (to.empty() || name == "." || name == "..")
                refuse(from, to, Why::InvalidName);
            else if (info.isDir && isWithin(parentPath(to), info, from))
                refuse(from, to, Why::IntoItself);
            else
                visit(from, to, info, true);
        }
        return std::move(plan_);
    }

private:
    void refuse(const std::string &from, const std::string &to, Why why, Status status = {})
    {
        if (collisions_)
            return;
        work_.setItem(item_, why, status);
        work_.problem(from, to, why, status);
    }

    // The same directory entry, reached by another spelling or through a link.
    static bool sameEntry(const std::string &from, const Info &a, const std::string &to, const Info &b)
    {
        if (from == to || (a.isDir && a.sameAs(b)))
            return true;
        return a.sameAs(b) && foldCase(baseName(from)) == foldCase(baseName(to))
            && lookupTarget(parentPath(from)).sameAs(lookupTarget(parentPath(to)));
    }

    void visit(const std::string &from, std::string to, const Info &in, bool top)
    {
        const auto listed = policies_.find(pathKey(from));
        const bool chosen = listed != policies_.end();
        const Policy policy = chosen ? listed->second : Policy::Skip;
        const auto claimed = taken_.contains(pathKey(to));
        const Info existing = claimed ? Info{} : lookup(to);
        bool replace = false;

        if (existing.exists || claimed) {
            if (existing.exists && sameEntry(from, in, to, existing)) {
                if (move_ || policy != Policy::KeepBoth)
                    return refuse(from, to, Why::SameFile);
                if (!collisions_)
                    to = uniquePath(to, in.isDir, &taken_);
            } else {
                const bool merge = existing.exists && in.isDir && existing.isDir
                    && (!chosen || policy == Policy::Replace);
                if (merge)
                    return mergeInto(from, to);
                if (collisions_) {
                    const ItemInfo other = claimed ? firsts_[pathKey(to)] : itemInfo(existing);
                    collisions_->push_back(
                        {from, to, itemInfo(in), other, !in.isDir && !other.isDir && !claimed});
                    return;
                }
                if (!chosen)
                    return refuse(from, to, Why::Exists);
                if (policy == Policy::Skip) {
                    if (top)
                        work_.setItem(item_, Why::Skipped);
                    return;
                }
                if (policy == Policy::KeepBoth || claimed) {
                    to = uniquePath(to, in.isDir, &taken_);
                } else if (in.isDir || existing.isDir) {
                    return refuse(from, to, Why::TypeMismatch);
                } else if (in.isLink && lookupTarget(from).sameAs(existing)) {
                    return refuse(from, to, Why::SameFile); // a link would replace its own target
                } else {
                    replace = true;
                }
            }
        }
        taken_.insert(pathKey(to));
        if (collisions_) {
            firsts_[pathKey(to)] = itemInfo(in);
            return;
        }
        if (top) {
            const std::lock_guard lock(work_.mutex);
            work_.result.items[item_].to = to;
        }
        plan_.actions.push_back({from, std::move(to), in, replace, item_});
    }

    void mergeInto(const std::string &from, const std::string &to)
    {
        if (!collisions_) {
            const Info info = lookup(from);
            plan_.merged.push_back({from, item_, info.dev, info.ino});
        }
        std::vector<std::string> names;
        if (const Status s = listNames(from, names); !s)
            refuse(from, to, whyOf(s), s);
        for (const std::string &name : names) {
            if (work_.stopped())
                return work_.setItem(item_, Why::Cancelled);
            const std::string child = joinPath(from, name);
            const Info info = lookup(child);
            if (!info.exists)
                refuse(child, joinPath(to, name), whyOf(info.status), info.status);
            else
                visit(child, joinPath(to, name), info, false);
        }
    }

    const OpRequest &request_;
    Work &work_;
    std::vector<Collision> *collisions_;
    const bool move_;
    std::unordered_map<std::string, Policy> policies_;
    std::unordered_set<std::string> taken_;            // targets of earlier actions
    std::unordered_map<std::string, ItemInfo> firsts_; // what those will be, for check()
    size_t item_ = 0;
    Plan plan_;
};

} // namespace

Plan planTransfer(const OpRequest &request, Work &work, std::vector<Collision> *collisions)
{
    return Planner(request, work, collisions).run();
}

} // namespace qtx::ops
