// MainWindow's Colour tab: the clip's grade into the panel and the viewport,
// copy / paste between clips, and its LUT -- loading a .cube (or one out of
// the camera maker's zip) or picking one the app ships, either copied into the
// project's luts/ folder (projectfolder::importLut / importLutFromZip).

#include "MainWindow.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QMessageBox>

#include "TimelineWidget.h"
#include "panels/ColourPanel.h"
#include "../core/ClipItem.h"
#include "../core/ColorLut.h"
#include "../core/DataPaths.h"
#include "../core/MediaPool.h"
#include "../core/Project.h"
#include "../core/ProjectFolder.h"
#include "../core/Timeline.h"
#include "../render/EquirectViewportWindow.h"

void MainWindow::connectColour()
{
    // Colour panel: an edit writes the grade onto the clip under the playhead;
    // clipColorChanged pushes it straight into the viewport if it's the
    // clip currently showing -- no re-stitch, applied at reprojection time.
    connect(m_colourPanel, &ColourPanel::gradeEdited, this, [this](ColorGrade g) {
        if (editingSourceSettings()) { // the file previewed's own
            if (lutIntoProject(g))
                setSourceGrade(g);
            else
                syncColourPanel();
            return;
        }
        const int id = editClipId();
        if (!id)
            return;
        // A LUT the app ships goes into the project like a loaded one, so the
        // project doesn't depend on where the app is installed.
        if (!lutIntoProject(g)) {
            syncColourPanel();
            return;
        }
        editTimeline()->setClipColor(id, g);
    });
    // Copy / paste a grade between clips: the panel's buttons act on its clip,
    // the timeline's right-click menu on the clicked one (or every clip --
    // one undo step, the edits land in one burst).
    const auto copyGrade = [this](int clipId) {
        const ClipItem *c = editTimeline()->clipById(clipId);
        if (!c)
            return;
        m_copiedGrade = c->color;
        m_colourPanel->setCanPaste(true);
        m_timelineWidget->setCanPasteGrade(true);
    };
    // The grade may come from another project (it's kept across opening
    // one): its LUT is copied into this one first.
    const auto pasteGrade = [this](int clipId) {
        if (m_copiedGrade && clipId && lutIntoProject(*m_copiedGrade))
            editTimeline()->setClipColor(clipId, *m_copiedGrade);
    };
    // The panel's buttons act on what it shows: a file previewed, too.
    connect(m_colourPanel, &ColourPanel::copyRequested, this, [this, copyGrade] {
        if (!editingSourceSettings())
            return copyGrade(editClipId());
        m_copiedGrade = m_sourceClip->color;
        m_colourPanel->setCanPaste(true);
        m_timelineWidget->setCanPasteGrade(true);
    });
    connect(m_colourPanel, &ColourPanel::pasteRequested, this, [this, pasteGrade] {
        if (!editingSourceSettings())
            return pasteGrade(editClipId());
        if (ColorGrade g = m_copiedGrade.value_or(ColorGrade{}); m_copiedGrade && lutIntoProject(g))
            setSourceGrade(g);
    });
    connect(m_timelineWidget, &TimelineWidget::gradeCopyRequested, this, copyGrade);
    connect(m_timelineWidget, &TimelineWidget::gradePasteRequested, this, pasteGrade);
    connect(m_timelineWidget, &TimelineWidget::gradePasteAllRequested, this, [this] {
        if (!m_copiedGrade || !lutIntoProject(*m_copiedGrade))
            return;
        for (int i = 0; i < m_timeline->count(); ++i)
            m_timeline->setClipColor(m_timeline->clipAt(i).id, *m_copiedGrade);
    });
    for (Timeline *t : {m_timeline, m_clipTimeline})
        connect(t, &Timeline::clipColorChanged, this, [this, t](int id) {
            const ClipItem *c = t->clipById(id);
            if (c && c->flat)
                pushInsetsToController(); // its picture is a layer, graded there
            // On screen; a file previewed shows its own grade instead.
            if (c && id == playheadClipId() && t == editTimeline() &&
                (!previewing() || clipSelected()))
                applyColorGrade(*c);
            if (id == editClipId() && !editingSourceSettings()) // in the panel
                syncColourPanel();
        });
    connect(m_colourPanel, &ColourPanel::loadLutRequested, this, &MainWindow::loadLut);
}

