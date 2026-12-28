// The left sidebar and its Media tab, driven with QTest on the offscreen
// platform and found by objectName: the sidebar's close / reopen, the media
// pool's list (folders, sort order, in use, missing, backup audio), drag out (file URLs),
// drops in, add to timeline (a double-click or Enter, not a click), remove,
// thumbnails (and their disk cache). No GPU, no media decoding. The run is on a
// simulated KDE single-click desktop, where a click is an activation.
// Exit code is the failure count. ORBIS_MEDIA_SHOT=<path> saves a picture of
// the sidebar.

#include "MediaPoolPanel.h"
#include "TabSidebar.h"
#include "ThumbnailCache.h"
#include "Theme.h"

#include "../core/MediaPool.h"
#include "support/DragPos.h"

#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMimeData>
#include <QMutex>
#include <QProxyStyle>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QToolButton>
#include <QUrl>
#include <QWheelEvent>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                           \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

template <typename T> T *find(QObject *root, const char *name)
{
    T *w = root->findChild<T *>(QLatin1String(name));
    if (!w)
        std::printf("FAIL  no %s named \"%s\"\n", T::staticMetaObject.className(), name);
    return w;
}

void writeFile(const QString &path)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.write("x");
}

// The list's file rows, top to bottom: "folder/file".
QStringList rows(MediaPoolList *list)
{
    QStringList out;
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        const QTreeWidgetItem *folder = list->topLevelItem(i);
        for (int j = 0; j < folder->childCount(); ++j)
            out << folder->text(0) + QLatin1Char('/') + folder->child(j)->text(0);
    }
    return out;
}

QTreeWidgetItem *row(MediaPoolList *list, const QString &fileName)
{
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        QTreeWidgetItem *folder = list->topLevelItem(i);
        for (int j = 0; j < folder->childCount(); ++j)
            if (folder->child(j)->text(0) == fileName)
                return folder->child(j);
    }
    return nullptr;
}

void testSidebar()
{
    TabSidebar bar(TabSidebar::Side::Left, QStringLiteral("sourcesSidebar"));
    auto *page = new QLabel(QStringLiteral("page"));
    page->setObjectName(QStringLiteral("mediaPoolPanel"));
    bar.addTab(page, QStringLiteral("film"), QStringLiteral("Media"));
    bar.setToggleKeys(QStringLiteral("Ctrl+B"));
    bar.resize(300, 400);
    bar.show();

    auto *tab = find<QToolButton>(&bar, "mediaPoolPanelTab");
    auto *close = find<QToolButton>(&bar, "sourcesSidebarClose");
    auto *strip = find<QWidget>(&bar, "sourcesSidebarStrip");
    auto *open = find<QToolButton>(&bar, "sourcesSidebarOpen");
    if (!tab || !close || !strip || !open)
        return;
    CHECK(tab->isChecked());
    CHECK(tab->toolTip() == QStringLiteral("Media"));
    CHECK(bar.currentIndex() == 0);
    CHECK(close->toolTip().contains(QStringLiteral("Ctrl+B")));
    // The close button sits left of the tab on the left side.
    CHECK(close->geometry().x() < tab->geometry().x());
    CHECK(page->isVisible() && !strip->isVisible());

    QSignalSpy openSpy(&bar, &TabSidebar::openChanged);
    close->click();
    CHECK(!bar.isOpen());
    CHECK(!page->isVisible() && strip->isVisible());
    CHECK(openSpy.size() == 1 && openSpy.first().first().toBool() == false);
    // Closed, it's a slim strip.
    CHECK(bar.sizeHint().width() < 40);
    open->click();
    CHECK(bar.isOpen() && page->isVisible() && !strip->isVisible());
    bar.toggle();
    CHECK(!bar.isOpen());
    CHECK(openSpy.size() == 3);
    bar.toggle();
}

