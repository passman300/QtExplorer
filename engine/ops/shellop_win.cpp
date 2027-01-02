#include "ops/shellop_win.h"

#include "core/os.h"
#include "core/utf.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

#include <windows.h>

#include <shellapi.h>
#include <sherrors.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace qtx::ops {

namespace {

template <typename T>
class Com {
public:
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { reset(); }
    void reset()
    {
        if (T *p = std::exchange(p_, nullptr))
            p->Release();
    }
    T *get() const { return p_; }
    T *operator->() const { return p_; }
    T **out()
    {
        reset();
        return &p_;
    }
    void **raw() { return reinterpret_cast<void **>(out()); }
    explicit operator bool() const { return p_; }

private:
    T *p_ = nullptr;
};

struct Apartment {
    Apartment() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~Apartment()
    {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
    HRESULT hr;
};

std::wstring wide(const std::string &s)
{
    const std::u16string u = toUtf16(s);
    return {reinterpret_cast<const wchar_t *>(u.data()), u.size()};
}

HRESULT shellItem(const std::string &path, Com<IShellItem> &item)
{
    return SHCreateItemFromParsingName(wide(path).c_str(), nullptr, IID_IShellItem, item.raw());
}

std::string pathOf(IShellItem *item)
{
    PWSTR text = nullptr;
    if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &text)) || !text)
        return {};
    const std::string path = toWtf8(reinterpret_cast<const char16_t *>(text));
    CoTaskMemFree(text);
    return normalizePath(path);
}

// A success code can still mean that the item was left alone.
bool reallyDone(HRESULT hr) { return SUCCEEDED(hr) && hr != COPYENGINE_S_USER_IGNORED; }

Why whyOfResult(HRESULT hr)
{
    switch (hr) {
    case COPYENGINE_S_USER_IGNORED: return Why::Exists;
    case E_ABORT: case COPYENGINE_E_USER_CANCELLED: case COPYENGINE_E_CANCELLED: return Why::Cancelled;
    case COPYENGINE_E_REQUIRES_ELEVATION:
    case COPYENGINE_E_ACCESS_DENIED_SRC: case COPYENGINE_E_ACCESS_DENIED_DEST: return Why::AccessDenied;
    case COPYENGINE_E_SAME_FILE: return Why::SameFile;
    case COPYENGINE_E_DEST_SUBTREE: case COPYENGINE_E_DEST_SAME_TREE: return Why::IntoItself;
    case COPYENGINE_E_FLD_IS_FILE_DEST: case COPYENGINE_E_FILE_IS_FLD_DEST: return Why::TypeMismatch;
    case COPYENGINE_E_FILE_TOO_LARGE: return Why::TooLarge;
    case COPYENGINE_E_REMOVABLE_FULL: case COPYENGINE_E_DISK_FULL: case COPYENGINE_E_DISK_FULL_CLEAN: return Why::NoSpace;
    case COPYENGINE_E_INVALID_FILES_SRC: case COPYENGINE_E_INVALID_FILES_DEST: return Why::InvalidName;
    case COPYENGINE_E_PATH_TOO_DEEP_SRC: case COPYENGINE_E_PATH_TOO_DEEP_DEST:
    case COPYENGINE_E_NEWFILE_NAME_TOO_LONG: case COPYENGINE_E_NEWFOLDER_NAME_TOO_LONG: return Why::NameTooLong;
    case COPYENGINE_E_ROOT_DIR_SRC: case COPYENGINE_E_ROOT_DIR_DEST: return Why::IsRoot;
    case COPYENGINE_E_PATH_NOT_FOUND_SRC: case COPYENGINE_E_PATH_NOT_FOUND_DEST: return Why::NotFound;
    case COPYENGINE_E_NET_DISCONNECT_SRC: case COPYENGINE_E_NET_DISCONNECT_DEST: return Why::Offline;
    case COPYENGINE_E_SHARING_VIOLATION_SRC: case COPYENGINE_E_SHARING_VIOLATION_DEST: return Why::InUse;
    case COPYENGINE_E_ALREADY_EXISTS_NORMAL: case COPYENGINE_E_ALREADY_EXISTS_READONLY:
    case COPYENGINE_E_ALREADY_EXISTS_SYSTEM: case COPYENGINE_E_ALREADY_EXISTS_FOLDER: return Why::Exists;
    case COPYENGINE_E_RECYCLE_FORCE_NUKE: case COPYENGINE_E_RECYCLE_SIZE_TOO_BIG:
    case COPYENGINE_E_RECYCLE_PATH_TOO_LONG: case COPYENGINE_E_RECYCLE_BIN_NOT_FOUND: return Why::NoTrash;
    default: return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? whyOf(osStatus(HRESULT_CODE(hr))) : Why::Io;
    }
}

