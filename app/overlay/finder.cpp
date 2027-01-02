#include "overlay/finder.h"

#include "core/os.h"
#include "core/utf.h"
#include "listing/dirview.h"
#include "shell/appcontext.h"
#include "view/format.h"

#include <deque>

namespace {

constexpr int kBatchMs = 50;

std::vector<std::string> termsOf(const std::string &text)
{
    std::vector<std::string> terms;
    const std::string folded = qtx::foldCase(text);
    for (size_t at = 0; at < folded.size();) {
        const size_t end = std::min(folded.find(' ', at), folded.size());
        if (end > at)
            terms.push_back(folded.substr(at, end - at));
        at = end + 1;
    }
    return terms;
}

} // namespace

Finder::Finder(AppContext &ctx, QObject *parent) : QObject(parent), ctx_(ctx) {}

void Finder::stop()
{
    token_.cancel();
    hits_.clear();
    total_ = 0;
    running_ = false;
}

void Finder::start(const QString &text, const QString &under)
{
    token_.cancel();
    running_ = first_ = true;
    const qtx::VolumeState *volume = under.isEmpty() ? nullptr : ctx_.volumeState(under);
    if (!under.isEmpty() && (!volume || volume->source == qtx::VolumeState::Nothing))
        return readFolders(toNative(text), toNative(under));
    token_ = ctx_.index().search({.text = toNative(text), .under = toNative(under), .limit = kMost}, [this](qtx::SearchResult r) {
        hits_ = std::move(r.hits);
        total_ = r.total;
        ms_ = r.ms;
        running_ = false;
        Q_EMIT changed(true);
    });
}

// Breadth first, so that what is near comes early. Links are found but not followed.
void Finder::readFolders(const std::string &text, const std::string &under)
{
    ctx_.jobs().run(qtx::Lane::Io, token_.renew(), [this, jobs = &ctx_.jobs(), terms = termsOf(text), under](const qtx::CancelToken &token) {
        QElapsedTimer clock;
        clock.start();
        qint64 sent = 0;
        auto batch = std::make_shared<std::vector<qtx::Hit>>();
        quint64 total = 0, kept = 0;
        const auto send = [&](bool last) {
            sent = clock.elapsed();
            jobs->post(token, [this, batch = std::exchange(batch, std::make_shared<std::vector<qtx::Hit>>()), total,
                               ms = double(clock.nsecsElapsed()) / 1e6, last] {
                const bool restarted = std::exchange(first_, false);
                if (restarted)
                    hits_.clear();
                hits_.insert(hits_.end(), std::make_move_iterator(batch->begin()), std::make_move_iterator(batch->end()));
                total_ = total;
                ms_ = ms;
                running_ = !last;
                Q_EMIT changed(restarted);
            });
        };
        std::deque<std::string> folders{under};
        while (!folders.empty() && !token.cancelled()) {
            const std::string folder = std::move(folders.front());
            folders.pop_front();
            qtx::ListingPtr listing;
            qtx::listDirectory(folder, token, [&](qtx::ListEvent e) { listing = std::move(e.listing); });
            for (uint32_t row = 0; listing && row < listing->entries.size(); ++row) {
                const qtx::Entry &e = listing->entries[row];
                const std::string_view name = listing->name(row);
                const bool dir = e.attrs & qtx::kDir && !(e.attrs & qtx::kReparse);
                const std::string folded = qtx::foldCase(name);
                const bool match = !terms.empty() && std::ranges::all_of(terms, [&](const std::string &t) { return folded.find(t) != std::string::npos; });
                if (!match && !dir)
                    continue;
                std::string path = qtx::joinPath(folder, name);
                if (match && ++total && kept < quint64(kMost)) {
                    ++kept;
                    const auto at = uint32_t(path.size() - name.size());
                    batch->push_back({path, at, e.attrs & qtx::kDir ? qtx::kUnknownSize : e.size, e.mtimeMs, e.attrs, 0});
                }
                if (dir)
                    folders.push_back(std::move(path));
            }
            if (clock.elapsed() - sent >= kBatchMs)
                send(false);
        }
        if (!token.cancelled())
            send(true);
    });
}