void testSidebarResize()
{
    QWidget window;
    window.resize(1200, 600);
    auto *bar = new TabSidebar(TabSidebar::Side::Left, QStringLiteral("sourcesSidebar"), &window);
    auto *page = new QLabel(QStringLiteral("page"));
    page->setObjectName(QStringLiteral("mediaPoolPanel"));
    bar->addTab(page, QStringLiteral("film"), QStringLiteral("Media"));
    bar->setPageWidthRange(200, 300, 900);
    bar->setPageWidth(300);
    bar->resize(bar->sizeHint().width(), 600);
    window.show();
    CHECK(bar->pageWidth() == 300);
    bar->setPageWidth(50); // clamped to the range
    CHECK(bar->pageWidth() == 200);
    bar->setPageWidth(300);

    auto *handle = find<QWidget>(bar, "sourcesSidebarHandle");
    if (!handle)
        return;
    CHECK(handle->isVisible());
    QSignalSpy widthSpy(bar, &TabSidebar::pageWidthChanged);
    const QPoint at(2, 100);
    // Drag 120 px right: wider.
    QTest::mousePress(handle, Qt::LeftButton, {}, at);
    QMouseEvent move(QEvent::MouseMove, QPointF(at + QPoint(120, 0)),
                     QPointF(handle->mapToGlobal(at + QPoint(120, 0))), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(handle, &move);
    QTest::mouseRelease(handle, Qt::LeftButton, {}, at + QPoint(120, 0));
    CHECK(bar->pageWidth() == 420);
    CHECK(widthSpy.size() == 1 && widthSpy.first().first().toInt() == 420);
    // Far right: at most half the window.
    QTest::mousePress(handle, Qt::LeftButton, {}, at);
    QMouseEvent far(QEvent::MouseMove, QPointF(at + QPoint(2000, 0)),
                    QPointF(handle->mapToGlobal(at + QPoint(2000, 0))), Qt::NoButton,
                    Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(handle, &far);
    QTest::mouseRelease(handle, Qt::LeftButton, {}, at);
    CHECK(bar->pageWidth() == 600);
    // Double-click: the default width.
    QTest::mouseDClick(handle, Qt::LeftButton, {}, at);
    CHECK(bar->pageWidth() == 300);
    CHECK(widthSpy.size() == 3);
    // Closed: no handle.
    bar->setOpen(false);
    CHECK(!handle->isVisible());
}

struct MediaTabFixture {
    QTemporaryDir tmp;
    QString a, b, clip1, clip2, phone, song, gone;
    MediaPool pool;
    std::unique_ptr<MediaPoolPanel> panel;
    MediaPoolList *list = nullptr;

    MediaTabFixture()
    {
        a = tmp.path() + QStringLiteral("/DCIM");
        b = tmp.path() + QStringLiteral("/Music");
        QDir().mkpath(a);
        QDir().mkpath(b);
        clip2 = a + QStringLiteral("/VID_2.insv");
        clip1 = a + QStringLiteral("/VID_1.insv");
        phone = a + QStringLiteral("/phone.mp4");
        song = b + QStringLiteral("/song.mp3");
        gone = b + QStringLiteral("/gone.wav");
        for (const QString &file : {clip1, clip2, phone, song})
            writeFile(file);
    }
};

void testMediaTabRows(MediaTabFixture &f)
{
    MediaPool &pool = f.pool;
    // Added out of order: the list sorts by folder, then name.
    pool.add({f.song, MediaItem::Kind::Audio, 185000});
    pool.add({f.clip2, MediaItem::Kind::Clip360, 42000, 2880, 2880, 29.97});
    pool.add({f.gone, MediaItem::Kind::Audio, 1000});
    pool.add({f.clip1, MediaItem::Kind::Clip360, 61000, 3840, 3840, 29.97});
    pool.add({f.phone, MediaItem::Kind::Video, 9000, 1080, 1920, 30.0});
    CHECK(!pool.add({f.clip1, MediaItem::Kind::Clip360, 1})); // already there
    CHECK(pool.item(f.gone) && pool.item(f.gone)->missing);
    CHECK(pool.item(f.song) && !pool.item(f.song)->missing);

    f.panel = std::make_unique<MediaPoolPanel>(&pool);
    MediaPoolPanel &panel = *f.panel;
    panel.resize(300, 500);
    panel.show();
    MediaPoolList *list = panel.list();
    f.list = list;
    CHECK(list->objectName() == QStringLiteral("mediaPoolList"));
    CHECK(find<QToolButton>(&panel, "mediaImportFilesButton"));
    CHECK(find<QToolButton>(&panel, "mediaImportFolderButton"));

    CHECK(list->topLevelItemCount() == 2);
    CHECK(rows(list) ==
          (QStringList{QStringLiteral("DCIM/phone.mp4"), QStringLiteral("DCIM/VID_1.insv"),
                       QStringLiteral("DCIM/VID_2.insv"), QStringLiteral("Music/gone.wav"),
                       QStringLiteral("Music/song.mp3")}));
    CHECK(list->topLevelItem(0)->data(0, MediaPoolPanel::CountRole).toInt() == 3);
    CHECK(list->topLevelItem(0)->isExpanded());
    if (QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"))) {
        CHECK(r->data(0, MediaPoolPanel::DetailsRole).toString() == QStringLiteral("360° · 1:01"));
        CHECK(r->data(0, MediaPoolPanel::FormatRole).toString() ==
              QStringLiteral("3840×3840 · 29.97 fps")); // no mode provider: the lens size
    }
    if (QTreeWidgetItem *r = row(list, QStringLiteral("phone.mp4")))
        CHECK(r->data(0, MediaPoolPanel::FormatRole).toString() ==
              QStringLiteral("1080×1920 · 30 fps"));
    if (QTreeWidgetItem *r = row(list, QStringLiteral("song.mp3")))
        CHECK(r->data(0, MediaPoolPanel::DetailsRole).toString() == QStringLiteral("Audio · 3:05"));
    QTreeWidgetItem *goneRow = row(list, QStringLiteral("gone.wav"));
    CHECK(goneRow && goneRow->data(0, MediaPoolPanel::MissingRole).toBool());
    CHECK(goneRow && !(goneRow->flags() & Qt::ItemIsDragEnabled));
}

void testMediaTabFolders(MediaTabFixture &f)
{
    MediaPool &pool = f.pool;
    MediaPoolList *list = f.list;
    // Folders open and close on a click, and stay so through a rebuild.
    QTreeWidgetItem *music = list->topLevelItem(1);
    emit list->itemClicked(music, 0);
    CHECK(!music->isExpanded());
    pool.add({f.b + QStringLiteral("/new.flac"), MediaItem::Kind::Audio, 1000});
    CHECK(!list->topLevelItem(1)->isExpanded());
    emit list->itemClicked(list->topLevelItem(1), 0);
    CHECK(list->topLevelItem(1)->isExpanded());
}

void testMediaTabInUse(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPoolList *list = f.list;
    // In use: marked, and can't be removed.
    panel.setInUse({f.clip1});
    CHECK(row(list, QStringLiteral("VID_1.insv"))->data(0, MediaPoolPanel::InUseRole).toBool());
    CHECK(!row(list, QStringLiteral("VID_2.insv"))->data(0, MediaPoolPanel::InUseRole).toBool());
    auto *remove = find<QAction>(&panel, "mediaRemoveAction");
    auto *add = find<QAction>(&panel, "mediaAddToTimelineAction");
    if (!remove || !add)
        return;
    panel.selectPaths({f.clip1, f.clip2});
    CHECK(panel.selectedPaths() == (QStringList{f.clip1, f.clip2}));
    CHECK(!remove->isEnabled());
    CHECK(add->isEnabled());
}

void testMediaTabFileActions(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPool &pool = f.pool;
    // The files themselves: not for one in use, nor one that isn't on the
    // disk; a free selection offers both, and the panel only asks.
    auto *trash = find<QAction>(&panel, "mediaMoveToTrashAction");
    auto *wipe = find<QAction>(&panel, "mediaDeletePermanentlyAction");
    if (!trash || !wipe)
        return;
    CHECK(trash->text() == QStringLiteral("Move to &trash"));
    CHECK(wipe->text() == QStringLiteral("&Delete permanently"));
    QSignalSpy trashSpy(&panel, &MediaPoolPanel::moveToTrashRequested);
    QSignalSpy wipeSpy(&panel, &MediaPoolPanel::deletePermanentlyRequested);
    // An in-use file in the selection blocks both.
    panel.selectPaths({f.clip1, f.clip2});
    CHECK(!trash->isEnabled() && !wipe->isEnabled());
    CHECK(trash->toolTip().contains(QStringLiteral("timeline")));
    CHECK(wipe->toolTip().contains(QStringLiteral("timeline")));
    trash->trigger();
    wipe->trigger();
    CHECK(trashSpy.isEmpty() && wipeSpy.isEmpty());
    // A missing file in the selection blocks both.
    panel.selectPaths({f.gone, f.clip2});
    CHECK(!trash->isEnabled() && !wipe->isEnabled());
    CHECK(wipe->toolTip().contains(QStringLiteral("disk")));
    panel.selectPaths({f.gone});
    CHECK(!trash->isEnabled() && !wipe->isEnabled());
    panel.selectPaths({f.clip2, f.song});
    CHECK(trash->isEnabled() && wipe->isEnabled());
    trash->trigger();
    CHECK(trashSpy.size() == 1 &&
          trashSpy.first().first().toStringList() == (QStringList{f.clip2, f.song}));
    wipe->trigger();
    CHECK(wipeSpy.size() == 1 &&
          wipeSpy.first().first().toStringList() == (QStringList{f.clip2, f.song}));
    CHECK(pool.contains(f.clip2) && pool.contains(f.song)); // the panel didn't touch them
}

void testMediaTabShortcuts(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPool &pool = f.pool;
    MediaPoolList *list = f.list;
    auto *trash = find<QAction>(&panel, "mediaMoveToTrashAction");
    auto *wipe = find<QAction>(&panel, "mediaDeletePermanentlyAction");
    if (!trash || !wipe)
        return;
    QSignalSpy trashSpy(&panel, &MediaPoolPanel::moveToTrashRequested);
    QSignalSpy wipeSpy(&panel, &MediaPoolPanel::deletePermanentlyRequested);
    // Shift+Delete asks for the trash, Ctrl+Shift+Delete for a permanent
    // delete. Both act on the focused view.
    CHECK(trash->shortcut() == QKeySequence(Qt::SHIFT | Qt::Key_Delete));
    CHECK(wipe->shortcut() == QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Delete));
    CHECK(trash->shortcutContext() == Qt::WidgetShortcut);
    CHECK(wipe->shortcutContext() == Qt::WidgetShortcut);
    panel.activateWindow();
    CHECK(QTest::qWaitForWindowActive(&panel));
    list->setFocus();
    CHECK(list->hasFocus());
    trashSpy.clear();
    wipeSpy.clear();
    QTest::keyClick(list, Qt::Key_Delete, Qt::ShiftModifier);
    CHECK(trashSpy.size() == 1 &&
          trashSpy.first().first().toStringList() == (QStringList{f.clip2, f.song}));
    CHECK(wipeSpy.isEmpty());
    QTest::keyClick(list, Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier);
    CHECK(wipeSpy.size() == 1 &&
          wipeSpy.first().first().toStringList() == (QStringList{f.clip2, f.song}));
    CHECK(trashSpy.size() == 1);
    CHECK(pool.contains(f.clip2) && pool.contains(f.song) && QFile::exists(f.clip2) &&
          QFile::exists(f.song)); // the panel only asks

    // An in-use file in the selection: both shortcuts stay quiet.
    panel.selectPaths({f.clip1, f.clip2});
    CHECK(!trash->isEnabled() && !wipe->isEnabled());
    trashSpy.clear();
    wipeSpy.clear();
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Delete, Qt::ShiftModifier);
    QTest::keyClick(list, Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier);
    CHECK(trashSpy.isEmpty() && wipeSpy.isEmpty());

    // Another widget's focus: the views' shortcuts stay quiet.
    panel.selectPaths({f.clip2, f.song});
    CHECK(trash->isEnabled() && wipe->isEnabled());
    auto *import = find<QToolButton>(&panel, "mediaImportFilesButton");
    if (import) {
        import->setFocus();
        CHECK(import->hasFocus());
        trashSpy.clear();
        wipeSpy.clear();
        QTest::keyClick(import, Qt::Key_Delete, Qt::ShiftModifier);
        QTest::keyClick(import, Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier);
        CHECK(trashSpy.isEmpty() && wipeSpy.isEmpty());
        list->setFocus();
    }
}