Status statusOf(HRESULT hr)
{
    if (reallyDone(hr))
        return {};
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 && HRESULT_CODE(hr) ? osStatus(HRESULT_CODE(hr))
                                                                      : Status{Err::Io, uint32_t(hr)};
}

// Lives on the stack of runShell(), which unadvises it before returning.
class Sink final : public IFileOperationProgressSink {
public:
    Sink(Work &w, Verb verb, std::vector<ShellItem> &items) : w_(w), verb_(verb), items_(items) {}
    // Reports about `path` are about this item. The shell spells paths in its own way: it
    // turns C:\Users\RUNNER~1 into the long name, for one.
    void expect(const std::string &path, size_t item)
    {
        if (!path.empty())
            index_[pathKey(path)] = item;
    }
    bool refused = false; // the Recycle Bin would not take something

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
    {
        if (id != IID_IUnknown && id != IID_IFileOperationProgressSink) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = static_cast<IFileOperationProgressSink *>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE StartOperations() override { return next(); }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem *, LPCWSTR) override { return next(); }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem *item, LPCWSTR, HRESULT hr, IShellItem *made) override
    {
        return after(pathOf(item), hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return next(); }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem *item, IShellItem *, LPCWSTR, HRESULT hr, IShellItem *made) override
    {
        return after(pathOf(item), hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return next(); }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem *item, IShellItem *, LPCWSTR, HRESULT hr, IShellItem *made) override
    {
        return after(pathOf(item), hr, made);
    }
    // The last guard against a silent permanent delete: the shell says here, before it acts,
    // whether the item will go to the Recycle Bin. An error ends the batch.
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem *) override
    {
        if (verb_ == Verb::Recycle && !(flags & TSF_DELETE_RECYCLE_IF_POSSIBLE)) {
            refused = true;
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        }
        return next();
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem *item, HRESULT hr, IShellItem *made) override
    {
        return after(pathOf(item), hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem *, LPCWSTR) override { return next(); }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem *folder, LPCWSTR name, LPCWSTR, DWORD, HRESULT hr, IShellItem *made) override
    {
        return after(joinPath(pathOf(folder), toWtf8(reinterpret_cast<const char16_t *>(name))), hr, made);
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT total, UINT soFar) override
    {
        if (const uint64_t bytes = w_.bytesTotal; bytes && total)
            w_.bytesDone = uint64_t(double(bytes) * std::min(soFar, total) / total);
        w_.tick({});
        return next();
    }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    HRESULT next() { return w_.stopped() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK; }

    // Told once per file or folder, also for those inside a folder.
    HRESULT after(const std::string &path, HRESULT hr, IShellItem *made)
    {
        const auto known = index_.find(pathKey(path));
        const bool done = reallyDone(hr);
        if (known != index_.end()) {
            ShellItem &item = items_[known->second];
            item.done = done;
            item.why = done ? Why::None : whyOfResult(hr);
            item.status = statusOf(hr);
            item.created = pathOf(made);
        } else if (!done && whyOfResult(hr) != Why::Cancelled) {
            w_.problem(path, {}, whyOfResult(hr), statusOf(hr));
        }
        if (done)
            w_.addDone(1);
        w_.tick(path);
        return S_OK;
    }

    Work &w_;
    const Verb verb_;
    std::vector<ShellItem> &items_;
    std::unordered_map<std::string, size_t> index_;
};

// For systems whose IFileOperation is a stub, which today means wine. Needs no sink: the
// disk tells what happened.
void runOldShell(Work &w, Verb verb, std::vector<ShellItem> &items)
{
    for (ShellItem &item : items) {
        if (w.stopped())
            return;
        std::wstring from = wide(item.from), to = wide(item.to);
        from.push_back(L'\0');
        to.push_back(L'\0');
        SHFILEOPSTRUCTW op{};
        op.pFrom = from.c_str();
        op.pTo = to.c_str();
        op.wFunc = verb == Verb::Copy ? FO_COPY : verb == Verb::Move ? FO_MOVE : FO_DELETE;
        op.fFlags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR
            | (verb == Verb::Recycle ? FOF_ALLOWUNDO : 0);
        int error = 0;
        if (verb == Verb::NewFolder)
            error = CreateDirectoryW(wide(item.to).c_str(), nullptr) ? 0 : int(GetLastError());
        else if (verb == Verb::Rename) // the old call refuses a change of case
            error = MoveFileExW(wide(item.from).c_str(), wide(item.to).c_str(), 0) ? 0 : int(GetLastError());
        else
            error = SHFileOperationW(&op);
        item.done = error == 0 && !op.fAnyOperationsAborted;
        item.status = item.done ? Status{} : osStatus(uint32_t(error));
        item.why = item.done ? Why::None : whyOf(item.status);
        item.created = item.to;
        w.addDone(item.done);
        w.tick(item.from);
    }
}

