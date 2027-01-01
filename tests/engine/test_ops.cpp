#include "test.h"

#include "core/os.h"
#include "core/utf.h"
#include "ops/fileops.h"
#include "ops/ops_p.h"
#include "ops/shellop_win.h" // its portable part

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include "ops/linux_p.h"

#include <fcntl.h>
#include <fstream>
#include <sched.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// Everything here happens inside a test::TempDir or a tmpfs mounted in one. The guard for
// real roots is tested as a question (isRoot), never by asking for a real root's deletion.
using namespace qtx;
using test::readFile;
using test::writeFile;

namespace {

// Plays the UI thread: callbacks run inside wait().
class Ui {
public:
    Poster poster()
    {
        return [this](Task t) {
            const std::lock_guard lock(m_);
            q_.push_back(std::move(t));
            cv_.notify_one();
        };
    }
    void wait(const bool &done)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done) {
            std::unique_lock lock(m_);
            if (!cv_.wait_until(lock, until, [this] { return !q_.empty(); })) {
                test::fail(__FILE__, __LINE__, "operation did not finish");
                throw test::Abort{};
            }
            Task t = std::move(q_.front());
            q_.pop_front();
            lock.unlock();
            t();
        }
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Task> q_;
};

struct Rig {
#ifndef _WIN32
    // Each rig has its own home trash on the volume of the test folder.
    Rig() { setenv("XDG_DATA_HOME", dir.dir("xdg").c_str(), 1); }
#endif
    test::TempDir dir;
    Ui ui;
    FileOps ops{ui.poster()};

    OpResult run(OpRequest r, FileOps::OnProgress p = nullptr)
    {
        OpResult out;
        bool done = false;
        ops.start(std::move(r), std::move(p), [&](OpResult x) { out = std::move(x); done = true; });
        ui.wait(done);
        return out;
    }
    OpResult undo() { return back(&FileOps::undo); }
    OpResult redo() { return back(&FileOps::redo); }
    CheckResult check(OpRequest r)
    {
        CheckResult out;
        bool done = false;
        ops.check(std::move(r), [&](CheckResult x) { out = std::move(x); done = true; });
        ui.wait(done);
        return out;
    }

private:
    OpResult back(CancelToken (FileOps::*fn)(void *, FileOps::OnProgress, FileOps::OnResult))
    {
        OpResult out;
        bool done = false;
        (ops.*fn)(nullptr, nullptr, [&](OpResult x) { out = std::move(x); done = true; });
        ui.wait(done);
        return out;
    }
};

OpRequest request(OpKind kind, std::vector<std::string> sources, std::string dest = {}, std::vector<Choice> c = {})
{
    OpRequest r;
    r.kind = kind;
    r.sources = std::move(sources);
    r.destDir = std::move(dest);
    r.choices = std::move(c);
    return r;
}
OpRequest renameTo(std::string from, std::string name)
{
    OpRequest r = request(OpKind::Rename, {std::move(from)});
    r.newName = std::move(name);
    return r;
}
OpRequest folder(std::string dir, std::string name)
{
    OpRequest r = request(OpKind::NewFolder, {}, std::move(dir));
    r.newName = std::move(name);
    return r;
}

std::filesystem::path native(const std::string &p)
{
#ifdef _WIN32
    return widePath(p);
#else
    return p;
#endif
}
bool exists(const std::string &p) { return std::filesystem::exists(std::filesystem::symlink_status(native(p))); }

std::map<std::string, std::string> tree(const std::string &root)
{
    std::map<std::string, std::string> out;
    if (!exists(root))
        return out;
    const std::filesystem::path top = native(root);
    for (const auto &e : std::filesystem::recursive_directory_iterator(top)) {
#ifdef _WIN32 // by hand: libstdc++ cannot do this with such paths
        std::string key = toWtf8(e.path().u16string().substr(top.u16string().size() + 1));
        std::replace(key.begin(), key.end(), '\\', '/');
#else
        const std::string key = e.path().lexically_relative(top).string(); // odd bytes as they are
#endif
        const auto describe = [&]() -> std::string {
            return e.is_symlink()     ? "-> " + std::filesystem::read_symlink(e.path()).generic_string()
                : e.is_directory()    ? "<dir>"
                : e.is_regular_file() ? std::to_string(e.file_size()) + ":" + readFile(joinPath(root, key)).substr(0, 64)
                                      : "<special>";
        };
#ifdef _WIN32 // after a cancel the shell may still be removing the files it was busy with
        try {
            out[key] = describe();
        } catch (const std::filesystem::filesystem_error &) {
            if (GetFileAttributesW(e.path().c_str()) != INVALID_FILE_ATTRIBUTES)
                throw;
        }
#else
        out[key] = describe();
#endif
    }
    return out;
}
Why why(const OpResult &r) { return r.items.empty() ? Why::None : r.items.front().why; }

} // namespace

TEST(ops, names)
{
    CHECK_EQ(checkName(""), Why::InvalidName);
    CHECK_EQ(checkName(".."), Why::InvalidName);
    CHECK_EQ(checkName("a/b"), Why::InvalidName);
    CHECK_EQ(checkName("report (2).pdf"), Why::None);
    CHECK_EQ(checkName(std::string(300, 'a')), Why::NameTooLong);
}

TEST(ops, roots_are_recognised)
{
    const test::TempDir dir;
#ifdef _WIN32
    const std::string root = "C:\\";
#else
    const std::string root = "/";
#endif
    CHECK(ops::isRoot(root, ops::lookup(root)));
    CHECK(!ops::isRoot(dir.path(), ops::lookup(dir.path())));
}

TEST(ops, copy_undo_redo)
{
    Rig t;
    writeFile(joinPath(t.dir.dir("src/sub"), "a.txt"), "hello");
    writeFile(t.dir / "src/b.bin", std::string(700000, 'b'));
    const std::string dst = t.dir.dir("dst");
    const auto before = tree(t.dir / "src");
    const OpResult r = t.run(request(OpKind::Copy, {t.dir / "src"}, dst));
    CHECK(r.status);
    CHECK_EQ(r.problemCount, 0u);
#ifndef _WIN32 // wine reports no progress inside a folder
    CHECK_EQ(r.done, 4u);
#endif
    CHECK(r.undoId != 0);
    CHECK(tree(dst + "/src") == before);
    REQUIRE(t.ops.canUndo());
    CHECK_EQ(t.ops.undoKind(), OpKind::Copy);
    CHECK(t.undo().status);
    CHECK(!exists(dst + "/src"));
    CHECK(tree(t.dir / "src") == before);
    REQUIRE(t.ops.canRedo());
    CHECK(t.redo().status);
    CHECK(tree(dst + "/src") == before);
    CHECK(t.undo().status);
    CHECK(!exists(dst + "/src"));
}

TEST(ops, undo_of_a_copy_that_was_edited_is_refused)
{
    Rig t;
    t.dir.dir("src");
    writeFile(t.dir / "src/a", "one");
    const std::string dst = t.dir.dir("dst");
    t.run(request(OpKind::Copy, {t.dir / "src"}, dst));
    writeFile(dst + "/src/new", "my work");
    CHECK_EQ(why(t.undo()), Why::Changed);
    CHECK_EQ(readFile(dst + "/src/new"), "my work");
    CHECK_EQ(readFile(dst + "/src/a"), "one");
}

TEST(ops, move_undo_redo)
{
    Rig t;
    t.dir.dir("src");
    writeFile(t.dir / "src/a", "one");
    const std::string dst = t.dir.dir("dst");
    CHECK(t.run(request(OpKind::Move, {t.dir / "src"}, dst)).status);
    CHECK(!exists(t.dir / "src"));
    CHECK_EQ(readFile(dst + "/src/a"), "one");
    CHECK(t.undo().status);
    CHECK(!exists(dst + "/src"));
    CHECK_EQ(readFile(t.dir / "src/a"), "one");
    CHECK(t.redo().status);
    CHECK_EQ(readFile(dst + "/src/a"), "one");
    writeFile(t.dir / "src", "another"); // the old place is taken meanwhile
    CHECK_EQ(why(t.undo()), Why::Exists);
    CHECK_EQ(readFile(t.dir / "src"), "another");
    CHECK_EQ(readFile(dst + "/src/a"), "one");
}