void testMediaTabLocate(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPoolList *list = f.list;
    // Locate file…: only for one missing file; double-clicking a missing
    // file asks for it too, instead of adding it.
    auto *locate = find<QAction>(&panel, "mediaLocateAction");
    if (!locate)
        return;
    QSignalSpy locateSpy(&panel, &MediaPoolPanel::locateRequested);
    panel.selectPaths({f.clip2});
    CHECK(!locate->isEnabled());
    panel.selectPaths({f.gone, f.clip2});
    CHECK(!locate->isEnabled());
    panel.selectPaths({f.gone});
    CHECK(locate->isEnabled());
    locate->trigger();
    CHECK(locateSpy.size() == 1 && locateSpy.first().first().toString() == f.gone);
    {
        QSignalSpy addSpy(&panel, &MediaPoolPanel::addToTimelineRequested);
        emit list->itemDoubleClicked(row(list, QStringLiteral("gone.wav")), 0);
        CHECK(locateSpy.size() == 2 && addSpy.isEmpty());
    }
    // Save clip report…: one file that's there.
    if (auto *report = find<QAction>(&panel, "mediaClipReportAction")) {
        QSignalSpy reportSpy(&panel, &MediaPoolPanel::clipReportRequested);
        panel.selectPaths({f.gone});
        CHECK(!report->isEnabled());
        panel.selectPaths({f.gone, f.clip2});
        CHECK(!report->isEnabled());
        panel.selectPaths({f.clip2});
        CHECK(report->isEnabled());
        report->trigger();
        CHECK(reportSpy.size() == 1 && reportSpy.first().first().toString() == f.clip2);
    } else {
        CHECK(false);
    }
}

void testMediaTabDragOut(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPoolList *list = f.list;
    // Drag out: the files as URLs, missing ones left out.
    panel.selectPaths({f.clip2, f.gone});
    {
        QList<QTreeWidgetItem *> items = list->selectedItems();
        const QMimeData *mime = list->model()->mimeData(list->selectionModel()->selectedIndexes());
        CHECK(items.size() == 2);
        CHECK(mime && mime->urls() == QList<QUrl>{QUrl::fromLocalFile(f.clip2)});
        delete mime;
    }
}

void testMediaTabAddToTimeline(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPoolList *list = f.list;
    // Add to timeline: the selected files that are there.
    auto *add = find<QAction>(&panel, "mediaAddToTimelineAction");
    if (!add)
        return;
    QSignalSpy addSpy(&panel, &MediaPoolPanel::addToTimelineRequested);
    add->trigger();
    CHECK(addSpy.size() == 1 && addSpy.first().first().toStringList() == QStringList{f.clip2});
    // A double-click on a row does the same, and so does Enter; a plain click
    // only selects it, even here, where Qt reports one click as an activation.
    {
        QTreeWidgetItem *const phone = row(list, QStringLiteral("phone.mp4"));
        const QPoint at = list->visualItemRect(phone).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, at);
        CHECK(list->currentItem() == phone);
        CHECK(addSpy.size() == 1);
        // 10 ms apart, or QTest spaces them 500 ms and they are two clicks.
        QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, at, 10);
        CHECK(addSpy.size() == 2);
        QTest::keyClick(list, Qt::Key_Return);
        CHECK(addSpy.size() == 3);
        // The keypad's Enter, which always comes with Qt::KeypadModifier.
        QTest::keyClick(list, Qt::Key_Enter, Qt::KeypadModifier);
        CHECK(addSpy.size() == 4);
        panel.selectPaths({f.clip2, f.gone}); // as the section above left them
    }
}

void testMediaTabRemove(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPool &pool = f.pool;
    MediaPoolList *list = f.list;
    // Remove: gone from the pool and the list; the selection stays on the rest.
    auto *remove = find<QAction>(&panel, "mediaRemoveAction");
    if (!remove)
        return;
    remove->trigger();
    CHECK(!pool.contains(f.clip2) && !pool.contains(f.gone));
    CHECK(!row(list, QStringLiteral("VID_2.insv")));
}