void MainWindow::applyColorGrade(const ClipItem &clip)
{
    // The frames' copy first, so that a frame read from it before now
    // doesn't bring the old grade back after this one (FrameViewCache).
    updateFrameViews();
    const color::Grade g = clip.renderGrade();
    m_viewport->SetColorGrade(&g, m_frameViews.version());
}

QString MainWindow::shippedLutsDir()
{
    return QFileInfo(QString::fromStdString(core::paths::lutsDir())).absoluteFilePath();
}

QStringList MainWindow::availableLuts(const QString &hdrFormat) const
{
    const auto cubes = [](const QString &dir) {
        return QDir(dir).entryInfoList({QStringLiteral("*.cube"), QStringLiteral("*.CUBE")},
                                       QDir::Files, QDir::Name | QDir::IgnoreCase);
    };
    QStringList luts;
    QStringList names; // file names, to leave out a shipped LUT the project has a copy of
    const QString dir = projectfolder::lutsDir(m_project->filePath());
    if (!dir.isEmpty()) {
        for (const QFileInfo &f : cubes(dir)) {
            luts << f.absoluteFilePath();
            names << f.fileName();
        }
    }
    const auto add = [&](const QString &lut) {
        if (!lut.isEmpty() && !luts.contains(lut)) {
            luts << lut;
            names << QFileInfo(lut).fileName();
        }
    };
    for (int i = 0; i < m_timeline->count(); ++i)
        add(m_timeline->clipAt(i).color.lut);
    for (const MediaItem &m : m_project->mediaPool()->items()) // the videos' own
        if (m.settings)
            add(m.settings->color.lut);
    for (const MediaClip &c : m_project->mediaPool()->clips())
        add(c.clip.color.lut);
    // A shipped LUT converts one HDR format ("HLG to Rec.709.cube"): offered
    // only for a clip in that format, where it's the right one -- on any
    // other picture it's wrong.
    if (!hdrFormat.isEmpty())
        for (const QFileInfo &f : cubes(shippedLutsDir()))
            if (f.fileName().startsWith(hdrFormat + QStringLiteral(" to ")) &&
                !names.contains(f.fileName()))
                luts << f.absoluteFilePath();
    return luts;
}

void MainWindow::syncColourPanel()
{
    const ClipItem *c = settingsClip();
    if (!c) {
        m_colourPanel->setNoClip();
        return;
    }
    const ColorGrade &grade = c->color;
    const camera::MediaInfo *info = !c->mediaMissing ? mediaInfoFor(c->sourcePath) : nullptr;
    const QString hdr = info ? QString::fromStdString(info->hdrFormat) : QString();
    m_colourPanel->setLuts(availableLuts(hdr));
    m_colourPanel->setState(grade);
    QString problem;
    if (!grade.lut.isEmpty()) {
        std::string why;
        if (!color::cachedCube(grade.lut.toStdString(), &why))
            problem = tr("%1 isn't applied: %2.")
                          .arg(QFileInfo(grade.lut).fileName(), QString::fromStdString(why));
    }
    m_colourPanel->setLutProblem(problem);

    // Filmed in log or HDR and no LUT yet: point at the picker. A flat video
    // can be HDR too (phones film HLG); only camera clips name a log profile.
    QString wanted;
    if (grade.lut.isEmpty() && !c->mediaMissing) {
        const QString log = info ? QString::fromStdString(info->logProfile) : QString();
        if (!log.isEmpty())
            wanted = tr("This clip was filmed in %1, a log profile, so it looks flat and grey. "
                        "Load the LUT the camera maker publishes for %1 to give it normal "
                        "colours.")
                         .arg(log);
        else if (hdr == QLatin1String("HLG"))
            wanted = tr("This clip was filmed in HDR (HLG), so it looks dim and flat. Choose "
                        "\u201cHLG to Rec.709\u201d in the list to give it normal colours.");
        else if (!hdr.isEmpty())
            wanted = tr("This clip was filmed in HDR (%1), so it looks dim and flat. Load a "
                        "LUT that converts %1 to Rec.709 to give it normal colours.")
                         .arg(hdr);
    }
    m_colourPanel->setLutWanted(wanted);
}