TEST(ops, undo_of_a_move_whose_target_was_swapped_is_refused)
{
    Rig t;
    writeFile(t.dir / "a", "one");
    const std::string dst = t.dir.dir("dst");
    t.run(request(OpKind::Move, {t.dir / "a"}, dst));
    std::filesystem::rename(native(dst + "/a"), native(dst + "/kept"));
    writeFile(dst + "/a", "someone else's");
    CHECK_EQ(why(t.undo()), Why::Changed);
    CHECK_EQ(readFile(dst + "/a"), "someone else's");
    CHECK(!exists(t.dir / "a"));
}

TEST(ops, collisions_and_policies)
{
    Rig t;
    t.dir.dir("in/d/deep");
    t.dir.dir("in/mixed");
    for (const char *n : {"f", "g", "h", "d/same"})
        writeFile(t.dir / (std::string("in/") + n), std::string("new ") + n);
    writeFile(t.dir / "in/d/only", "only");
    writeFile(t.dir / "in/d/deep/x", "x");
    const std::string dst = t.dir.dir("dst");
    t.dir.dir("dst/d");
    for (const char *n : {"f", "g", "h", "d/same", "mixed"})
        writeFile(t.dir / (std::string("dst/") + n), std::string("old ") + n);
    writeFile(dst + "/d/mine", "mine");
    const std::vector<std::string> all{t.dir / "in/d", t.dir / "in/f", t.dir / "in/g", t.dir / "in/h", t.dir / "in/mixed"};
    const CheckResult c = t.check(request(OpKind::Copy, all, dst));
    REQUIRE(c.collisions.size() == 5);
    CHECK_EQ(c.collisions[0].from, normalizePath(t.dir / "in/d/same"));
    CHECK_EQ(c.collisions[1].existing.size, 5u);
    CHECK(c.collisions[1].canReplace);
    CHECK(!c.collisions[4].canReplace);

    // Without answers nothing is overwritten and every collision is reported.
    OpResult r = t.run(request(OpKind::Copy, all, dst));
    CHECK_EQ(r.problemCount, 5u);
    CHECK_EQ(r.problems[0].why, Why::Exists);
    CHECK_EQ(readFile(dst + "/f"), "old f");
    CHECK_EQ(readFile(dst + "/d/same"), "old d/same");
    CHECK_EQ(readFile(dst + "/d/only"), "only");
    CHECK(t.undo().status);
    CHECK(!exists(dst + "/d/only") && !exists(dst + "/d/deep"));
    CHECK_EQ(readFile(dst + "/d/mine"), "mine");

    r = t.run(request(OpKind::Copy, all, dst,
                      {{t.dir / "in/f", Policy::Replace},
                       {t.dir / "in/g", Policy::Skip},
                       {t.dir / "in/h", Policy::KeepBoth},
                       {t.dir / "in/mixed", Policy::Replace},
                       {t.dir / "in/d/same", Policy::KeepBoth}}));
    CHECK_EQ(readFile(dst + "/f"), "new f");
    CHECK_EQ(readFile(dst + "/g"), "old g");
    CHECK_EQ(r.items[2].why, Why::Skipped);
    CHECK_EQ(readFile(dst + "/h"), "old h");
    CHECK_EQ(readFile(dst + "/h (2)"), "new h");
    CHECK_EQ(readFile(dst + "/mixed"), "old mixed");
    CHECK_EQ(r.problemCount, 1u);
    CHECK_EQ(r.problems[0].why, Why::TypeMismatch);
    CHECK_EQ(r.replaced, 1u);
    CHECK_EQ(readFile(dst + "/d/same (2)"), "new d/same");
    const OpResult undone = t.undo();
    CHECK(undone.status);
    CHECK_EQ(undone.replaced, 1u); // there is no way back for this one, and undo says so
    CHECK_EQ(readFile(dst + "/f"), "new f");
    CHECK(!exists(dst + "/h (2)"));
    CHECK(t.redo().status);
    CHECK_EQ(t.undo().replaced, 1u); // also the second time
}

TEST(ops, move_merges_folders_and_undo_splits_them)
{
    Rig t;
    t.dir.dir("in/d/sub");
    writeFile(t.dir / "in/d/a", "a");
    writeFile(t.dir / "in/d/sub/b", "b");
    writeFile(t.dir / "in/d/f.txt", "new");
    t.dir.dir("dst/d/sub");
    writeFile(t.dir / "dst/d/f.txt", "old");
    writeFile(t.dir / "dst/d/sub/c", "c");
    const auto in = tree(t.dir / "in"), out = tree(t.dir / "dst");
    CHECK(t.run(request(OpKind::Move, {t.dir / "in/d"}, t.dir / "dst", {{t.dir / "in/d/f.txt", Policy::KeepBoth}})).status);
    CHECK(!exists(t.dir / "in/d"));
    CHECK_EQ(readFile(t.dir / "dst/d/f (2).txt"), "new");
    CHECK_EQ(readFile(t.dir / "dst/d/f.txt"), "old");
    CHECK_EQ(readFile(t.dir / "dst/d/sub/b"), "b");
    const auto merged = tree(t.dir / "dst");
    CHECK(t.undo().status);
    CHECK(tree(t.dir / "in") == in);
    CHECK(tree(t.dir / "dst") == out);
    CHECK(t.redo().status);
    CHECK(tree(t.dir / "dst") == merged);
    CHECK(!exists(t.dir / "in/d"));
    // A skipped file stays where it was, and so does its folder.
    writeFile(joinPath(t.dir.dir("in/d"), "a"), "second");
    t.run(request(OpKind::Move, {t.dir / "in/d"}, t.dir / "dst", {{t.dir / "in/d/a", Policy::Skip}}));
    CHECK_EQ(readFile(t.dir / "in/d/a"), "second");
    CHECK_EQ(readFile(t.dir / "dst/d/a"), "a");
}

TEST(ops, two_sources_with_one_name_never_lose_either)
{
    for (const OpKind kind : {OpKind::Copy, OpKind::Move}) {
        Rig t;
        t.dir.dir("a");
        t.dir.dir("b");
        writeFile(t.dir / "a/n.txt", "A");
        writeFile(t.dir / "b/n.txt", "B");
        const std::string dst = t.dir.dir("dst");
        const std::vector<std::string> both{t.dir / "a/n.txt", t.dir / "b/n.txt"};
        CHECK_EQ(t.check(request(kind, both, dst)).collisions.size(), 1u);
        t.run(request(kind, both, dst, {{both[1], Policy::Replace}}));
        CHECK_EQ(readFile(dst + "/n.txt"), "A");
        CHECK_EQ(readFile(dst + "/n (2).txt"), "B");
    }
}

TEST(ops, refusals)
{
    Rig t;
    t.dir.dir("d/inner");
    writeFile(t.dir / "d/f", "data");
    const auto before = tree(t.dir / "d");
    for (const OpKind kind : {OpKind::Copy, OpKind::Move}) {
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d"}, t.dir / "d"))), Why::IntoItself);
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d"}, t.dir / "d/inner"))), Why::IntoItself);
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d"}, t.dir.path()))), Why::SameFile);
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d/f"}, t.dir / "d", {{t.dir / "d/f", Policy::Replace}}))), Why::SameFile);
        CHECK_EQ(why(t.run(request(kind, {t.dir / "gone"}, t.dir / "d"))), Why::NotFound);
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d/f"}, t.dir / "no such folder"))), Why::NotFound);
    }
    CHECK(tree(t.dir / "d") == before);
    CHECK(!t.ops.canUndo());
    // Copying beside itself is how a duplicate is made.
    t.run(request(OpKind::Copy, {t.dir / "d/f"}, t.dir / "d", {{t.dir / "d/f", Policy::KeepBoth}}));
    CHECK_EQ(readFile(t.dir / "d/f (2)"), "data");
}