void testMediaTabDrops(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPoolList *list = f.list;
    // Drops from outside: known files and folders, nothing else.
    QSignalSpy dropSpy(&panel, &MediaPoolPanel::filesDropped);
    {
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(f.song), QUrl::fromLocalFile(f.b),
                      QUrl::fromLocalFile(f.tmp.path() + QStringLiteral("/notes.txt"))});
        const QPoint at = list->viewport()->rect().center();
        QDragEnterEvent enter(testdrag::pos(at), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);
        QApplication::sendEvent(list->viewport(), &enter);
        CHECK(enter.isAccepted());
        QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(list->viewport(), &drop);
        CHECK(dropSpy.size() == 1 &&
              dropSpy.first().first().toStringList() == (QStringList{f.song, f.b}));
    }
    {
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(f.tmp.path() + QStringLiteral("/notes.txt"))});
        QDragEnterEvent enter(testdrag::pos(QPoint(5, 5)), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);
        QApplication::sendEvent(list->viewport(), &enter);
        CHECK(!enter.isAccepted());
    }
}

void testMediaTabThumbnails(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPoolList *list = f.list;
    // Thumbnails from the provider, on a worker thread.
    panel.setThumbnailProvider([](const MediaItem &m, const QSize &size) {
        if (m.kind == MediaItem::Kind::Audio)
            return QImage();
        QImage img(size, QImage::Format_RGB32);
        img.fill(Qt::red);
        return img;
    });
    CHECK(QTest::qWaitFor(
        [&] {
            const QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"));
            return r && !r->data(0, MediaPoolPanel::ThumbnailRole).value<QImage>().isNull();
        },
        5000));
}

