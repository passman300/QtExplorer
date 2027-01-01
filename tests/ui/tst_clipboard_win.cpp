// The real Windows clipboard, seen from both sides: raw Win32, and the shell itself, which
// is the code that File Explorer runs for its Copy, Cut and Paste commands.
#include "ops/clipboard.h"

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QMimeData>
#include <QTemporaryDir>
#include <QtTest>

#include <windows.h>

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

using namespace Qt::StringLiterals;

namespace {

const wchar_t *wide(const QString &s) { return reinterpret_cast<const wchar_t *>(s.utf16()); }

template <typename T>
struct Com {
    T *p = nullptr;
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com()
    {
        if (p)
            p->Release();
    }
    void **raw() { return reinterpret_cast<void **>(&p); }
};

// What another program reads.
struct Raw {
    QStringList paths;
    DWORD effect = 0;
};
Raw readRaw()
{
    Raw out;
    for (int i = 0; i < 50 && !OpenClipboard(nullptr); ++i)
        Sleep(20);
    if (const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP))) {
        for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; ++i) {
            wchar_t path[2048] = {};
            DragQueryFileW(drop, i, path, 2048);
            out.paths << QString::fromWCharArray(path);
        }
    }
    if (const HANDLE h = GetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"))) {
        if (const auto *v = static_cast<const DWORD *>(GlobalLock(h)))
            out.effect = *v;
        GlobalUnlock(h);
    }
    CloseClipboard();
    return out;
}

bool invoke(IContextMenu *menu, const char *verb, HWND window)
{
    const HMENU popup = CreatePopupMenu();
    menu->QueryContextMenu(popup, 0, 1, 0x7FFF, CMF_NORMAL);
    CMINVOKECOMMANDINFO run{};
    run.cbSize = sizeof run;
    run.fMask = CMIC_MASK_NOASYNC | CMIC_MASK_FLAG_NO_UI;
    run.hwnd = window;
    run.lpVerb = verb;
    run.nShow = SW_SHOWNORMAL;
    const HRESULT hr = menu->InvokeCommand(&run);
    DestroyMenu(popup);
    if (FAILED(hr))
        qWarning("%s: 0x%08lx", verb, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

// Right-click on the file, then `verb`.
bool shellVerb(const QString &path, const char *verb, HWND window)
{
    Com<IShellItem> item;
    Com<IContextMenu> menu;
    return SUCCEEDED(SHCreateItemFromParsingName(wide(path), nullptr, IID_IShellItem, item.raw()))
        && SUCCEEDED(item.p->BindToHandler(nullptr, BHID_SFUIObject, IID_IContextMenu, menu.raw()))
        && invoke(menu.p, verb, window);
}

// Right-click on the background of the folder, then Paste.
bool shellPaste(const QString &folder, HWND window)
{
    Com<IShellItem> item;
    Com<IShellFolder> shell;
    Com<IContextMenu> menu;
    return SUCCEEDED(SHCreateItemFromParsingName(wide(folder), nullptr, IID_IShellItem, item.raw()))
        && SUCCEEDED(item.p->BindToHandler(nullptr, BHID_SFObject, IID_IShellFolder, shell.raw()))
        && SUCCEEDED(shell.p->CreateViewObject(window, IID_IContextMenu, menu.raw()))
        && invoke(menu.p, "paste", window);
}

} // namespace

class TestClipboardWin : public QObject {
    Q_OBJECT

    QTemporaryDir temp_;
    QString dir_; // without 8.3 names, native separators
    std::unique_ptr<QWidget> window_;

    HWND hwnd() const { return reinterpret_cast<HWND>(window_->winId()); }
    QString make(const QString &name, const QByteArray &data = "data")
    {
        const QString path = dir_ + u'\\' + name;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
            qFatal("cannot write");
        return path;
    }

private Q_SLOTS:
    void initTestCase()
    {
        QCOMPARE(QGuiApplication::platformName(), u"windows"_s);
        dir_ = QDir::toNativeSeparators(QFileInfo(temp_.path()).canonicalFilePath());
        window_ = std::make_unique<QWidget>();
        window_->show();
        QVERIFY(QTest::qWaitForWindowExposed(window_.get()));
    }
    void cleanup() { QGuiApplication::clipboard()->clear(); }

    void othersReadWhatWeWrite()
    {
        const QStringList paths{make(u"a b%#&.txt"_s), make(u"\u5199\u771f \U0001F600.png"_s), dir_};
        QGuiApplication::clipboard()->setMimeData(clipboard::make(paths, clipboard::Intent::Cut));
        Raw raw = readRaw();
        QCOMPARE(raw.paths, paths);
        QCOMPARE(raw.effect, DWORD(DROPEFFECT_MOVE));
        QGuiApplication::clipboard()->setMimeData(clipboard::make(paths, clipboard::Intent::Copy));
        raw = readRaw();
        QCOMPARE(raw.paths, paths);
        QCOMPARE(raw.effect, DWORD(DROPEFFECT_COPY | DROPEFFECT_LINK));
    }

    void weReadWhatExplorerWrites()
    {
        const QString path = make(u"from explorer \u00e9%20.txt"_s);
        for (const bool cut : {false, true}) {
            QVERIFY(shellVerb(path, cut ? "cut" : "copy", hwnd()));
            clipboard::Files files;
            QTRY_VERIFY((files = clipboard::read(QGuiApplication::clipboard()->mimeData())).paths.size() == 1);
            QCOMPARE(QDir::toNativeSeparators(files.paths[0]), path);
            QCOMPARE(files.cut, cut);
        }
    }

    void explorerPastesWhatWeWrite()
    {
        const QString path = make(u"to explorer.txt"_s, "hello"), folder = dir_ + u"\\into"_s;
        for (const bool cut : {false, true}) {
            QDir(folder).removeRecursively();
            QVERIFY(QDir().mkdir(folder));
            QGuiApplication::clipboard()->setMimeData(
                clipboard::make({path}, cut ? clipboard::Intent::Cut : clipboard::Intent::Copy));
            QVERIFY(shellPaste(folder, hwnd()));
            QFile pasted(folder + u"\\to explorer.txt"_s);
            const auto content = [&] {
                const QByteArray data = pasted.open(QIODevice::ReadOnly) ? pasted.readAll() : QByteArray();
                pasted.close();
                return data;
            };
            QTRY_COMPARE_WITH_TIMEOUT(content(), QByteArray("hello"), 20000);
            QTRY_COMPARE_WITH_TIMEOUT(QFile::exists(path), !cut, 20000);
        }
    }
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv); // also starts OLE, which the shell's menus need
    TestClipboardWin test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_clipboard_win.moc"