TEST(ops, rename)
{
    Rig t;
    writeFile(t.dir / "a.txt", "a");
    writeFile(t.dir / "b.txt", "b");
    CHECK_EQ(why(t.run(renameTo(t.dir / "a.txt", "b.txt"))), Why::Exists);
    CHECK_EQ(why(t.run(renameTo(t.dir / "a.txt", "x/y"))), Why::InvalidName);
    CHECK_EQ(readFile(t.dir / "b.txt"), "b");
#ifdef _WIN32
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))
        return test::skip("wine reports success for a change of case, but keeps the old name");
#endif
    CHECK(t.run(renameTo(t.dir / "a.txt", "A.txt")).status);
    CHECK_EQ(tree(t.dir.path()).count("A.txt"), 1u);
    CHECK_EQ(tree(t.dir.path()).count("a.txt"), 0u);
    CHECK(t.undo().status);
    CHECK_EQ(tree(t.dir.path()).count("a.txt"), 1u);
    CHECK(t.redo().status);
    CHECK_EQ(tree(t.dir.path()).count("A.txt"), 1u);
}

TEST(ops, new_folder)
{
    Rig t;
    CHECK_EQ(t.run(folder(t.dir.path(), "New folder")).items[0].to, t.dir / "New folder");
    CHECK_EQ(t.run(folder(t.dir.path(), "New folder")).items[0].to, t.dir / "New folder (2)");
    CHECK(t.undo().status);
    CHECK(!exists(t.dir / "New folder (2)"));
    CHECK(t.redo().status);
    CHECK(exists(t.dir / "New folder (2)"));
    writeFile(t.dir / "New folder (2)/x", "kept");
    CHECK_EQ(why(t.undo()), Why::Changed);
    CHECK_EQ(readFile(t.dir / "New folder (2)/x"), "kept");
}

TEST(ops, delete_forever)
{
    Rig t;
    t.dir.dir("d/e/f");
    for (int i = 0; i < 200; ++i)
        writeFile(t.dir / ("d/e/" + std::to_string(i)), "x");
    writeFile(t.dir / "stay", "s");
    const OpResult r = t.run(request(OpKind::DeleteForever, {t.dir / "d", t.dir / "d/e", t.dir / "gone"}));
    CHECK_EQ(r.problemCount, 1u);
    CHECK(!exists(t.dir / "d"));
    CHECK(exists(t.dir / "stay"));
    CHECK(!t.ops.canUndo());
}

TEST(ops, only_what_the_bin_refuses_is_marked_no_trash)
{
    // The shell stops at the first item whose name begins with "big", or does not even begin
    // with a batch that holds one.
    for (const auto &[stride, beforehand] : {std::pair(3, false), {1, false}, {1000, false}, {1000, true}, {3, true}}) {
        std::vector<ops::ShellItem> items;
        for (int i = 0; i < 2000; ++i)
            items.push_back({.from = (i % stride == stride - 1 ? "big" : "ok") + std::to_string(i), .to = {}, .status = {}, .created = {}});
        items[5].why = Why::NotFound; // failed on its own, before anything ran
        ops::Work w(CancelToken{}, nullptr);
        size_t handed = 0;
        std::vector<std::string> binned;
        ops::recycleInBatches(w, items, [&](std::vector<ops::ShellItem> &batch) {
            handed += batch.size();
            if (beforehand && std::ranges::any_of(batch, [](const auto &i) { return i.why == Why::Cancelled && i.from.starts_with("big"); }))
                return true;
            for (size_t i = 0; i < batch.size(); ++i) {
                if (batch[i].why != Why::Cancelled)
                    continue;
                if (batch[i].from.starts_with("big"))
                    return true;
                batch[i].done = true;
                batch[i].why = Why::None;
                binned.push_back(batch[i].from);
            }
            return false;
        });
        for (size_t i = 0; i < items.size(); ++i) {
            const bool big = items[i].from.starts_with("big");
            CHECK_EQ(items[i].why, i == 5 ? Why::NotFound : big ? Why::NoTrash : Why::None);
            CHECK_EQ(items[i].done, !big && i != 5);
        }
        CHECK(std::adjacent_find(binned.begin(), binned.end()) == binned.end());
        CHECK(handed < 4 * items.size()); // not once more for every refusal
    }
    // A cancel leaves the rest alone.
    CancelToken token;
    ops::Work w(token, nullptr);
    std::vector<ops::ShellItem> items(4);
    ops::recycleInBatches(w, items, [&](std::vector<ops::ShellItem> &) { token.cancel(); return true; });
    CHECK_EQ(items[0].why, Why::Cancelled);
    CHECK_EQ(items[1].why, Why::Cancelled);
    CHECK_EQ(items[3].why, Why::Cancelled);
}