void testMediaTabMode(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPool &pool = f.pool;
    MediaPoolList *list = f.list;
    // The recording mode from the provider, on a worker thread; asked for 360
    // clips only (VID_2 was removed above, the phone video isn't one).
    QSet<QString> askedMode;
    QMutex askedMx;
    panel.setModeProvider([&](const MediaItem &m) {
        QMutexLocker lock(&askedMx);
        askedMode.insert(QFileInfo(m.path).fileName());
        return QStringLiteral("8K");
    });
    CHECK(QTest::qWaitFor(
        [&] {
            const QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"));
            return r && r->data(0, MediaPoolPanel::FormatRole).toString() ==
                            QStringLiteral("8K · 29.97 fps");
        },
        5000));
    QTest::qWait(50);
    {
        QMutexLocker lock(&askedMx);
        CHECK(askedMode == QSet<QString>{QStringLiteral("VID_1.insv")});
        askedMode.clear();
    }
    // A rebuild keeps the mode without asking again.
    pool.setItems(pool.items());
    if (QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv")))
        CHECK(r->data(0, MediaPoolPanel::FormatRole).toString() ==
              QStringLiteral("8K · 29.97 fps"));
    QTest::qWait(50);
    {
        QMutexLocker lock(&askedMx);
        CHECK(askedMode.isEmpty());
    }
}

void testMediaTabStatusAndEmpty(MediaTabFixture &f)
{
    MediaPoolPanel &panel = *f.panel;
    MediaPool &pool = f.pool;
    MediaPoolList *list = f.list;
    panel.setStatus(QStringLiteral("Adding 2 files…"));
    CHECK(find<QLabel>(&panel, "mediaPoolStatus")->isVisible());
    panel.setStatus(QString());
    CHECK(!find<QLabel>(&panel, "mediaPoolStatus")->isVisible());

    if (const QByteArray shot = qgetenv("ORBIS_MEDIA_SHOT"); !shot.isEmpty())
        panel.grab().save(QString::fromLocal8Bit(shot));

    // Empty: the hint is painted, nothing crashes.
    pool.clear();
    CHECK(list->topLevelItemCount() == 0);
    list->viewport()->repaint();
}

void testMediaTab()
{
    MediaTabFixture f;
    testMediaTabRows(f);
    testMediaTabFolders(f);
    testMediaTabInUse(f);
    testMediaTabFileActions(f);
    testMediaTabShortcuts(f);
    testMediaTabLocate(f);
    testMediaTabDragOut(f);
    testMediaTabAddToTimeline(f);
    testMediaTabRemove(f);
    testMediaTabDrops(f);
    testMediaTabThumbnails(f);
    testMediaTabMode(f);
    testMediaTabStatusAndEmpty(f);
}

// The grid view and the views' Ctrl + wheel zoom: the same files flat, the
// same selection, drops, drags, preview and keys as the list; zoomed rows
// and cells grow, and thumbnails are read again at a bigger size once the
// wheel settles.
void testMediaGridAndZoom()
{
    QTemporaryDir tmp;
    const QString a = tmp.path() + QStringLiteral("/DCIM");
    const QString b = tmp.path() + QStringLiteral("/Music");
    QDir().mkpath(a);
    QDir().mkpath(b);
    const QString clip = a + QStringLiteral("/VID_1.insv");
    const QString phone = a + QStringLiteral("/phone.mp4");
    const QString song = b + QStringLiteral("/song.mp3");
    const QString gone = b + QStringLiteral("/gone.wav");
    for (const QString &f : {clip, phone, song})
        writeFile(f);

    MediaPool pool;
    pool.add({clip, MediaItem::Kind::Clip360, 42000, 2880, 2880, 29.97});
    pool.add({phone, MediaItem::Kind::Video, 9000, 1080, 1920, 30.0});
    pool.add({song, MediaItem::Kind::Audio, 185000});
    pool.add({gone, MediaItem::Kind::Audio, 1000});

    MediaPoolPanel panel(&pool);
    panel.resize(400, 500);
    panel.show();
    MediaPoolList *list = panel.list();
    MediaPoolGrid *grid = panel.grid();
    CHECK(grid && grid->objectName() == QStringLiteral("mediaPoolGrid"));
    auto *viewList = find<QToolButton>(&panel, "mediaViewListButton");
    auto *viewGrid = find<QToolButton>(&panel, "mediaViewGridButton");
    if (!grid || !viewList || !viewGrid)
        return;
    CHECK(viewList->isChecked() && !viewGrid->isChecked());
    CHECK(panel.viewMode() == MediaPoolPanel::ViewMode::List);
    // Every file, no folder rows, in the list's folder-then-name order.
    CHECK(grid->count() == 4);
    CHECK(grid->item(0)->data(MediaPoolPanel::PathRole).toString() == phone);
    CHECK(grid->item(3)->data(MediaPoolPanel::PathRole).toString() == song);
    QListWidgetItem *goneCell = nullptr;
    for (int i = 0; i < grid->count(); ++i)
        if (grid->item(i)->data(MediaPoolPanel::PathRole).toString() == gone)
            goneCell = grid->item(i);
    CHECK(goneCell && goneCell->data(MediaPoolPanel::MissingRole).toBool());
    CHECK(goneCell && !(goneCell->flags() & Qt::ItemIsDragEnabled));

    // To the grid and back: the selection carries over.
    panel.selectPaths({clip, phone});
    viewGrid->click();
    CHECK(panel.viewMode() == MediaPoolPanel::ViewMode::Grid);
    CHECK(!list->isVisible() && grid->isVisible());
    CHECK(panel.selectedPaths() == (QStringList{phone, clip}));
    CHECK(viewGrid->isChecked() && !viewList->isChecked());

    // A double-click or Return on a missing file asks to locate it, on
    // another file adds it; a plain click only selects, even here, where Qt
    // reports one click as an activation. Clicks on the name, below the
    // picture (the picture is the play button).
    const auto cellOf = [grid](const QString &path) -> QListWidgetItem * {
        for (int i = 0; i < grid->count(); ++i)
            if (grid->item(i)->data(MediaPoolPanel::PathRole).toString() == path)
                return grid->item(i);
        return nullptr;
    };
    const auto nameAt = [grid](QListWidgetItem *cell) {
        grid->scrollToItem(cell);
        const QRect r = grid->visualItemRect(cell);
        return QPoint(r.center().x(), r.bottom() - 8);
    };
    QSignalSpy locateSpy(&panel, &MediaPoolPanel::locateRequested);
    QSignalSpy addSpy(&panel, &MediaPoolPanel::addToTimelineRequested);
    QListWidgetItem *clipCell = cellOf(clip);
    CHECK(clipCell);
    if (goneCell && clipCell) {
        CHECK(!grid->thumbRect(grid->visualItemRect(clipCell)).contains(nameAt(clipCell)));
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, nameAt(goneCell));
        CHECK(grid->currentItem() == goneCell);
        CHECK(locateSpy.isEmpty());
        // 10 ms apart, or QTest spaces them 500 ms and they are two clicks.
        QTest::mouseDClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, nameAt(goneCell), 10);
        CHECK(locateSpy.size() == 1 && locateSpy.first().first().toString() == gone);
        QTest::keyClick(grid, Qt::Key_Return);
        CHECK(locateSpy.size() == 2);
        CHECK(addSpy.isEmpty());

        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, nameAt(clipCell));
        CHECK(grid->currentItem() == clipCell);
        CHECK(panel.selectedPaths() == QStringList{clip});
        CHECK(addSpy.isEmpty());
        QTest::mouseDClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, nameAt(clipCell), 10);
        CHECK(addSpy.size() == 1 && addSpy.first().first().toStringList() == QStringList{clip});
        QTest::keyClick(grid, Qt::Key_Enter, Qt::KeypadModifier);
        CHECK(addSpy.size() == 2);
        CHECK(locateSpy.size() == 2);
    }
    panel.selectPaths({clip, phone}); // as the section above left them

    // Drag out: the files as URLs, the missing one left out.
    {
        const QMimeData *mime = grid->model()->mimeData(grid->selectionModel()->selectedIndexes());
        const QList<QUrl> urls = mime ? mime->urls() : QList<QUrl>{};
        CHECK(urls.size() == 2 && urls.contains(QUrl::fromLocalFile(phone)) &&
              urls.contains(QUrl::fromLocalFile(clip)));
        delete mime;
    }

    // A drop from outside reports its files.
    QSignalSpy dropSpy(&panel, &MediaPoolPanel::filesDropped);
    {
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(tmp.path() + QStringLiteral("/DCIM"))});
        const QPoint at = grid->viewport()->rect().center();
        QDragEnterEvent enter(testdrag::pos(at), Qt::CopyAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);
        QApplication::sendEvent(grid->viewport(), &enter);
        QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(grid->viewport(), &drop);
        CHECK(dropSpy.size() == 1 && dropSpy.first().first().toStringList() == QStringList{a});
    }

    // The play button on a cell's picture, and Space on the current one.
    QSignalSpy previewSpy(&panel, &MediaPoolPanel::previewRequested);
    if (clipCell) {
        grid->scrollToItem(clipCell);
        const QRect r = grid->visualItemRect(clipCell);
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier,
                          grid->thumbRect(r).center());
        CHECK(previewSpy.size() == 1 && previewSpy.first().first().toString() == clip);
        QTest::keyClick(grid, Qt::Key_Space);
        CHECK(previewSpy.size() == 2);
    }

    // Remove with the action (the context menu's Delete) from the grid.
    auto *remove = find<QAction>(&panel, "mediaRemoveAction");
    if (remove) {
        panel.selectPaths({phone});
        CHECK(remove->isEnabled());
        remove->trigger();
        CHECK(!pool.contains(phone));
        CHECK(grid->count() == 3);
    }

    // Back to the list: the removal and the selection follow.
    viewList->click();
    CHECK(panel.viewMode() == MediaPoolPanel::ViewMode::List);
    CHECK(list->isVisible() && !grid->isVisible());
    CHECK(rows(list) ==
          (QStringList{QStringLiteral("DCIM/VID_1.insv"), QStringLiteral("Music/gone.wav"),
                       QStringLiteral("Music/song.mp3")}));
    CHECK(panel.selectedPaths().isEmpty());
    panel.selectPaths({clip});
    CHECK(panel.selectedPaths() == QStringList{clip});

    // Ctrl + wheel: bigger rows and cells at once, the scale signals at each
    // notch, but the pictures read again only once the wheel settles, and
    // only when the views want them bigger than they were read (the
    // request size is the bigger view's -- the grid's).
    int asked = 0;
    QSize askedSize;
    QMutex askedMx;
    panel.setThumbnailProvider([&](const MediaItem &m, const QSize &size) {
        if (m.kind == MediaItem::Kind::Audio)
            return QImage();
        QMutexLocker lock(&askedMx);
        ++asked;
        askedSize = size;
        QImage img(size, QImage::Format_RGB32);
        img.fill(Qt::red);
        return img;
    });
    const auto askedNow = [&] {
        QMutexLocker lock(&askedMx);
        return asked;
    };
    const auto clipPicture = [&] {
        const QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"));
        return r ? r->data(0, MediaPoolPanel::ThumbnailRole).value<QImage>() : QImage();
    };
    CHECK(QTest::qWaitFor([&] { return !clipPicture().isNull(); }, 5000));
    CHECK(clipPicture().width() == 160);
    const auto wheel = [](QAbstractItemView *view, int notches) {
        QWheelEvent e(QPointF(10, 10), QPointF(10, 10), QPoint(), QPoint(0, 120 * notches),
                      Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(view->viewport(), &e);
    };
    // The only file with a picture: phone.mp4 is gone, the rest is audio.
    const int pictured = 1;

    // The list: bigger rows, still smaller pictures than the grid's, so
    // nothing is read again.
    const int rowH = list->visualItemRect(row(list, QStringLiteral("VID_1.insv"))).height();
    int askedBefore = askedNow();
    QSignalSpy listScaleSpy(&panel, &MediaPoolPanel::listScaleChanged);
    wheel(list, 1);
    CHECK(list->thumbScale() > 1.0);
    CHECK(listScaleSpy.size() == 1);
    CHECK(QTest::qWaitFor(
        [&] {
            const QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"));
            return r && list->visualItemRect(r).height() > rowH;
        },
        2000));
    QTest::qWait(500);
    CHECK(askedNow() == askedBefore);

    // The grid, three notches in a row: bigger cells, gridScaleChanged at
    // each, and each picture read once, at the last size.
    viewGrid->click();
    const int cellH = grid->visualItemRect(grid->item(0)).height();
    QSignalSpy gridScaleSpy(&panel, &MediaPoolPanel::gridScaleChanged);
    for (int i = 0; i < 3; ++i)
        wheel(grid, 1);
    CHECK(grid->thumbScale() > 1.5);
    CHECK(gridScaleSpy.size() == 3);
    CHECK(QTest::qWaitFor([&] { return grid->visualItemRect(grid->item(0)).height() > cellH; },
                          2000));
    const int wantW = int(160 * grid->thumbScale() + 0.5);
    CHECK(QTest::qWaitFor([&] { return clipPicture().width() == wantW; }, 5000));
    QTest::qWait(500);
    CHECK(askedNow() == askedBefore + pictured);
    {
        QMutexLocker lock(&askedMx);
        CHECK(askedSize.width() == wantW);
    }
    QListWidgetItem *cell = cellOf(clip);
    CHECK(cell && cell->data(MediaPoolPanel::ThumbnailRole).value<QImage>().width() == wantW);

    // Smaller again: the bigger pictures stay, drawn smaller; nothing read.
    askedBefore = askedNow();
    wheel(grid, -2);
    CHECK(gridScaleSpy.size() == 4);
    QTest::qWait(500);
    CHECK(askedNow() == askedBefore);
    CHECK(clipPicture().width() == wantW);

    if (const QByteArray shot = qgetenv("ORBIS_MEDIA_GRID_SHOT"); !shot.isEmpty())
        panel.grab().save(QString::fromLocal8Bit(shot));
}