// Hands all items over at once, which takes a third less time than one after the other.
bool removeTogether(IFileOperation *op, std::vector<ShellItem> &items, Sink &sink)
{
    struct Parent {
        Com<IShellFolder> folder;
        LPITEMIDLIST id = nullptr;
        std::string path; // as the shell spells it
        ~Parent() { CoTaskMemFree(id); }
    };
    std::unordered_map<std::string, Parent> parents;
    std::vector<LPITEMIDLIST> ids;
    std::vector<size_t> index;
    for (size_t i = 0; i < items.size(); ++i) {
        const std::string &from = items[i].from, name = baseName(from);
        const auto [at, fresh] = parents.try_emplace(parentPath(from));
        Parent &parent = at->second;
        if (fresh && SUCCEEDED(SHParseDisplayName(wide(at->first).c_str(), nullptr, &parent.id, 0, nullptr))) {
            (void)SHBindToObject(nullptr, parent.id, nullptr, IID_IShellFolder, reinterpret_cast<void **>(parent.folder.raw()));
            PWSTR text = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(parent.id, SIGDN_FILESYSPATH, &text)) && text)
                parent.path = normalizePath(toWtf8(reinterpret_cast<const char16_t *>(text)));
            CoTaskMemFree(text);
        }
        // Asking the folder is several times quicker than beginning at the desktop each time.
        LPITEMIDLIST id = nullptr, child = nullptr;
        if (parent.folder && SUCCEEDED(parent.folder->ParseDisplayName(nullptr, nullptr, wide(name).data(), nullptr,
                                                                       reinterpret_cast<PIDLIST_RELATIVE *>(&child), nullptr)))
            id = ILCombine(parent.id, child);
        CoTaskMemFree(child);
        const HRESULT hr = id ? S_OK : SHParseDisplayName(wide(from).c_str(), nullptr, &id, 0, nullptr);
        if (FAILED(hr)) {
            items[i].why = whyOfResult(hr);
            items[i].status = statusOf(hr);
            continue;
        }
        sink.expect(from, i);
        if (!parent.path.empty() && name.find('~') == std::string::npos) {
            sink.expect(joinPath(parent.path, name), i);
        } else { // may be the short form of another name
            PWSTR text = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(id, SIGDN_FILESYSPATH, &text)) && text)
                sink.expect(normalizePath(toWtf8(reinterpret_cast<const char16_t *>(text))), i);
            CoTaskMemFree(text);
        }
        ids.push_back(id);
        index.push_back(i);
    }
    HRESULT hr = S_OK;
    if (!ids.empty()) {
        Com<IShellItemArray> all;
        hr = SHCreateShellItemArrayFromIDLists(UINT(ids.size()), const_cast<LPCITEMIDLIST *>(ids.data()),
                                                reinterpret_cast<IShellItemArray **>(all.raw()));
        if (SUCCEEDED(hr))
            hr = op->DeleteItems(all.get());
    }
    for (const LPITEMIDLIST id : ids)
        CoTaskMemFree(id);
    for (const size_t i : index) {
        if (FAILED(hr)) {
            items[i].why = whyOfResult(hr);
            items[i].status = statusOf(hr);
        }
    }
    return !ids.empty() && SUCCEEDED(hr);
}