TEST(ops, shutdown_tells_whether_a_worker_is_stuck)
{
    test::TempDir dir;
    writeFile(dir / "f", "1");
    std::mutex gate;
    std::unique_lock closed(gate);
    std::atomic<bool> reached{false};
    {
        // Stands in for a system call that does not return.
        FileOps ops([&](Task) { reached = true; const std::lock_guard wait(gate); });
        CHECK(ops.shutdown(std::chrono::seconds(2))); // nothing runs
    }
    CHECK(FileOps::allWorkersEnded());
    {
        FileOps ops([&](Task) { reached = true; const std::lock_guard wait(gate); });
        ops.start(request(OpKind::Recycle, {}), nullptr, [](OpResult) {});
        while (!reached)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(!ops.shutdown(std::chrono::milliseconds(30)));
        const auto start = std::chrono::steady_clock::now();
        CHECK(!ops.shutdown(std::chrono::seconds(5))); // has waited already
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    }
    CHECK(!FileOps::allWorkersEnded()); // although its FileOps is gone
    closed.unlock();
    for (int i = 0; i < 2000 && !FileOps::allWorkersEnded(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(FileOps::allWorkersEnded());
}

TEST(ops, undo_stack_holds_fifty_steps)
{
    Rig t;
    for (int i = 0; i < 55; ++i)
        t.run(folder(t.dir.path(), "n" + std::to_string(i)));
    int undone = 0;
    for (; t.ops.canUndo(); ++undone)
        t.undo();
    CHECK_EQ(undone, int(kUndoSteps));
    CHECK(exists(t.dir / "n4") && !exists(t.dir / "n5"));
    t.redo();
    CHECK(t.ops.canRedo());
    t.run(folder(t.dir.path(), "fresh"));
    CHECK(!t.ops.canRedo()); // a new operation starts a new future
}

#ifndef _WIN32

namespace {

// A second volume, so that a move has to copy. In a mount namespace of its own, so that
// nothing outside this process ever sees it.
struct Mount {
    Mount(const std::string &at, const char *options) : path(at)
    {
        static const bool isolated = ::unshare(CLONE_NEWNS) == 0
            && ::mount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr) == 0;
        ok = isolated && ::mount("tmpfs", at.c_str(), "tmpfs", 0, options) == 0;
        if (!ok)
            test::skip("mounting needs root");
    }
    ~Mount()
    {
        if (ok)
            ::umount2(path.c_str(), MNT_DETACH);
    }
    std::string path;
    bool ok = false;
};

// Runs `body` as an ordinary user in a child process. False if it reported a failure.
bool asUser(const std::function<void()> &body)
{
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        if (geteuid() == 0 && (setgid(65534) != 0 || setuid(65534) != 0))
            _exit(3);
        int code = 0;
        try {
            body();
        } catch (...) {
            code = 2;
        }
        std::fflush(nullptr);
        _exit(code);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#define USER_CHECK(c)                                                      \
    do {                                                                   \
        if (!(c)) {                                                        \
            std::fprintf(stderr, "  %s:%d: %s\n", __FILE__, __LINE__, #c); \
            throw test::Abort{};                                           \
        }                                                                  \
    } while (false)

bool leftovers(const std::string &dir)
{
    for (const auto &[name, what] : tree(dir)) {
        if (name.find(".qtx-") != std::string::npos)
            return true;
    }
    return false;
}

} // namespace

TEST(ops, recycle_undo_redo)
{
    Rig t;
    t.dir.dir("one");
    t.dir.dir("two");
    writeFile(t.dir / "one/a b%.txt", "1");
    writeFile(t.dir / "two/a b%.txt", "2");
    CHECK(t.run(request(OpKind::Recycle, {t.dir / "one/a b%.txt", t.dir / "two/a b%.txt"})).status);
    CHECK_EQ(readFile(t.dir / "xdg/Trash/files/a b%.txt"), "1");
    CHECK_EQ(readFile(t.dir / "xdg/Trash/files/a b%.txt.2"), "2");
    const std::string info = readFile(t.dir / "xdg/Trash/info/a b%.txt.trashinfo");
    CHECK(info.starts_with("[Trash Info]\nPath=" + t.dir.path() + "/one/a%20b%25.txt\nDeletionDate=20"));
    CHECK(t.undo().status);
    CHECK_EQ(readFile(t.dir / "one/a b%.txt"), "1");
    CHECK_EQ(readFile(t.dir / "two/a b%.txt"), "2");
    CHECK(tree(t.dir / "xdg/Trash/info").empty());
    CHECK(t.redo().status);
    CHECK(!exists(t.dir / "one/a b%.txt"));
    writeFile(t.dir / "one/a b%.txt", "newer");
    const OpResult u = t.undo();
    CHECK_EQ(u.problemCount, 1u);
    CHECK_EQ(u.problems[0].why, Why::Exists);
    CHECK_EQ(readFile(t.dir / "one/a b%.txt"), "newer");
    const std::string kept = u.problems[0].from;
    CHECK_EQ(readFile(kept), "1"); // still recoverable
    CHECK_EQ(why(t.run(request(OpKind::Recycle, {kept}))), Why::NoTrash);
}

TEST(ops, other_volumes_have_their_own_trash_and_are_roots)
{
    Rig t;
    const Mount m(t.dir.dir("vol"), "size=4m,mode=1777");
    if (!m.ok)
        return;
    t.dir.dir("vol/d");
    writeFile(t.dir / "vol/d/f", "x");
    CHECK(t.run(request(OpKind::Recycle, {t.dir / "vol/d"})).status);
    const std::string trash = t.dir / ("vol/.Trash-" + std::to_string(geteuid()));
    CHECK_EQ(readFile(trash + "/files/d/f"), "x");
    CHECK(readFile(trash + "/info/d.trashinfo").find("\nPath=d\n") != std::string::npos);
    CHECK(t.undo().status);
    CHECK_EQ(readFile(t.dir / "vol/d/f"), "x");
    for (const OpKind kind : {OpKind::DeleteForever, OpKind::Recycle})
        CHECK_EQ(why(t.run(request(kind, {m.path}))), Why::IsRoot);
    CHECK_EQ(readFile(t.dir / "vol/d/f"), "x");
    // Deleting a folder must not reach through a mount point inside it.
    const Mount inner(t.dir.dir("outer/inner"), "size=1m");
    REQUIRE(inner.ok);
    writeFile(t.dir / "outer/inner/precious", "p");
    CHECK(!t.run(request(OpKind::DeleteForever, {t.dir / "outer"})).status);
    CHECK_EQ(readFile(t.dir / "outer/inner/precious"), "p");
}

TEST(ops, no_trash_is_reported_and_nothing_is_deleted)
{
    Rig t;
    const Mount m(t.dir.dir("vol"), "size=1m,mode=755");
    if (!m.ok)
        return;
    const std::string d = t.dir.dir("vol/mine");
    writeFile(d + "/f", "x");
    chmod(t.dir.path().c_str(), 0755);
    REQUIRE(chown(d.c_str(), 65534, 65534) == 0 && chown((d + "/f").c_str(), 65534, 65534) == 0);
    CHECK(asUser([&] {
        setenv("XDG_DATA_HOME", "/nonexistent", 1);
        Ui ui;
        FileOps ops(ui.poster());
        bool done = false;
        OpResult r;
        ops.start(request(OpKind::Recycle, {d + "/f"}), nullptr, [&](OpResult x) { r = std::move(x); done = true; });
        ui.wait(done);
        USER_CHECK(why(r) == Why::NoTrash);
        USER_CHECK(exists(d + "/f"));
    }));
}

TEST(ops, metadata_links_and_special_files)
{
    Rig t;
    const std::string d = t.dir.dir("src/ro");
    writeFile(d + "/f", "read only");
    REQUIRE(symlink("f", (d + "/good").c_str()) == 0);
    REQUIRE(symlink("/nowhere", (d + "/dangling").c_str()) == 0);
    REQUIRE(mkfifo((d + "/pipe").c_str(), 0600) == 0);
    const timespec times[2] = {{1000, 0}, {1234567890, 123456789}};
    REQUIRE(utimensat(AT_FDCWD, (d + "/f").c_str(), times, 0) == 0);
    chmod((d + "/f").c_str(), 0440);
    chmod(d.c_str(), 0550);
    REQUIRE(utimensat(AT_FDCWD, d.c_str(), times, 0) == 0);
    writeFile(t.dir / "src/sparse", "head");
    REQUIRE(truncate((t.dir / "src/sparse").c_str(), 64 << 20) == 0);
    const Mount m(t.dir.dir("vol"), "size=8m,mode=1777"); // less than the sparse file claims
    const std::string dst = m.ok ? m.path : t.dir.dir("dst");
    const auto before = tree(t.dir / "src");
    CHECK(t.run(request(OpKind::Copy, {t.dir / "src"}, dst)).status);
    CHECK(tree(dst + "/src") == before);
    struct stat st;
    REQUIRE(lstat((dst + "/src/ro/f").c_str(), &st) == 0);
    CHECK_EQ(st.st_mode & 07777, 0440u);
    CHECK_EQ(st.st_mtim.tv_sec, 1234567890);
    CHECK_EQ(st.st_mtim.tv_nsec, 123456789);
    REQUIRE(lstat((dst + "/src/ro").c_str(), &st) == 0);
    CHECK_EQ(st.st_mode & 07777, 0550u);
    CHECK_EQ(st.st_mtim.tv_sec, 1234567890);
    REQUIRE(lstat((dst + "/src/sparse").c_str(), &st) == 0);
    CHECK(st.st_blocks * 512 < 1 << 20);
    CHECK(!leftovers(dst));
}

TEST(ops, links_cannot_hide_a_copy_into_itself)
{
    Rig t;
    t.dir.dir("d/inner");
    REQUIRE(symlink((t.dir / "d/inner").c_str(), (t.dir / "alias").c_str()) == 0);
    REQUIRE(symlink(t.dir.path().c_str(), (t.dir / "up").c_str()) == 0);
    for (const OpKind kind : {OpKind::Copy, OpKind::Move}) {
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d"}, t.dir / "alias"))), Why::IntoItself);
        CHECK_EQ(why(t.run(request(kind, {t.dir / "d"}, t.dir / "up", {{t.dir / "d", Policy::Replace}}))), Why::SameFile);
    }
    // A link must not replace the file it points to.
    writeFile(t.dir / "d/real", "data");
    t.dir.dir("links");
    REQUIRE(symlink("../d/real", (t.dir / "links/real").c_str()) == 0);
    CHECK_EQ(why(t.run(request(OpKind::Copy, {t.dir / "links/real"}, t.dir / "d", {{t.dir / "links/real", Policy::Replace}}))), Why::SameFile);
    CHECK_EQ(readFile(t.dir / "d/real"), "data");
    // Two names of one file.
    REQUIRE(link((t.dir / "d/real").c_str(), (t.dir / "real").c_str()) == 0);
    CHECK(t.run(request(OpKind::Move, {t.dir / "real"}, t.dir / "d", {{t.dir / "real", Policy::Replace}})).status);
    CHECK(!exists(t.dir / "real"));
    CHECK_EQ(readFile(t.dir / "d/real"), "data");
    // Deleting a link leaves its target alone.
    CHECK(t.run(request(OpKind::DeleteForever, {t.dir / "alias"})).status);
    CHECK(exists(t.dir / "d/inner"));
}

TEST(ops, move_across_volumes)
{
    Rig t;
    const Mount m(t.dir.dir("vol"), "size=8m,mode=1777");
    if (!m.ok)
        return;
    t.dir.dir("src/sub");
    for (int i = 0; i < 100; ++i)
        writeFile(t.dir / ("src/sub/" + std::to_string(i)), std::to_string(i));
    const auto before = tree(t.dir / "src");
    CHECK(t.run(request(OpKind::Move, {t.dir / "src"}, m.path)).status);
    CHECK(!exists(t.dir / "src"));
    CHECK(tree(m.path + "/src") == before);
    CHECK(t.undo().status);
    CHECK(tree(t.dir / "src") == before);
    CHECK(!exists(m.path + "/src"));
    CHECK(t.redo().status);
    CHECK(tree(m.path + "/src") == before);
}

TEST(ops, full_disk_keeps_every_source)
{
    for (const OpKind kind : {OpKind::Copy, OpKind::Move}) {
        Rig t;
        const Mount m(t.dir.dir("vol"), "size=1m,mode=1777");
        if (!m.ok)
            return;
        t.dir.dir("src");
        for (int i = 0; i < 100; ++i)
            writeFile(t.dir / ("src/" + std::to_string(i)), std::string(40000, char('a' + i % 26)));
        writeFile(m.path + "/big", "the old version");
        writeFile(t.dir / "big", std::string(3 << 20, 'n'));
        const auto before = tree(t.dir / "src");
        OpResult r = t.run(request(kind, {t.dir / "big"}, m.path, {{t.dir / "big", Policy::Replace}}));
        CHECK_EQ(why(r), Why::NoSpace);
        CHECK_EQ(readFile(m.path + "/big"), "the old version");
        CHECK(exists(t.dir / "big"));
        r = t.run(request(kind, {t.dir / "src"}, m.path));
        CHECK(r.aborted);
        REQUIRE(!r.problems.empty());
        CHECK_EQ(r.problems[0].why, Why::NoSpace);
        CHECK_EQ(r.problemCount + r.done, 101u);
        CHECK(tree(t.dir / "src") == before);
        for (const auto &[name, what] : tree(m.path + "/src"))
            CHECK_EQ(what, before.at(name)); // whatever has its name is whole
        CHECK(!leftovers(m.path));
    }
}

TEST(ops, file_size_limit_is_an_error_not_a_crash)
{
    Rig t;
    writeFile(t.dir / "big", std::string(2 << 20, 'x'));
    const std::string dst = t.dir.dir("dst");
    rlimit old{};
    getrlimit(RLIMIT_FSIZE, &old);
    const rlimit low{1 << 20, old.rlim_max};
    setrlimit(RLIMIT_FSIZE, &low);
    const OpResult r = t.run(request(OpKind::Copy, {t.dir / "big"}, dst));
    setrlimit(RLIMIT_FSIZE, &old);
    CHECK_EQ(why(r), Why::TooLarge);
    CHECK(tree(dst).empty());
}

TEST(ops, cancel_midway)
{
    for (const OpKind kind : {OpKind::Copy, OpKind::Move}) {
        Rig t;
        const Mount m(t.dir.dir("vol"), "size=400m,mode=1777");
        if (!m.ok)
            return;
        t.dir.dir("src");
        for (int i = 0; i < 5; ++i)
            writeFile(t.dir / ("src/" + std::to_string(i)), std::string(48 << 20, char('a' + i)));
        bool done = false;
        OpResult r;
        CancelToken token;
        token = t.ops.start(request(kind, {t.dir / "src"}, m.path),
                            [&](OpProgress p) {
                                if (p.bytesDone > 0)
                                    token.cancel();
                            },
                            [&](OpResult x) { r = std::move(x); done = true; });
        t.ui.wait(done);
        if (!r.aborted) {
            test::skip("finished before the cancel");
            continue;
        }
        CHECK_EQ(r.problemCount, 0u);
        CHECK_EQ(why(r), Why::Cancelled);
        CHECK_EQ(r.originalsKept, kind == OpKind::Move);
        for (int i = 0; i < 5; ++i) {
            CHECK_EQ(std::filesystem::file_size(t.dir / ("src/" + std::to_string(i))), uintmax_t(48 << 20));
            const std::string copy = m.path + "/src/" + std::to_string(i);
            if (exists(copy))
                CHECK_EQ(std::filesystem::file_size(copy), uintmax_t(48 << 20));
        }
        CHECK(!leftovers(m.path));
        if (t.ops.canUndo())
            CHECK(t.undo().status);
        CHECK(!exists(m.path + "/src"));
    }
}

TEST(ops, permission_errors_keep_the_source)
{
    Rig t;
    const Mount m(t.dir.dir("vol"), "size=4m,mode=1777");
    if (!m.ok)
        return;
    chmod(t.dir.path().c_str(), 0755);
    const std::string home = t.dir.dir("home");
    REQUIRE(chown(home.c_str(), 65534, 65534) == 0);
    CHECK(asUser([&] {
        setenv("XDG_DATA_HOME", (home + "/xdg").c_str(), 1);
        std::filesystem::create_directories(home + "/src/locked");
        std::filesystem::create_directories(home + "/readonly");
        std::ofstream(home + "/src/open") << "open";
        std::ofstream(home + "/src/secret") << "secret";
        std::ofstream(home + "/src/locked/in") << "in";
        chmod((home + "/src/secret").c_str(), 0);
        chmod((home + "/src/locked").c_str(), 0500);
        chmod((home + "/readonly").c_str(), 0500);
        Ui ui;
        FileOps ops(ui.poster());
        const auto run = [&](OpRequest r) {
            bool done = false;
            OpResult out;
            ops.start(std::move(r), nullptr, [&](OpResult x) { out = std::move(x); done = true; });
            ui.wait(done);
            return out;
        };
        OpResult r = run(request(OpKind::Copy, {home + "/src"}, home + "/readonly"));
        USER_CHECK(r.problems.at(0).why == Why::AccessDenied);
        r = run(request(OpKind::Move, {home + "/src"}, m.path));
        // `secret` cannot be read and `locked/in` cannot be removed: both must still be there.
        USER_CHECK(r.problemCount == 2);
        USER_CHECK(r.problems[0].why == Why::AccessDenied);
        USER_CHECK(exists(home + "/src/secret"));
        USER_CHECK(readFile(home + "/src/locked/in") == "in");
        USER_CHECK(!exists(home + "/src/open"));
        USER_CHECK(readFile(m.path + "/src/open") == "open");
        r = run(request(OpKind::DeleteForever, {home + "/src/locked"}));
        USER_CHECK(r.problems.at(0).why == Why::AccessDenied);
        USER_CHECK(exists(home + "/src/locked/in"));
        chmod((home + "/src/locked").c_str(), 0700);
    }));
}

TEST(ops, long_and_odd_names)
{
    Rig t;
    std::string longUtf;
    while (longUtf.size() + 3 <= 251)
        longUtf += "\xE6\x97\xA5";
    t.dir.dir("src");
    for (const std::string &n : {std::string(255, 'n'), std::string("\xC3\xA9\xE6\x97\xA5"), longUtf + ".txt",
                                 std::string("line\nbreak"), std::string(" space "), std::string("-rf"),
                                 std::string("*?\"<>|:\\"), std::string("bad\xFFutf")})
        writeFile(t.dir / "src" + "/" + n, n);
    const auto before = tree(t.dir / "src");
    CHECK_EQ(before.size(), 8u);
    const std::string dst = t.dir.dir("dst");
    CHECK(t.run(request(OpKind::Copy, {t.dir / "src"}, dst)).status);
    CHECK(tree(dst + "/src") == before);
    std::vector<std::string> sources;
    std::vector<Choice> both;
    for (const auto &[name, what] : before) {
        sources.push_back(t.dir / "src" + "/" + name);
        both.push_back({sources.back(), Policy::KeepBoth});
    }
    CHECK(t.run(request(OpKind::Copy, sources, dst + "/src", both)).status);
    CHECK_EQ(tree(dst + "/src").size(), before.size() * 2);
    CHECK(t.run(request(OpKind::Recycle, sources)).status);
    CHECK(t.undo().status);
    CHECK(tree(t.dir / "src") == before);
}

TEST(ops, paths_beyond_path_max)
{
    Rig t;
    const std::string deep = t.dir.dir("deep"), dst = t.dir.dir("dst");
    int fd = open(deep.c_str(), O_RDONLY | O_DIRECTORY);
    const std::string part(200, 'd');
    for (int i = 0; i < 30; ++i) {
        mkdirat(fd, part.c_str(), 0755);
        const int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY);
        REQUIRE(next >= 0);
        close(fd);
        fd = next;
    }
    close(fd);
    const OpResult r = t.run(request(OpKind::Copy, {deep}, dst));
    CHECK(r.status);
    CHECK_EQ(r.done, 31u);
    CHECK_EQ(t.run(request(OpKind::DeleteForever, {deep, dst + "/deep"})).done, 62u);
    CHECK(!exists(deep));
}

TEST(ops, what_appears_in_a_source_during_a_move_is_kept)
{
    Rig t;
    const Mount m(t.dir.dir("vol"), "size=400m,mode=1777");
    if (!m.ok)
        return;
    t.dir.dir("src");
    for (int i = 0; i < 4; ++i)
        writeFile(t.dir / ("src/" + std::to_string(i)), std::string(80 << 20, 'a'));
    bool done = false, touched = false;
    OpResult r;
    t.ops.start(request(OpKind::Move, {t.dir / "src"}, m.path),
                [&](OpProgress p) {
                    if (p.bytesDone > 0 && !touched) {
                        touched = true;
                        writeFile(t.dir / "src/late", "written during the move");
                    }
                },
                [&](OpResult x) { r = std::move(x); done = true; });
    t.ui.wait(done);
    if (!touched)
        return test::skip("too fast to interfere");
    CHECK_EQ(readFile(t.dir / "src/late"), "written during the move");
    CHECK_EQ(why(r), Why::Changed);
}

namespace {

// Acts while an operation runs, at an exact moment: when it reports the file number `when`
// of "first" and "second". Reports arrive on the working thread, and one that takes this
// long is followed by every later one.
struct Swap {
    using Act = std::function<void(const std::string &reported)>;
    Swap(int when, Act act) : when_(when), act_(std::move(act)) {}
    std::function<void(OpProgress)> hook()
    {
        return [this](OpProgress p) {
            if ((p.current == "first" || p.current == "second") && ++seen_ == when_) {
                done = true;
                act_(p.current);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(55));
        };
    }
    bool done = false;

private:
    int when_, seen_ = 0;
    Act act_;
};

// src/a/first and src/b/second, and an outside folder that no operation may touch.
struct SwapRig {
    test::TempDir dir;
    std::string src = dir.dir("src"), outside = dir.dir("outside"), dst = dir.dir("dst");
    SwapRig()
    {
        dir.dir("src/a/sub");
        dir.dir("src/b/sub");
        writeFile(src + "/a/first", "1");
        writeFile(src + "/b/second", "2");
        writeFile(outside + "/first", "canary");
        writeFile(outside + "/second", "canary");
    }
    bool canariesLive() const
    {
        return readFile(outside + "/first") == "canary" && readFile(outside + "/second") == "canary";
    }
    // The folder that the operation has not come to yet; the system decides on the order.
    static std::string otherThan(const std::string &reported) { return reported == "first" ? "/b" : "/a"; }
    void link(const std::string &at, const std::string &to) const
    {
        std::filesystem::rename(at, dir / "aside");
        std::filesystem::create_directory_symlink(to, at);
    }
    OpResult copy(Swap &swap, bool move) const
    {
        ops::Work w(CancelToken{}, swap.hook());
        w.result.items.push_back({src, dst + "/src", {}, Why::None});
        std::vector<ops::Action> actions{{src, dst + "/src", ops::lookup(src), false, 0}};
        ops::copyTrees(w, actions, move);
        return std::move(w.result);
    }
};

} // namespace

TEST(ops, delete_never_follows_a_folder_that_became_a_link)
{
    const SwapRig t;
    std::string other;
    Swap swap(1, [&](const std::string &now) { t.link(t.src + (other = t.otherThan(now)), t.outside); });
    ops::Work w(CancelToken{}, swap.hook());
    w.result.items.push_back({t.src, {}, {}, Why::None});
    ops::removeTrees(w, {t.src});
    CHECK(swap.done);
    CHECK(t.canariesLive());
    CHECK(exists(t.dir / "aside/first") || exists(t.dir / "aside/second"));
    CHECK_EQ(w.result.items[0].why, Why::Changed);
    CHECK(exists(t.src + other));
}

TEST(ops, delete_never_follows_a_swapped_parent)
{
    const SwapRig t;
    t.dir.dir("outside/a");
    writeFile(t.outside + "/a/first", "canary");
    Swap swap(1, [&](const std::string &) { t.link(t.src, t.outside); });
    ops::Work w(CancelToken{}, swap.hook());
    const std::vector<std::string> paths{t.src + "/b", t.src + "/a"};
    w.result.items = {{paths[0], {}, {}, Why::None}, {paths[1], {}, {}, Why::None}};
    ops::removeTrees(w, paths);
    CHECK(swap.done);
    CHECK_EQ(readFile(t.outside + "/a/first"), "canary");
    CHECK(t.canariesLive());
}

TEST(ops, copy_never_reads_through_a_folder_that_became_a_link)
{
    const SwapRig t;
    Swap swap(1, [&](const std::string &now) { t.link(t.src + t.otherThan(now), t.outside); });
    const OpResult r = t.copy(swap, false);
    CHECK(swap.done);
    CHECK(exists(t.dst + "/src/a/first") != exists(t.dst + "/src/b/second"));
    CHECK_EQ(r.items[0].why, Why::Changed);
}

TEST(ops, copy_never_writes_through_a_folder_that_became_a_link)
{
    const SwapRig t;
    std::filesystem::permissions(t.outside, std::filesystem::perms(0751));
    std::filesystem::remove(t.outside + "/first");
    std::filesystem::remove(t.outside + "/second");
    Swap swap(1, [&](const std::string &now) { t.link(t.dst + "/src" + t.otherThan(now), t.outside); });
    const OpResult r = t.copy(swap, false);
    CHECK(swap.done);
    CHECK(tree(t.outside).empty());
    CHECK_EQ(unsigned(std::filesystem::status(t.outside).permissions()), 0751u);
    CHECK_EQ(r.items[0].why, Why::Changed);
}

TEST(ops, move_never_removes_through_a_folder_that_became_a_link)
{
    const SwapRig t;
    // The originals themselves are moved away, so that only the way to them has changed.
    Swap swap(2, [&](const std::string &now) { t.link(t.src + t.otherThan(now), t.dir / "aside"); });
    const OpResult r = t.copy(swap, true);
    CHECK(swap.done);
    CHECK(exists(t.dir / "aside/first") || exists(t.dir / "aside/second"));
    CHECK(exists(t.dir / "aside/sub"));
    CHECK(exists(t.dst + "/src/a/first") && exists(t.dst + "/src/b/second"));
    CHECK_EQ(r.items[0].why, Why::Changed);
}

TEST(ops, move_removes_only_the_folder_that_it_merged)
{
    const SwapRig t;
    std::filesystem::remove(t.src + "/a/first");
    t.dir.dir("dst/src/a/sub");
    t.dir.dir("outside/a/sub");
    ops::Work w(CancelToken{}, nullptr);
    OpRequest r = request(OpKind::Move, {t.src}, t.dst);
    ops::Plan plan = ops::planTransfer(r, w, nullptr);
    t.link(t.src, t.outside);
    ops::transfer(w, std::move(plan), true, nullptr);
    CHECK(exists(t.outside + "/a/sub"));
}

#endif // !_WIN32

#ifdef _WIN32

// IFileOperation itself, which wine only has as a stub: see test::realWindows().
namespace {

bool onRealWindows()
{
    if (!test::realWindows())
        test::skip("QTX_REAL_WINDOWS is not set");
    return test::realWindows();
}

// The item of ours in the Recycle Bin, and the record beside it that says where it was.
void purge(const std::string &binned)
{
    const std::string key = foldCase(binned), name = ops::baseName(binned);
    if (key.find("\\$recycle.bin\\") == std::string::npos || !name.starts_with("$R"))
        return test::fail(__FILE__, __LINE__, "not a path in the bin: " + binned);
    test::removeTree(binned);
    removeFile(joinPath(parentPath(binned), "$I" + name.substr(2)));
}

} // namespace

TEST(ops, real_recycle)
{
    if (!onRealWindows())
        return;
    Rig t;
    writeFile(t.dir / "\u5199\u771f \u00dc.txt", "picture");
    writeFile(joinPath(t.dir.dir("folder/sub"), "a"), "inside");
    writeFile(t.dir / "readonly", "ro");
    SetFileAttributesW(widePath(t.dir / "readonly").c_str(), FILE_ATTRIBUTE_READONLY);
    writeFile(t.dir / "stay", "s");
    const OpResult r = t.run(request(OpKind::Recycle, {t.dir / "\u5199\u771f \u00dc.txt", t.dir / "folder", t.dir / "readonly", t.dir / "gone"}));
    REQUIRE(r.items.size() == 4);
    CHECK_EQ(r.problemCount, 1u);
    CHECK_EQ(r.items[3].why, Why::NotFound);
    CHECK_EQ(tree(t.dir.path()).size(), 1u); // "stay"
    for (size_t i = 0; i < 3; ++i) {
        CHECK_EQ(r.items[i].why, Why::None);
        std::printf("  in the bin: %s\n", r.items[i].to.c_str());
    }
    // It is in the bin, not gone.
    CHECK_EQ(readFile(r.items[0].to), "picture");
    CHECK_EQ(readFile(joinPath(r.items[1].to, "sub\\a")), "inside");
    CHECK_EQ(readFile(r.items[2].to), "ro");
    // And back again, with its mark, and the bin forgets it.
    REQUIRE(t.ops.canUndo());
    CHECK(t.undo().status);
    CHECK_EQ(readFile(t.dir / "\u5199\u771f \u00dc.txt"), "picture");
    CHECK_EQ(readFile(t.dir / "folder/sub/a"), "inside");
    CHECK_EQ(readFile(t.dir / "readonly"), "ro");
    CHECK(GetFileAttributesW(widePath(t.dir / "readonly").c_str()) & FILE_ATTRIBUTE_READONLY);
    for (size_t i = 0; i < 3; ++i) {
        CHECK(!exists(r.items[i].to));
        CHECK(!exists(joinPath(parentPath(r.items[i].to), "$I" + ops::baseName(r.items[i].to).substr(2))));
    }
    const OpResult again = t.redo();
    CHECK(again.status);
    CHECK_EQ(tree(t.dir.path()).size(), 1u);
    writeFile(t.dir / "folder", "taken"); // the old place of one of them
    const OpResult back = t.undo();
    CHECK_EQ(back.problemCount, 1u);
    CHECK_EQ(readFile(t.dir / "folder"), "taken");
    CHECK_EQ(readFile(t.dir / "\u5199\u771f \u00dc.txt"), "picture");
    SetFileAttributesW(widePath(t.dir / "readonly").c_str(), FILE_ATTRIBUTE_NORMAL);
    for (const OpItem &item : again.items) {
        if (item.from.ends_with("folder"))
            purge(item.to);
    }
}

// The one that is refused says so, and the others are in the bin. Which paths the bin takes
// is up to the system; whatever it does, nothing may be gone.
TEST(ops, real_recycle_with_one_that_the_bin_refuses)
{
    if (!onRealWindows())
        return;
    Rig t;
    std::string deep = "deep";
    for (int i = 0; i < 6; ++i)
        deep += "/" + std::string(50, char('a' + i));
    const std::string distant = joinPath(t.dir.dir(deep), "far.txt");
    writeFile(distant, "far");
    writeFile(t.dir / "one", "1");
    writeFile(t.dir / "two", "2");
    const OpResult r = t.run(request(OpKind::Recycle, {t.dir / "one", distant, t.dir / "two"}));
    REQUIRE(r.items.size() == 3);
    std::printf("  a path of %zu characters: why %d\n", distant.size(), int(r.items[1].why));
    CHECK_EQ(r.items[0].why, Why::None);
    CHECK_EQ(r.items[2].why, Why::None);
    CHECK_EQ(readFile(r.items[0].to), "1");
    CHECK_EQ(readFile(r.items[2].to), "2");
    CHECK_EQ(readFile(r.items[1].why == Why::None ? r.items[1].to : distant), "far");
}

TEST(ops, real_progress_and_folder_case)
{
    if (!onRealWindows())
        return;
    Rig t;
    writeFile(joinPath(t.dir.dir("\u00e4rger/sub"), "a.txt"), "hello");
    const OpResult r = t.run(request(OpKind::Copy, {t.dir / "\u00e4rger"}, t.dir.dir("dst")));
    CHECK_EQ(r.done, 3u); // everything inside is reported
    // Only the case of a folder's name changes, beyond ASCII.
    CHECK(t.run(renameTo(t.dir / "\u00e4rger", "\u00c4RGER")).status);
    CHECK_EQ(tree(t.dir.path()).count("\u00c4RGER"), 1u);
    CHECK_EQ(readFile(t.dir / "\u00c4RGER/sub/a.txt"), "hello");
    CHECK(t.undo().status);
    CHECK_EQ(tree(t.dir.path()).count("\u00e4rger"), 1u);
}

TEST(ops, real_cancel_midway)
{
    if (!onRealWindows())
        return;
    for (const OpKind kind : {OpKind::Copy, OpKind::DeleteForever}) {
        Rig t;
        t.dir.dir("src");
        const int kFiles = kind == OpKind::Copy ? 8000 : 1500; // copying is much quicker
        for (int i = 0; i < kFiles; ++i)
            writeFile(t.dir / ("src/" + std::to_string(i)), std::string(40000, char('a' + i % 26)));
        const auto before = tree(t.dir / "src");
        const std::string dst = t.dir.dir("dst");
        bool done = false;
        OpResult r;
        CancelToken token;
        token = t.ops.start(request(kind, {t.dir / "src"}, kind == OpKind::Copy ? dst : std::string()),
                            [&](OpProgress p) {
                                if (p.done > 20)
                                    token.cancel();
                            },
                            [&](OpResult x) { r = std::move(x); done = true; });
        t.ui.wait(done);
        const auto copied = tree(dst + "/src"), left = tree(t.dir / "src");
        std::printf("  cancelled with %zu of %d files copied, %zu left in the source\n", copied.size(), kFiles, left.size());
        CHECK(r.aborted);
        CHECK_EQ(why(r), Why::Cancelled);
        CHECK_EQ(r.problemCount, 0u);
        if (kind == OpKind::Copy) {
            CHECK(copied.size() < size_t(kFiles));
            CHECK(left == before);
            for (const auto &[name, content] : copied)
                CHECK_EQ(content, before.at(name)); // no half files under a final name
            if (t.ops.canUndo())
                CHECK(t.undo().status);
            CHECK(!exists(dst + "/src"));
        } else {
            CHECK(!left.empty());
        }
    }
}

TEST(ops, real_locked_files_and_links)
{
    if (!onRealWindows())
        return;
    Rig t;
    const std::string dst = t.dir.dir("dst");
    // Another program has it open and shares nothing.
    writeFile(t.dir / "open", "mine");
    const HANDLE h = CreateFileW(widePath(t.dir / "open").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    for (const OpKind kind : {OpKind::Copy, OpKind::Move, OpKind::DeleteForever, OpKind::Recycle})
        CHECK_EQ(why(t.run(request(kind, {t.dir / "open"}, kind <= OpKind::Move ? dst : std::string()))), Why::InUse);
    CHECK_EQ(why(t.run(renameTo(t.dir / "open", "other"))), Why::InUse);
    CloseHandle(h);
    CHECK_EQ(readFile(t.dir / "open"), "mine");
    CHECK(tree(dst).empty());

    // Deleting a folder that holds a link must never reach through it.
    writeFile(joinPath(t.dir.dir("target"), "precious"), "p");
    t.dir.dir("holder");
    CHECK(CreateSymbolicLinkW(widePath(t.dir / "holder/link").c_str(), widePath(t.dir / "target").c_str(),
                              SYMBOLIC_LINK_FLAG_DIRECTORY));
    CHECK(t.run(request(OpKind::DeleteForever, {t.dir / "holder"})).status);
    CHECK(!exists(t.dir / "holder"));
    CHECK_EQ(readFile(t.dir / "target/precious"), "p");

    // Read-only is a mark on the file, not a lock: replacing was the user's choice.
    writeFile(t.dir / "f", "new");
    writeFile(dst + "/f", "old");
    SetFileAttributesW(widePath(dst + "/f").c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(t.run(request(OpKind::Copy, {t.dir / "f"}, dst, {{t.dir / "f", Policy::Replace}})).status);
    CHECK_EQ(readFile(dst + "/f"), "new");
}

// Files are copied without the shell, which only gets what needs it.
TEST(ops, windows_copies_keep_what_a_file_has)
{
    Rig t;
    const std::string dst = t.dir.dir("dst");
    t.dir.dir("src/empty");
    for (int i = 0; i < 100; ++i)
        writeFile(joinPath(t.dir.dir("src/sub" + std::to_string(i % 7)), "f" + std::to_string(i)), std::string(size_t(i) * 97, 'x'));
    writeFile(t.dir / "src/large", std::string(9'000'000, 'L'));
    writeFile(t.dir / "src/ro", "ro");
    SetFileAttributesW(widePath(t.dir / "src/ro").c_str(), FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN);
    const bool real = test::realWindows();
    if (real) {
        writeFile(t.dir / "src/large:Zone.Identifier", "[ZoneTransfer]");
        CHECK(CreateSymbolicLinkW(widePath(t.dir / "src/link").c_str(), widePath(t.dir / "src/sub1").c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY));
    }
    SetFileAttributesW(widePath(t.dir / "src/sub2").c_str(), FILE_ATTRIBUTE_HIDDEN);
    auto wanted = tree(t.dir / "src");
    const OpResult r = t.run(request(OpKind::Copy, {t.dir / "src"}, dst));
    CHECK(r.status);
    CHECK_EQ(r.problemCount, 0u);
    auto copied = tree(dst + "/src");
    for (auto *names : {&wanted, &copied}) // the shell copies what a link leads to
        std::erase_if(*names, [](const auto &i) { return i.first.starts_with("link"); });
    CHECK(copied == wanted);
    CHECK_EQ(ops::lookup(dst + "/src/large").mtimeMs / 2000, ops::lookup(t.dir / "src/large").mtimeMs / 2000);
    if (real) { // wine drops these
        CHECK_EQ(GetFileAttributesW(widePath(dst + "/src/ro").c_str()) & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN),
                 DWORD(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN));
        CHECK_EQ(readFile(dst + "/src/large:Zone.Identifier"), "[ZoneTransfer]");
        CHECK(GetFileAttributesW(widePath(dst + "/src/sub2").c_str()) & FILE_ATTRIBUTE_HIDDEN);
        const DWORD link = GetFileAttributesW(widePath(dst + "/src/link").c_str());
        std::printf("  a link became: %lx\n", link);
        CHECK(link != INVALID_FILE_ATTRIBUTES);
    }
    SetFileAttributesW(widePath(t.dir / "src/ro").c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesW(widePath(dst + "/src/ro").c_str(), FILE_ATTRIBUTE_NORMAL);
}

TEST(ops, real_speed)
{
    if (!onRealWindows())
        return;
    Rig t;
    std::vector<std::string> sources;
    t.dir.dir("src");
    for (int i = 0; i < 1000; ++i) {
        sources.push_back(t.dir / ("src/" + std::to_string(i)));
        writeFile(sources.back(), std::string(16000, 'x'));
    }
    const auto timed = [](const char *what, auto &&act) {
        const auto start = std::chrono::steady_clock::now();
        CHECK(act().status);
        std::printf("  %s: %.0f ms\n", what, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    };
    timed("copy 1000 files", [&] { return t.run(request(OpKind::Copy, sources, t.dir.dir("dst"))); });
    timed("recycle the copies", [&] { return t.undo(); });
    timed("copy them again", [&] { return t.redo(); });
    timed("copy their folder", [&] { return t.run(request(OpKind::Copy, {t.dir / "src"}, t.dir.dir("dst2"))); });
    sources.resize(500);
    timed("recycle 500 files", [&] { return t.run(request(OpKind::Recycle, sources)); });
    timed("restore them", [&] { return t.undo(); });
}

// Longer than MAX_PATH. Either it works or it is refused with a reason; nothing gets lost.
TEST(ops, real_long_paths)
{
    if (!onRealWindows())
        return;
    Rig t;
    std::string deep = "deep";
    for (int i = 0; i < 6; ++i)
        deep += "/" + std::string(50, char('a' + i));
    const std::string file = joinPath(t.dir.dir(deep), "f.txt");
    writeFile(file, "far down");
    const std::string dst = t.dir.dir("dst");
    OpResult r = t.run(request(OpKind::Copy, {file}, dst));
    std::printf("  copy out of %zu characters: why %d os %u\n", file.size(), int(why(r)), r.status.os);
    CHECK_EQ(why(r), Why::None);
    CHECK_EQ(readFile(dst + "/f.txt"), "far down");
    r = t.run(request(OpKind::Copy, {t.dir / "deep"}, dst));
    std::printf("  copy of the whole tree: why %d, %llu problems\n", int(why(r)), (unsigned long long)r.problemCount);
    for (const OpItem &p : r.problems)
        std::printf("    why %d os %x: %s -> %s\n", int(p.why), p.status.os, p.from.c_str(), p.to.c_str());
    CHECK(tree(dst + "/deep") == tree(t.dir / "deep"));
    r = t.run(renameTo(file, "g.txt"));
    std::printf("  rename: why %d\n", int(why(r)));
    CHECK_EQ(readFile(joinPath(parentPath(file), "g.txt")), "far down");
    r = t.run(request(OpKind::DeleteForever, {t.dir / "deep"}));
    std::printf("  delete: why %d\n", int(why(r)));
    CHECK(!exists(t.dir / "deep"));
}

#endif // _WIN32