// A camera's backup sound file (<clip stem>_backup.wav beside the clip) is
// hidden until the header's mic button shows it; one the timeline uses is
// always shown. A wav with no clip beside it isn't a backup file.
void testBackupAudio()
{
    QTemporaryDir tmp;
    const QString dcim = tmp.path() + QStringLiteral("/DCIM");
    const QString other = tmp.path() + QStringLiteral("/Other");
    QDir().mkpath(dcim);
    QDir().mkpath(other);
    const QString clip = dcim + QStringLiteral("/VID_1.insv");
    const QString backup = dcim + QStringLiteral("/VID_1_backup.wav");
    const QString lone = dcim + QStringLiteral("/lone_backup.wav"); // no lone.* video
    const QString orphan = other + QStringLiteral("/VID_9_backup.wav");
    for (const QString &f : {clip, backup, lone, orphan, other + QStringLiteral("/VID_9.mp4")})
        writeFile(f);

    CHECK(media::isBackupAudio(backup));
    CHECK(media::isBackupAudio(orphan)); // its clip isn't in the pool, is on the disk
    CHECK(!media::isBackupAudio(lone));
    CHECK(!media::isBackupAudio(clip));
    CHECK(!media::isBackupAudio(dcim + QStringLiteral("/VID_1_backup.mp3")));

    MediaPool pool;
    pool.add({clip, MediaItem::Kind::Clip360, 42000, 2880, 2880, 29.97});
    pool.add({backup, MediaItem::Kind::Audio, 42000});
    pool.add({lone, MediaItem::Kind::Audio, 1000});
    pool.add({orphan, MediaItem::Kind::Audio, 5000});

    MediaPoolPanel panel(&pool);
    panel.resize(300, 400);
    panel.show();
    MediaPoolList *list = panel.list();
    MediaPoolGrid *grid = panel.grid();
    auto *toggle = find<QToolButton>(&panel, "mediaBackupAudioButton");
    if (!toggle)
        return;
    CHECK(!panel.backupAudioShown());
    CHECK(!toggle->isChecked());

    // Hidden: DCIM keeps its clip and the plain wav, Other vanishes whole.
    CHECK(rows(list) ==
          (QStringList{QStringLiteral("DCIM/lone_backup.wav"), QStringLiteral("DCIM/VID_1.insv")}));
    CHECK(list->topLevelItem(0)->data(0, MediaPoolPanel::CountRole).toInt() == 2);
    CHECK(grid->count() == 2);

    // On the timeline, the backup file shows and is marked -- in the list
    // and the grid alike -- and hides again when the timeline drops it.
    panel.setInUse({backup});
    CHECK(rows(list) ==
          (QStringList{QStringLiteral("DCIM/lone_backup.wav"), QStringLiteral("DCIM/VID_1.insv"),
                       QStringLiteral("DCIM/VID_1_backup.wav")}));
    CHECK(
        row(list, QStringLiteral("VID_1_backup.wav"))->data(0, MediaPoolPanel::InUseRole).toBool());
    CHECK(grid->count() == 3);
    panel.setInUse({});
    CHECK(!row(list, QStringLiteral("VID_1_backup.wav")));
    CHECK(grid->count() == 2);

    // The button shows every backup file; toggled off, they go again.
    QSignalSpy shownSpy(&panel, &MediaPoolPanel::backupAudioShownChanged);
    toggle->click();
    CHECK(panel.backupAudioShown());
    CHECK(shownSpy.size() == 1 && shownSpy.first().first().toBool() == true);
    CHECK(rows(list) ==
          (QStringList{QStringLiteral("DCIM/lone_backup.wav"), QStringLiteral("DCIM/VID_1.insv"),
                       QStringLiteral("DCIM/VID_1_backup.wav"),
                       QStringLiteral("Other/VID_9_backup.wav")}));
    CHECK(grid->count() == 4);
    toggle->click();
    CHECK(!panel.backupAudioShown());
    CHECK(grid->count() == 2);
}

void testKinds()
{
    CHECK(media::kindForPath(QStringLiteral("/a/VID.INSV")) == MediaItem::Kind::Clip360);
    // A GoPro MAX take: the .360, not its .LRV proxy or .THM preview.
    CHECK(media::kindForPath(QStringLiteral("GS012267.360")) == MediaItem::Kind::Clip360);
    CHECK(!media::kindForPath(QStringLiteral("GS012267.LRV")));
    CHECK(!media::kindForPath(QStringLiteral("GS012267.THM")));
    CHECK(media::kindForPath(QStringLiteral("x.mov")) == MediaItem::Kind::Video);
    CHECK(media::kindForPath(QStringLiteral("x.opus")) == MediaItem::Kind::Audio);
    CHECK(!media::kindForPath(QStringLiteral("LRV_1.lrv")));
    CHECK(!media::kindForPath(QStringLiteral("x.orp")));
    // A file dialog's patterns name both cases: its matching is case-sensitive.
    CHECK(media::fileGlobs({QStringLiteral("mp4"), QStringLiteral("insv")}) ==
          QStringLiteral("*.mp4 *.MP4 *.insv *.INSV"));

    QTemporaryDir tmp;
    for (const char *name : {"b.mp4", "a.insv", "a.lrv", "c.txt", "d.wav"})
        writeFile(tmp.path() + QLatin1Char('/') + QLatin1String(name));
    QDir().mkpath(tmp.path() + QStringLiteral("/sub.mp4"));
    const QStringList files = media::filesInFolder(tmp.path());
    CHECK(files == (QStringList{tmp.path() + QStringLiteral("/a.insv"),
                                tmp.path() + QStringLiteral("/b.mp4"),
                                tmp.path() + QStringLiteral("/d.wav")}));
}