// Returns true if the Recycle Bin would not take something, which ended the batch.
bool runBatch(Work &w, Verb verb, std::vector<ShellItem> &items, void *ownerWindow)
{
    const auto failAll = [&](HRESULT hr) {
        for (ShellItem &item : items) {
            item.why = whyOfResult(hr);
            item.status = statusOf(hr);
        }
        return false;
    };
    Com<IFileOperation> op;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation, op.raw());
    if (FAILED(hr))
        return failAll(hr);

    DWORD flags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR | FOFX_SHOWELEVATIONPROMPT;
    bool replacing = false;
    for (const ShellItem &item : items)
        replacing |= item.replace;
    switch (verb) {
    case Verb::Copy:
    case Verb::Move:
        // planTransfer() saw no collision. Should one have appeared since, both stay.
        if (!replacing)
            flags |= FOF_RENAMEONCOLLISION;
        flags |= FOFX_ADDUNDORECORD;
        break;
    case Verb::Recycle:
        flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING | FOFX_ADDUNDORECORD;
        break;
    case Verb::Rename:
        flags |= FOFX_ADDUNDORECORD;
        break;
    case Verb::Delete:
    case Verb::NewFolder:
        break;
    }
    hr = op->SetOperationFlags(flags);
    if (hr == E_NOTIMPL)
        return runOldShell(w, verb, items), false;
    if (FAILED(hr))
        return failAll(hr);
    if (ownerWindow)
        op->SetOwnerWindow(static_cast<HWND>(ownerWindow));

    Sink sink(w, verb, items);
    DWORD cookie = 0;
    if (FAILED(hr = op->Advise(&sink, &cookie)))
        return failAll(hr); // blind, we could neither cancel nor guard the Recycle Bin

    Com<IShellItem> folder;
    std::string folderPath;
    bool any = false;
    const bool removing = verb == Verb::Recycle || verb == Verb::Delete;
    if (removing)
        any = removeTogether(op.get(), items, sink);
    for (size_t i = 0; !removing && i < items.size(); ++i) {
        ShellItem &item = items[i];
        Com<IShellItem> source;
        hr = verb == Verb::NewFolder ? S_OK : shellItem(item.from, source);
        if (SUCCEEDED(hr) && (verb == Verb::Copy || verb == Verb::Move || verb == Verb::NewFolder)
            && (!folder || folderPath != parentPath(item.to))) {
            folderPath = parentPath(item.to);
            hr = shellItem(folderPath, folder);
        }
        const std::wstring name = wide(baseName(item.to));
        if (SUCCEEDED(hr)) {
            sink.expect(verb == Verb::NewFolder ? item.to : item.from, i);
            sink.expect(verb == Verb::NewFolder ? joinPath(pathOf(folder.get()), baseName(item.to))
                                                : pathOf(source.get()), i);
            switch (verb) {
            case Verb::Copy: hr = op->CopyItem(source.get(), folder.get(), name.c_str(), nullptr); break;
            case Verb::Move: hr = op->MoveItem(source.get(), folder.get(), name.c_str(), nullptr); break;
            case Verb::Rename: hr = op->RenameItem(source.get(), name.c_str(), nullptr); break;
            case Verb::NewFolder: hr = op->NewItem(folder.get(), FILE_ATTRIBUTE_DIRECTORY, name.c_str(), nullptr, nullptr); break;
            case Verb::Recycle:
            case Verb::Delete: break; // see removeTogether()
            }
        }
        if (FAILED(hr)) {
            item.why = whyOfResult(hr);
            item.status = statusOf(hr);
        }
        any |= SUCCEEDED(hr);
    }
    if (any) {
        hr = op->PerformOperations();
        BOOL aborted = FALSE; // a cancel can still return success
        op->GetAnyOperationsAborted(&aborted);
        if (aborted && !sink.refused)
            w.cutShort = true;
        // Inside a folder the shell obeys our cancel without calling the batch aborted.
        const bool stopped = aborted || w.cutShort;
        // The shell reports a folder as done when it begins with it. After a cancel, the
        // last one it began with is most likely incomplete.
        for (size_t i = items.size(); stopped && i-- > 0;) {
            ShellItem &item = items[i];
            if (!item.done)
                continue;
            const Info from = lookup(item.from);
            if (verb == Verb::Copy ? from.isDir : verb != Verb::NewFolder && verb != Verb::Rename && from.exists) {
                item.done = false;
                item.why = Why::Cancelled;
            }
            break;
        }
        for (ShellItem &item : items) {
            if (item.done || item.why != Why::Cancelled)
                continue;
            if (!stopped) { // nobody told us about it; do not call that a cancel
                item.why = FAILED(hr) ? whyOfResult(hr) : Why::Io;
                item.status = FAILED(hr) ? statusOf(hr) : Status{Err::Io, 0};
            }
        }
    }
    op->Unadvise(cookie);
    return sink.refused;
}

} // namespace

void runShell(Work &w, Verb verb, std::vector<ShellItem> &items, void *ownerWindow)
{
    if (items.empty())
        return;
    const Apartment apartment;
    const auto run = [&](std::vector<ShellItem> &batch) { return runBatch(w, verb, batch, ownerWindow); };
    if (verb == Verb::Recycle)
        recycleInBatches(w, items, run);
    else
        run(items);
}

} // namespace qtx::ops