bool MainWindow::lutIntoProject(ColorGrade &grade)
{
    // A loose or untitled project has no luts/ folder (importLut would hand
    // the file back as it is); saving one as a project folder copies them.
    const QString dir = projectfolder::lutsDir(m_project->filePath());
    if (grade.lut.isEmpty() || dir.isEmpty() ||
        QFileInfo(grade.lut).absolutePath() == QFileInfo(dir).absoluteFilePath())
        return true;
    QString error;
    const QString lut = projectfolder::importLut(m_project->filePath(), grade.lut, &error);
    if (lut.isEmpty()) {
        QMessageBox::warning(this, tr("Can't use this LUT"), error);
        return false;
    }
    grade.lut = lut;
    return true;
}

void MainWindow::loadLut()
{
    if (editingSourceSettings()) { // the file previewed's own
        const QString lut = pickLut(projectfolder::LutUse::Clip);
        if (lut.isEmpty() || !editingSourceSettings())
            return;
        ColorGrade g = m_sourceClip->color;
        g.lut = lut;
        setSourceGrade(g); // the panel follows (sourceSettingsChanged)
        return;
    }
    const int id = editClipId();
    if (!editTimeline()->clipById(id))
        return;
    const QString lut = pickLut(projectfolder::LutUse::Clip);
    const ClipItem *c = editTimeline()->clipById(id);
    if (lut.isEmpty() || !c)
        return;
    ColorGrade g = c->color;
    g.lut = lut;
    editTimeline()->setClipColor(id, g);
    syncColourPanel(); // the new LUT in the list
}

QString MainWindow::pickLut(projectfolder::LutUse use)
{
    const QString picked = QFileDialog::getOpenFileName(
        this, tr("Load LUT"), m_lastLutDir.isEmpty() ? QDir::homePath() : m_lastLutDir,
        tr("3D LUTs (%1);;All files (*)")
            .arg(media::fileGlobs({QStringLiteral("cube"), QStringLiteral("zip")})));
    if (picked.isEmpty())
        return {};
    m_lastLutDir = QFileInfo(picked).absolutePath();
    QString error;
    QString lut;
    if (QFileInfo(picked).suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) == 0) {
        // The maker's download as it is: pick the .cube out of it.
        lut = lutFromZip(picked, &error, use);
        if (lut.isEmpty() && error.isEmpty())
            return {}; // the choice was cancelled
    } else {
        std::string why;
        if (!color::loadCube(picked.toStdString(), &why)) {
            QMessageBox::warning(
                this, tr("Can't use this LUT"),
                tr("%1 can't be used as a LUT: %2.")
                    .arg(QFileInfo(picked).fileName(), QString::fromStdString(why)));
            return {};
        }
        lut = projectfolder::importLut(m_project->filePath(), picked, &error, use);
    }
    if (lut.isEmpty())
        QMessageBox::warning(this, tr("Can't use this LUT"), error);
    return lut;
}

QString MainWindow::lutFromZip(const QString &zipFile, QString *error, projectfolder::LutUse use)
{
    int preferred = 0;
    const QList<projectfolder::ZippedLut> luts =
        projectfolder::lutsInZip(zipFile, &preferred, error);
    if (luts.isEmpty())
        return {};
    QString entry = luts.first().entry;
    if (luts.size() > 1) {
        // Makers ship one per target (Rec.709, HDR) and grid size, or one per
        // lens: which one fits is the user's to say. Offered first: the
        // largest Rec.709 one.
        QStringList names;
        for (const projectfolder::ZippedLut &l : luts)
            names << l.name;
        for (int i = 0; i < luts.size(); ++i) {
            if (names.count(luts[i].name) > 1)
                names[i] = luts[i].entry; // the same name in two folders
        }
        bool ok = false;
        const QString name =
            QInputDialog::getItem(this, tr("Load LUT"),
                                  tr("%1 has %n LUTs. Which one?", nullptr, int(luts.size()))
                                      .arg(QFileInfo(zipFile).fileName()),
                                  names, preferred, false, &ok);
        if (!ok)
            return {};
        entry = luts[names.indexOf(name)].entry;
    }
    return projectfolder::importLutFromZip(m_project->filePath(), zipFile, entry, error, use);
}