// Thumbnails kept on disk: made once, read back by a new cache (a reopened
// project), made again when the file changes; audio never asks.
void testThumbnailCache()
{
    QTemporaryDir tmp;
    const QString video = tmp.path() + QStringLiteral("/ride.mp4");
    writeFile(video);
    MediaItem item;
    item.path = video;
    item.kind = MediaItem::Kind::Video;
    const QSize size(80, 45);
    int made = 0;
    const ThumbnailCache::Provider make = [&made](const MediaItem &, const QSize &s) {
        ++made;
        QImage img(s, QImage::Format_RGB32);
        img.fill(Qt::red);
        return img;
    };

    ThumbnailCache cache;
    cache.setDirectory(tmp.path() + QStringLiteral("/cache"));
    CHECK(cache.get(item, size, make).size() == size);
    CHECK(made == 1);
    CHECK(QFileInfo::exists(cache.diskPath(video, size)));
    CHECK(
        cache.diskPath(video, size).startsWith(tmp.path() + QStringLiteral("/cache/thumbnails/")));

    ThumbnailCache reopened;
    reopened.setDirectory(tmp.path() + QStringLiteral("/cache"));
    const QImage again = reopened.get(item, size, make);
    CHECK(made == 1);
    CHECK(again.size() == size && again.pixelColor(10, 10) == QColor(Qt::red));

    // Another size is another picture.
    reopened.get(item, QSize(160, 90), make);
    CHECK(made == 2);

    // The file changed: made again.
    QFile f(video);
    if (f.open(QIODevice::ReadWrite)) {
        f.setFileTime(QDateTime::currentDateTime().addSecs(60), QFileDevice::FileModificationTime);
        f.close();
    }
    reopened.get(item, size, make);
    CHECK(made == 3);

    // Nothing made (a file that can't be read) isn't kept; audio isn't asked.
    const ThumbnailCache::Provider none = [&made](const MediaItem &, const QSize &) {
        ++made;
        return QImage();
    };
    MediaItem other = item;
    other.path = tmp.path() + QStringLiteral("/broken.mp4");
    writeFile(other.path);
    CHECK(reopened.get(other, size, none).isNull());
    CHECK(!QFileInfo::exists(reopened.diskPath(other.path, size)));
    MediaItem audio = item;
    audio.kind = MediaItem::Kind::Audio;
    const int before = made;
    CHECK(reopened.get(audio, size, make).isNull());
    CHECK(made == before);
}

// The desktop setting, as Qt sees it.
class SingleClickDesktop : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;

    int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr,
                  QStyleHintReturn *returnData = nullptr) const override
    {
        if (hint == SH_ItemView_ActivateItemOnSingleClick)
            return 1;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

// A file replaced in place (forgetFiles): the picture and mode read from it
// before are of the old file, and don't take the new ones' place, whichever
// comes in last. The stand-in providers answer "old" for the first read and
// "new" after; `hold` keeps the old picture's or mode's read back until the
// new one is in (one at a time: the panel reads on two threads).
void testReplacedFile()
{
    enum class Hold {
        Nothing,
        Picture,
        Mode
    };
    for (const Hold hold : {Hold::Picture, Hold::Mode, Hold::Nothing}) {
        QTemporaryDir tmp;
        const QString clip = tmp.path() + QStringLiteral("/VID_1.insv");
        writeFile(clip);
        MediaPool pool;
        pool.add({clip, MediaItem::Kind::Clip360, 61000, 3840, 3840, 29.97});
        MediaPoolPanel panel(&pool);
        auto *list = find<MediaPoolList>(&panel, "mediaPoolList");
        if (!list)
            return;

        struct Gate {
            std::mutex mx;
            std::condition_variable cv;
            bool open = false;
            int pictures = 0, modes = 0;
        };
        auto gate = std::make_shared<Gate>();
        const auto first = [gate](int &calls, bool held) {
            std::unique_lock lock(gate->mx);
            const bool old = calls++ == 0;
            if (old && held)
                gate->cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate->open; });
            return old;
        };
        panel.setThumbnailProvider([gate, first, hold](const MediaItem &, const QSize &size) {
            QImage img(size, QImage::Format_RGB32);
            img.fill(first(gate->pictures, hold == Hold::Picture) ? Qt::red : Qt::blue);
            return img;
        });
        panel.setModeProvider([gate, first, hold](const MediaItem &) {
            return first(gate->modes, hold == Hold::Mode) ? QStringLiteral("Old")
                                                          : QStringLiteral("New");
        });
        const auto picture = [&] {
            const QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"));
            const QImage img =
                r ? r->data(0, MediaPoolPanel::ThumbnailRole).value<QImage>() : QImage();
            return img.isNull() ? QColor() : img.pixelColor(0, 0);
        };
        const auto mode = [&] {
            const QTreeWidgetItem *r = row(list, QStringLiteral("VID_1.insv"));
            return r ? r->data(0, MediaPoolPanel::FormatRole).toString() : QString();
        };
        // Both old reads started (held, or done with their results queued).
        CHECK(QTest::qWaitFor(
            [&] {
                std::lock_guard lock(gate->mx);
                return gate->pictures == 1 && gate->modes == 1;
            },
            5000));
        if (hold == Hold::Nothing)
            QThread::msleep(100); // their results posted, not yet delivered
        panel.forgetFiles({clip});
        CHECK(QTest::qWaitFor(
            [&] { return picture() == QColor(Qt::blue) && mode().startsWith("New"); }, 5000));
        {
            std::lock_guard lock(gate->mx);
            gate->open = true;
        }
        gate->cv.notify_all();
        QTest::qWait(200);
        CHECK(picture() == QColor(Qt::blue));
        CHECK(mode().startsWith(QLatin1String("New")));
    }
}

} // namespace

// A 360 video's clips (MediaClip): rows under it in the list, cells after it
// in the grid, folded by the fold button; a click opens one, a double-click
// adds it, a drag carries its id; a video with clips can't be removed.
void testMediaClipRows()
{
    QTemporaryDir tmp;
    const QString clip = tmp.path() + QStringLiteral("/VID_1.insv");
    const QString phone = tmp.path() + QStringLiteral("/phone.mp4");
    for (const QString &f : {clip, phone})
        writeFile(f);
    MediaPool pool;
    pool.add({clip, MediaItem::Kind::Clip360, 42000, 2880, 2880, 30.0});
    pool.add({phone, MediaItem::Kind::Video, 9000, 1080, 1920, 30.0});
    ClipItem c;
    c.sourcePath = clip;
    c.sourceDurationMs = 42000;
    c.fps = 30.0;
    c.resetEditsToFullSource();
    c.setTrimIn(5000);
    c.setTrimOut(9000);
    const int late = pool.addClip(c);
    c.setTrimIn(1000);
    c.setTrimOut(3000);
    c.upsertReframeKey(1500, {0.5f, 0.0f, 0.0f, 1.0f});
    const int early = pool.addClip(c);

    MediaPoolPanel panel(&pool);
    panel.resize(400, 500);
    panel.show();
    MediaPoolList *list = panel.list();
    MediaPoolGrid *grid = panel.grid();
    QTreeWidgetItem *video = row(list, QStringLiteral("VID_1.insv"));
    CHECK(video && video->childCount() == 2 && video->isExpanded());
    if (!video || video->childCount() != 2)
        return;
    CHECK(video->data(0, MediaPoolPanel::ClipCountRole).toInt() == 2);
    CHECK(
        video->data(0, MediaPoolPanel::DetailsRole).toString().endsWith(QStringLiteral("2 clips")));
    // By their in: the early one first, its name and where it is.
    QTreeWidgetItem *first = video->child(0);
    CHECK(first->data(0, MediaPoolPanel::ClipIdRole).toInt() == early);
    CHECK(first->text(0) == QStringLiteral("video 2"));
    CHECK(video->child(1)
              ->data(0, MediaPoolPanel::DetailsRole)
              .toString()
              .contains(QStringLiteral("no keyframes")));
    CHECK(!first->data(0, MediaPoolPanel::DetailsRole)
               .toString()
               .contains(QStringLiteral("no keyframes")));
    // Files only in selectedPaths; the clips in selectedClipIds.
    first->setSelected(true);
    CHECK(panel.selectedPaths().isEmpty() && panel.selectedClipIds() == QList<int>{early});

    // Clicked: opened; double-clicked: added; dragged: its id.
    QSignalSpy opened(&panel, &MediaPoolPanel::clipOpenRequested);
    QSignalSpy added(&panel, &MediaPoolPanel::clipsAddRequested);
    const QRect firstRect = list->visualItemRect(first);
    QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, firstRect.center());
    CHECK(opened.size() == 1 && opened.at(0).at(0).toInt() == early);
    QTest::mouseDClick(list->viewport(), Qt::LeftButton, {}, firstRect.center());
    CHECK(!added.isEmpty() && added.last().at(0).value<QList<int>>() == QList<int>{early});
    QMimeData *mime = list->model()->mimeData({list->indexFromItem(first)});
    CHECK(mime &&
          mime->data(QString::fromLatin1(media::kClipMimeType)) == QByteArray::number(early));
    delete mime;

    // The fold button folds them away, and back.
    QTest::mouseClick(list->viewport(), Qt::LeftButton, {},
                      MediaPoolList::foldRect(list->visualItemRect(video)).center());
    CHECK(panel.isFolded(clip) && !video->isExpanded());
    // Folded in the grid too: the video's cell counts them, its clips hidden.
    panel.setViewMode(MediaPoolPanel::ViewMode::Grid);
    int clipCells = 0, hidden = 0;
    QListWidgetItem *videoCell = nullptr;
    for (int i = 0; i < grid->count(); ++i) {
        QListWidgetItem *item = grid->item(i);
        if (item->data(MediaPoolPanel::ClipIdRole).toInt() > 0) {
            ++clipCells;
            hidden += item->isHidden();
        } else if (item->data(MediaPoolPanel::PathRole).toString() == clip) {
            videoCell = item;
        }
    }
    CHECK(clipCells == 2 && hidden == 2);
    CHECK(videoCell && videoCell->data(MediaPoolPanel::ClipCountRole).toInt() == 2 &&
          !videoCell->data(MediaPoolPanel::FoldOpenRole).toBool());
    if (videoCell) {
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, {},
                          grid->foldRect(grid->visualItemRect(videoCell)).center());
        CHECK(!panel.isFolded(clip) && videoCell->data(MediaPoolPanel::FoldOpenRole).toBool());
    }
    hidden = 0;
    for (int i = 0; i < grid->count(); ++i)
        hidden += grid->item(i)->isHidden();
    CHECK(hidden == 0);
    // A rebuild keeps the fold.
    panel.setFolded(clip, true);
    pool.renameClip(late, QStringLiteral("ride"));
    video = row(list, QStringLiteral("VID_1.insv"));
    CHECK(video && !video->isExpanded() && panel.isFolded(clip));

    // An edit changes its own row only: the rest of the list isn't made again.
    QTreeWidgetItem *lateRow = nullptr;
    for (int i = 0; i < video->childCount(); ++i)
        if (video->child(i)->data(0, MediaPoolPanel::ClipIdRole).toInt() == late)
            lateRow = video->child(i);
    CHECK(lateRow);
    if (!lateRow)
        return;
    const QString before = lateRow->data(0, MediaPoolPanel::DetailsRole).toString();
    ClipItem longer = pool.clip(late)->clip;
    longer.setTrimOut(20000);
    pool.setClip(late, longer, {});
    CHECK(row(list, QStringLiteral("VID_1.insv")) == video);
    CHECK(lateRow->data(0, MediaPoolPanel::DetailsRole).toString() != before);

    // The selected clips stay selected through a rebuild. Delete takes them
    // out, and only them.
    panel.setFolded(clip, false);
    panel.setViewMode(MediaPoolPanel::ViewMode::List);
    lateRow->setSelected(true);
    const int extra = pool.duplicateClip(late);
    CHECK(panel.selectedClipIds() == QList<int>{late});
    pool.removeClip(extra);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Delete);
    CHECK(!pool.clip(late) && pool.clip(early) && pool.contains(clip));

    // The video with clips stays; its remove action says why.
    panel.setViewMode(MediaPoolPanel::ViewMode::List);
    panel.selectPaths({clip});
    auto *remove = find<QAction>(&panel, "mediaRemoveAction");
    CHECK(remove && !remove->isEnabled());
    pool.removeClip(early);
    panel.selectPaths({clip});
    CHECK(remove && remove->isEnabled());
    video = row(list, QStringLiteral("VID_1.insv"));
    CHECK(video && video->childCount() == 0 &&
          video->data(0, MediaPoolPanel::ClipCountRole).toInt() == 0);
}

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    // KDE's "single-click to open files and folders": the hint every item view
    // reads, and what turns a click in the media list into an activation.
    QApplication::setStyle(new SingleClickDesktop(QApplication::style()));
    theme::apply(app, theme::themes().first());
    testKinds();
    testBackupAudio();
    testThumbnailCache();
    testSidebar();
    testSidebarResize();
    testMediaTab();
    testMediaGridAndZoom();
    testReplacedFile();
    testMediaClipRows();
    if (g_failures == 0)
        std::printf("media_pool_test: all checks passed\n");
    else
        std::printf("media_pool_test: %d check(s) FAILED\n", g_failures);
    return g_failures;
}
