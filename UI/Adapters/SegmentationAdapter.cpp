#include "SegmentationAdapter.hpp"

#include "Backend/Segmentation/MergeToothSeg.hpp"
#include "Backend/Segmentation/PulpSegmentation.hpp"
#include "Backend/Segmentation/SegmentationProjectIO.hpp"

#include <QDir>
#include <QMetaObject>
#include <QScopedValueRollback>
#include <QStringList>
#include <QUrl>

#include <itkImageDuplicator.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

using namespace UI::Adapters;

namespace
{
    DentalInferenceJob::Image::Pointer CopyCt(const DentalInferenceJob::Image& image)
    {
        // VTK owns the source buffer. Only the detached copy may reach the I/O thread.
        auto copy = itk::ImageDuplicator<DentalInferenceJob::Image>::New();
        copy->SetInputImage(&image);
        copy->Update();
        DentalInferenceJob::Image::Pointer snapshot = copy->GetOutput();
        snapshot->DisconnectPipeline();
        return snapshot;
    }

    QString PulpSummary(
        const PulpCrops& crops, const std::vector<LabelMetaData>& labels, std::size_t layerCount
    )
    {
        auto summary = QString("Root canals in %1 of %2 teeth.").arg(layerCount).arg(crops.size());
        QStringList skipped;
        for (const auto& entry : crops)
        {
            const auto matches = [&entry](const auto& item) {
                return item.pulpForTooth == entry.first;
            };
            if (std::none_of(labels.begin(), labels.end(), matches))
            {
                skipped.append(QString::number(entry.first));
            }
        }
        if (!skipped.isEmpty())
        {
            summary += " Skipped classes " + skipped.join(", ") + ".";
        }
        return summary;
    }
}

struct SegmentationAdapter::DentalResult
{
    enum class Mode
    {
        Replace,
        MergeTeeth,
        SinglePulp
    };

    DentalSource source;
    DentalInferenceJob::Mask::Pointer mask;
    std::vector<LabelMetaData> labels;
    PulpCrops crops;
    Mode mode = Mode::Replace;
};

struct SegmentationAdapter::ProjectTask
{
    QUrl url;
    ProjectAction action;
    quint64 labelRevision;
    quint64 stateId = 0;
    DentalSource source;
    QByteArray seriesKey;
    DentalInferenceJob::Image::Pointer geometry;
    SegmentationProjectIO::Project project;
    SegmentationExport::Options options;
    SegmentationExport::Result output;
    std::atomic_bool cancelled{ false };
    QString error;
};

SegmentationAdapter::SegmentationAdapter() :
    manager_(std::make_shared<ManualSegmentationManager>()),
    dentalJob_(std::make_unique<DentalInferenceJob>())
{
    dentalJob_->progress = [this](QString message) {
        dentalStatus_ = std::move(message);
        emit dentalChanged();
    };
    dentalJob_->completed =
        [this](DentalInferenceJob::Mask::Pointer mask, QString error, bool cancelled) {
            onDentalCompleted(std::move(mask), std::move(error), cancelled);
        };
    connect(&labels_, &LabelListModel::labelsChanged, this, &SegmentationAdapter::SyncLabels);
    // A newer selection or a change to the label list supersedes a pending 3D click.
    connect(&labels_, &LabelListModel::activeItemChanged, this, [this] {
        ++pickRequest_;
    });
    connect(&labels_, &LabelListModel::activeLabelChanged, this, [this] {
        const auto label = labels_.activeLabel();
        if (!publishingLabels_)
        {
            Queue([this, label] {
                finishStrokes();
                manager_->metadata.activeLabel = static_cast<unsigned short>(label);
                manager_->UpdateLabelAppearance();
            });
        }
        if (label == 0)
        {
            setTool(0);
        }
    });
}

void SegmentationAdapter::onDentalCompleted(
    DentalInferenceJob::Mask::Pointer mask, QString error, bool cancelled
)
{
    if (cancelled || dentalCancelRequested_)
    {
        dentalStatus_ = "Cancelled";
        FinishDental();
        return;
    }
    if (!error.isEmpty() || !mask)
    {
        FinishDental(error.isEmpty() ? "No segmentation was produced." : error);
        return;
    }
    if (!mainScene_)
    {
        FinishDental("The CT view has been closed.");
        return;
    }

    DentalResult result;
    result.mask = std::move(mask);
    result.labels = dentalJob_->resultLabels();
    result.source = dentalSource_;
    if (dentalJob_->isToothSeg())
    {
        result.mode = DentalResult::Mode::MergeTeeth;
    }
    else if (dentalJob_->isPulp())
    {
        result.mode = DentalResult::Mode::SinglePulp;
    }

    // Cancellation ends when we hand the completed prediction to the scene.
    dentalRunning_ = false;
    dentalStatus_ = "Applying segmentation...";
    emit dentalChanged();
    result.crops = dentalJob_->takePulpCrops();
    Queue([this, result = std::move(result)]() mutable {
        applyDentalResult(std::move(result));
    });
}

void SegmentationAdapter::applyDentalResult(DentalResult result)
{
    const bool mergeTeeth = result.mode == DentalResult::Mode::MergeTeeth;
    const bool pulp = result.mode == DentalResult::Mode::SinglePulp;
    std::vector<LabelMetaData> guiMetadata;
    std::map<unsigned short, SegmentationMask> layers;
    QString summary = "Segmentation complete.";
    unsigned short selected = 0;
    try
    {
        if (!mainScene_ || !mainScene_->sceneData ||
            mainScene_->sceneData->vtk2itk != result.source)
        {
            throw std::runtime_error("The CT changed before the result could be applied.");
        }
        if ((mergeTeeth || pulp) && !manager_->storage.mask)
        {
            throw std::runtime_error("The current segmentation is unavailable.");
        }
        if (mergeTeeth)
        {
            MergeToothSeg(
                *manager_->storage.mask, manager_->metadata.labels, *result.mask, result.labels
            );
        }
        // Full segmentation already merged its own anatomy in the I/O thread.
        if (!result.crops.empty())
        {
            layers = PreparePulpLayers(*result.mask, result.crops, result.labels);
            summary = PulpSummary(result.crops, result.labels, layers.size());
        }
        selected = result.labels.front().label;
        if (pulp)
        {
            const auto label = result.labels.front();
            result.labels = manager_->metadata.labels;
            auto layer =
                PreparePulpLayer(*manager_->storage.mask, *result.mask, label, result.labels);
            guiMetadata = result.labels;
            manager_->pulpLayers.insert_or_assign(selected, std::move(layer));
        }
        else
        {
            guiMetadata = result.labels;
        }
    }
    catch (const std::exception& e)
    {
        QMetaObject::invokeMethod(
            this,
            [this, message = QString::fromUtf8(e.what())] {
                FinishDental(message);
            },
            Qt::QueuedConnection
        );
        return;
    }

    if (!pulp)
    {
        if (mergeTeeth)
        {
            manager_->ClearToothSurfaces();
        }
        else
        {
            manager_->ClearSurfaces();
        }
        manager_->pulpLayers = std::move(layers);
        manager_->storage.mask = result.mask;
    }
    manager_->metadata.labels = std::move(result.labels);
    manager_->metadata.activeLabel = selected;
    renderAndPublish(std::move(guiMetadata), selected, std::move(summary));
}

QString SegmentationAdapter::refreshDisplay()
{
    QString displayError;
    try
    {
        manager_->RenderMask();
    }
    catch (const std::exception& e)
    {
        displayError = QString::fromUtf8(e.what());
    }
    try
    {
        RefreshSlices();
    }
    catch (const std::exception& e)
    {
        displayError = QString::fromUtf8(e.what());
    }
    return displayError;
}

void SegmentationAdapter::publishLabels(std::vector<LabelMetaData> labels, unsigned short selected)
{
    QScopedValueRollback<bool> publishing(publishingLabels_, true);
    labels_.replace(std::move(labels), selected);
    if (!selected)
    {
        labels_.select(0);
    }
}

void SegmentationAdapter::renderAndPublish(
    std::vector<LabelMetaData> guiMetadata,
    unsigned short selected,
    QString summary,
    QUrl projectFile
)
{
    // Reset only after committing a replacement. A failed import keeps the old history.
    manager_->history.Reset();
    const auto state = manager_->history.GetState();
    const auto displayError = refreshDisplay();
    QMetaObject::invokeMethod(
        this,
        [this,
         metadata = std::move(guiMetadata),
         state,
         displayError,
         selected,
         summary,
         projectFile]() mutable {
            publishLabels(std::move(metadata), selected);
            updateHistory(state);
            dentalStatus_ = displayError.isEmpty()
                                ? summary
                                : tr("Segmentation applied. Display update failed.");
            if (projectFile.isEmpty())
            {
                setModified(true);
                FinishDental();
            }
            else
            {
                savedState_ = state.id;
                finishProject(projectFile, {});
            }
            if (!displayError.isEmpty())
            {
                emit errorOccurred(dentalStatus_ + " " + displayError);
            }
        },
        Qt::QueuedConnection
    );
}

bool SegmentationAdapter::dentalRunning() const
{
    return dentalRunning_;
}

QString SegmentationAdapter::dentalStatus() const
{
    return dentalStatus_;
}

void SegmentationAdapter::setAxialSlice(Dicom::Viewer::Slicer::AbstractSliceItem* item)
{
    axialSlice_ = item;
}

void SegmentationAdapter::setCoronalSlice(Dicom::Viewer::Slicer::AbstractSliceItem* item)
{
    coronalSlice_ = item;
}

void SegmentationAdapter::setSagittalSlice(Dicom::Viewer::Slicer::AbstractSliceItem* item)
{
    sagittalSlice_ = item;
}

Dicom::Viewer::Slicer::AbstractSliceItem* SegmentationAdapter::axialSlice() const
{
    return axialSlice_;
}

Dicom::Viewer::Slicer::AbstractSliceItem* SegmentationAdapter::coronalSlice() const
{
    return coronalSlice_;
}

Dicom::Viewer::Slicer::AbstractSliceItem* SegmentationAdapter::sagittalSlice() const
{
    return sagittalSlice_;
}

SceneVtkItem* SegmentationAdapter::mainScene() const
{
    return mainScene_;
}

LabelListModel* SegmentationAdapter::labels()
{
    return &labels_;
}

bool SegmentationAdapter::ready() const
{
    return ready_;
}

bool SegmentationAdapter::busy() const
{
    return busy_;
}

int SegmentationAdapter::tool() const
{
    return tool_;
}

int SegmentationAdapter::brushShape() const
{
    return brushShape_;
}

int SegmentationAdapter::brushRadius() const
{
    return brushRadius_;
}

void SegmentationAdapter::Queue(Task task)
{
    if (mainScene_ == nullptr)
    {
        return;
    }
    QPointer<SegmentationAdapter> guard(this);
    execute([guard, scene = mainScene_, task = std::move(task)] {
        if (guard && scene && guard->mainScene_ == scene)
        {
            task();
        }
    });
}

void SegmentationAdapter::setMainScene(SceneVtkItem* item)
{
    if (busy_ && item != mainScene_)
    {
        return;
    }
    ++pickRequest_;
    mainScene_ = item;
    initialize(item);
}

std::array<SegmentationAdapter::SliceItem*, 3> SegmentationAdapter::sliceItems() const
{
    return { axialSlice_.data(), coronalSlice_.data(), sagittalSlice_.data() };
}

void SegmentationAdapter::RefreshSlices()
{
    for (auto* item : sliceItems())
    {
        if (item && item->GetData())
        {
            item->GetData()->GetPaintStyle()->RefreshLabels();
        }
    }
    // dispatch_async and QQuickItem::update belong to the GUI thread.
    QMetaObject::invokeMethod(
        this,
        [this] {
            for (auto* item : sliceItems())
            {
                if (item)
                {
                    item->forceUpdate();
                }
            }
            if (mainScene_)
            {
                mainScene_->forceUpdate();
            }
        },
        Qt::QueuedConnection
    );
}

void SegmentationAdapter::finishStrokes()
{
    for (auto* item : sliceItems())
    {
        if (item && item->GetData())
        {
            item->GetData()->GetPaintStyle()->FinishStroke();
        }
    }
}

void SegmentationAdapter::SyncLabels(int removedLabel)
{
    if (publishingLabels_ || !ready_)
    {
        return;
    }
    // Protect the edit even if the window closes before the next scene update.
    ++labelRevision_;
    setModified(true);
    auto snapshot = labels_.items();
    Queue([this, snapshot = std::move(snapshot), removedLabel]() mutable {
        finishStrokes();
        manager_->history.EditLabels(
            std::move(snapshot), static_cast<unsigned short>(removedLabel)
        );
        postEdit();
    });
}

void SegmentationAdapter::FocusTooth(int label)
{
    if (!ready_ || busy_ || !mainScene_)
    {
        return;
    }
    const auto& items = labels_.items();
    const auto tooth = std::find_if(items.begin(), items.end(), [label](const auto& item) {
        return item.label == label && item.toothClass > 0;
    });
    if (tooth == items.end())
    {
        return;
    }

    const auto id = tooth->label;
    labels_.select(id);
    Queue([this, id] {
        std::optional<SegmentationMask::RLE3Type::IndexType> center;
        QString error;
        try
        {
            center = manager_->storage.FindLabelCenter(id);
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, id, center, error] {
                if (!ready_ || busy_ || labels_.activeLabel() != id)
                {
                    return;
                }
                if (!error.isEmpty())
                {
                    emit errorOccurred(error);
                }
                else if (center)
                {
                    const auto& index = *center;
                    // The main mask uses the original VTK volume's int extents.
                    emit toothFocused(
                        static_cast<int>(index[0]),
                        static_cast<int>(index[1]),
                        static_cast<int>(index[2])
                    );
                }
                else
                {
                    emit toothEmpty();
                }
            },
            Qt::QueuedConnection
        );
    });
}

void SegmentationAdapter::PickLabel(QPointF position)
{
    if (!ready_ || busy_ || tool_ != 0 || !mainScene_ || !mainScene_->isEnabled() ||
        !mainScene_->contains(position))
    {
        return;
    }
    const auto size = mainScene_->size();
    if (size.isEmpty())
    {
        return;
    }
    const auto request = ++pickRequest_;
    const double u = position.x() / size.width();
    const double v = position.y() / size.height();
    Queue([this, request, u, v] {
        unsigned short label = 0;
        QString error;
        try
        {
            label = manager_->scene.PickLabel(u, v);
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        if (!label && error.isEmpty())
        {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, request, label, error] {
                if (request != pickRequest_ || !ready_ || busy_ || tool_ != 0 || !mainScene_)
                {
                    return;
                }
                if (!error.isEmpty())
                {
                    emit errorOccurred(error);
                    return;
                }
                labels_.select(label);
            },
            Qt::QueuedConnection
        );
    });
}

void SegmentationAdapter::setTool(int value)
{
    if (value < 0 || value > 2 || (value != 0 && (busy_ || !ready_ || !labels_.activeLabel())))
    {
        return;
    }
    if (tool_ == value)
    {
        return;
    }
    ++pickRequest_;
    tool_ = value;
    emit brushChanged();
    ApplyBrush();
}

void SegmentationAdapter::setBrushShape(int value)
{
    if (value < 0 || value >= 6 || value == brushShape_)
    {
        return;
    }
    brushShape_ = value;
    emit brushChanged();
    ApplyBrush();
}

void SegmentationAdapter::setBrushRadius(int value)
{
    value = std::clamp(value, 1, 32);
    if (value == brushRadius_)
    {
        return;
    }
    brushRadius_ = value;
    emit brushChanged();
    ApplyBrush();
}

void SegmentationAdapter::ApplyBrush()
{
    if (ready_ == false)
    {
        return;
    }
    Queue([this, tool = tool_, shape = brushShape_, radius = brushRadius_] {
        for (auto* item : sliceItems())
        {
            if (item == nullptr || item->GetData() == nullptr)
            {
                continue;
            }
            auto data = item->GetData();
            data->GetPaintStyle()->Configure(shape, radius, tool == 2);
            if (tool == 0)
            {
                data->EnableImageInteractionStyle();
            }
            else
            {
                data->EnablePaintBrushInteractorStyle();
            }
        }
        RefreshSlices();
    });
}

void SegmentationAdapter::OpenDicom(QString url, bool directory)
{
    if (busy_ || mainScene_ == nullptr || axialSlice_ == nullptr || coronalSlice_ == nullptr ||
        sagittalSlice_ == nullptr)
    {
        return;
    }
    setTool(0);
    ready_ = false;
    busy_ = true;
    dentalStatus_.clear();
    emit dentalChanged();
    emit readyChanged();
    emit busyChanged();
    Queue([this, url = std::move(url), directory] {
        QString error;
        QVariantList dimensions;
        try
        {
            dimensions = loadStudy(url, directory);
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, dimensions, error, state = manager_->history.GetState()] {
                finishOpen(dimensions, error, state);
            },
            Qt::QueuedConnection
        );
    });
}

QVariantList SegmentationAdapter::loadStudy(const QString& url, bool directory)
{
    if (!mainScene_ || !axialSlice_ || !coronalSlice_ || !sagittalSlice_ ||
        !mainScene_->sceneData || !axialSlice_->GetData() || !coronalSlice_->GetData() ||
        !sagittalSlice_->GetData())
    {
        throw std::runtime_error("Views are not initialized yet. Please try again.");
    }
    auto* scene = mainScene_->sceneData;
    const bool opened = directory ? scene->OpenDirectory(url) : scene->OpenSingleFile(url);
    if (opened == false || scene->vtk2itk == nullptr)
    {
        throw std::runtime_error("Cannot open this DICOM volume.");
    }
    manager_->scene.sceneRenderer = scene->_renderer;
    manager_->CreateEmptyMask(scene->vtk2itk);
    manager_->metadata.labels.clear();
    manager_->metadata.activeLabel = 0;
    connections_.clear();
    connections_.emplace_back(manager_->maskChanged.connect([this] {
        postEdit();
    }));
    QVariantList dimensions;
    const auto size = scene->vtk2itk->GetOutput()->GetLargestPossibleRegion().GetSize();
    for (int i = 0; i < 3; ++i)
    {
        dimensions.push_back(static_cast<int>(size[i]));
    }
    for (auto* item : sliceItems())
    {
        auto data = item->GetData();
        auto style = data->GetPaintStyle();
        style->SetManager(manager_);
        connections_.emplace_back(style->radiusStepRequested.connect([this](int delta) {
            QMetaObject::invokeMethod(
                this,
                [this, delta] {
                    setBrushRadius(brushRadius_ + delta);
                },
                Qt::QueuedConnection
            );
        }));
        data->AddDataSet(scene->vtk2itk);
        data->EnableImageInteractionStyle();
    }
    RefreshSlices();
    return dimensions;
}

void SegmentationAdapter::finishOpen(
    const QVariantList& dimensions, const QString& error, SegmentationHistory::State state
)
{
    busy_ = false;
    ready_ = error.isEmpty();
    emit busyChanged();
    emit readyChanged();
    if (!error.isEmpty())
    {
        emit errorOccurred(error);
        return;
    }
    {
        QScopedValueRollback<bool> publishing(publishingLabels_, true);
        labels_.clear();
        labels_.add(QColor(0xFD0007));
    }
    Queue([this, labels = labels_.items(), active = labels_.activeLabel()]() mutable {
        manager_->metadata = { std::move(labels), static_cast<unsigned short>(active) };
    });
    updateHistory(state);
    savedState_ = state.id;
    setProjectFile({});
    setModified(false);
    emit volumeOpened(dimensions);
    ApplyBrush();
}

SegmentationAdapter::~SegmentationAdapter()
{
    if (exporting_)
    {
        exporting_->cancelled = true;
    }
    // The worker only posts a queued completion and never waits on the GUI.
    projectIO_.waitForDone();
    dentalJob_.reset();
}

bool SegmentationAdapter::projectRunning() const
{
    return projectRunning_;
}

bool SegmentationAdapter::exportRunning() const
{
    return bool(exporting_);
}

bool SegmentationAdapter::modified() const
{
    return modified_;
}

QUrl SegmentationAdapter::projectFile() const
{
    return projectFile_;
}

void SegmentationAdapter::setProjectFile(const QUrl& url)
{
    if (projectFile_ != url)
    {
        projectFile_ = url;
        emit projectFileChanged();
    }
}

void SegmentationAdapter::setModified(bool modified)
{
    if (modified_ != modified)
    {
        modified_ = modified;
        emit modifiedChanged();
    }
}

bool SegmentationAdapter::canUndo() const
{
    return history_.canUndo;
}

bool SegmentationAdapter::canRedo() const
{
    return history_.canRedo;
}

void SegmentationAdapter::updateHistory(SegmentationHistory::State state)
{
    const bool changed = history_.canUndo != state.canUndo || history_.canRedo != state.canRedo;
    history_ = state;
    if (changed)
    {
        emit historyChanged();
    }
}

void SegmentationAdapter::postEdit()
{
    const auto state = manager_->history.GetState();
    const auto displayError = refreshDisplay();
    QMetaObject::invokeMethod(
        this,
        [this, state, displayError] {
            setModified(true);
            updateHistory(state);
            if (!state.canUndo)
            {
                emit errorOccurred(tr("Edit applied. Undo history cleared because the edit "
                                      "exceeded the memory budget."));
            }
            if (!displayError.isEmpty())
            {
                emit errorOccurred(tr("Edit applied. Display update failed. ") + displayError);
            }
        },
        Qt::QueuedConnection
    );
}

void SegmentationAdapter::Undo()
{
    replayHistory(true);
}

void SegmentationAdapter::Redo()
{
    replayHistory(false);
}

void SegmentationAdapter::replayHistory(bool undo)
{
    if (!ready_ || busy_ || !mainScene_ || !(undo ? canUndo() : canRedo()))
    {
        return;
    }
    busy_ = true;
    emit busyChanged();
    Queue([this, undo] {
        std::optional<LabelMetadataStore> labels;
        QString error;
        try
        {
            finishStrokes();
            auto& history = manager_->history;
            if (undo ? history.Undo(labels) : history.Redo(labels))
            {
                const auto displayError = refreshDisplay();
                if (!displayError.isEmpty())
                {
                    error = tr("Edit applied. Display update failed. ") + displayError;
                }
            }
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, state = manager_->history.GetState(), labels = std::move(labels), error](
            ) mutable {
                if (labels)
                {
                    QScopedValueRollback<bool> publishing(publishingLabels_, true);
                    labels_.restoreEdit(std::move(labels->labels), labels->activeLabel);
                }
                setModified(state.id != savedState_);
                updateHistory(state);
                busy_ = false;
                emit busyChanged();
                if (!error.isEmpty())
                {
                    emit errorOccurred(error);
                }
            },
            Qt::QueuedConnection
        );
    });
}

void SegmentationAdapter::SaveProject(QUrl url)
{
    startProject(std::move(url), ProjectAction::Save);
}

void SegmentationAdapter::LoadProject(QUrl url)
{
    startProject(std::move(url), ProjectAction::Load);
}

void SegmentationAdapter::ExportSegmentation(QUrl destination, QString suffix, QString scope)
{
    if (!ready_ || busy_ || !mainScene_)
    {
        return;
    }
    using Scope = SegmentationExport::Scope;
    SegmentationExport::Options options{ suffix };
    if (scope == "visible")
    {
        options.scope = Scope::Visible;
    }
    else if (scope == "all")
    {
        options.scope = Scope::All;
    }
    else if (scope != "active" || !labels_.activeLabel())
    {
        emit errorOccurred(tr("Select a label to export."));
        return;
    }
    if (!destination.isLocalFile() || !SegmentationExport::IsSupported(suffix) ||
        (options.scope == Scope::Active &&
         !destination.toLocalFile().endsWith("." + suffix, Qt::CaseInsensitive)))
    {
        emit errorOccurred(tr("Choose a local destination matching the export format."));
        return;
    }
    startProject(std::move(destination), ProjectAction::Export, std::move(options));
}

void SegmentationAdapter::CancelExport()
{
    if (exporting_ && !exporting_->cancelled.exchange(true))
    {
        dentalStatus_ = tr("Cancelling export…");
        emit dentalChanged();
    }
}

void SegmentationAdapter::startProject(
    QUrl url, ProjectAction action, SegmentationExport::Options options
)
{
    if (!ready_ || busy_ || !mainScene_)
    {
        return;
    }
    auto task = std::make_shared<ProjectTask>();
    if (action == ProjectAction::Export)
    {
        exporting_ = task;
        task->options = std::move(options);
        dentalStatus_ = tr("Exporting segmentation…");
    }
    else
    {
        if (!url.isLocalFile() || !url.toLocalFile().endsWith(".ctseg", Qt::CaseInsensitive))
        {
            emit errorOccurred(tr("Choose a local .ctseg file."));
            return;
        }
        setTool(0);
        dentalStatus_ =
            action == ProjectAction::Save ? tr("Saving project...") : tr("Loading project...");
    }
    task->action = action;
    task->url = std::move(url);
    task->labelRevision = labelRevision_;
    busy_ = true;
    projectRunning_ = action != ProjectAction::Export;
    emit busyChanged();
    emit dentalChanged();
    Queue([this, task] {
        try
        {
            task->source = dentalSourceForInput();
            if (manager_->storage.maskReader != task->source)
            {
                throw std::runtime_error("The segmentation no longer belongs to the active CT.");
            }
            if (task->action == ProjectAction::Export)
            {
                finishStrokes();
            }
            else
            {
                task->seriesKey = mainScene_->sceneData->seriesKey;
                task->stateId = manager_->history.GetState().id;
            }
            if (task->action == ProjectAction::Load)
            {
                task->geometry = DentalInferenceJob::copyGeometry(*task->source->GetOutput());
            }
            else if (!task->cancelled)
            {
                task->project = SegmentationProjectIO::Snapshot(
                    manager_->metadata, manager_->storage, manager_->pulpLayers
                );
            }
            projectIO_.start([this, task] {
                runProjectIO(task);
                QMetaObject::invokeMethod(
                    this,
                    [this, task] {
                        completeProject(task);
                    },
                    Qt::QueuedConnection
                );
            });
        }
        catch (const std::exception& e)
        {
            reportProjectError(QString::fromUtf8(e.what()));
        }
    });
}

void SegmentationAdapter::runProjectIO(const std::shared_ptr<ProjectTask>& task)
{
    try
    {
        const auto path = task->url.toLocalFile();
        if (task->action == ProjectAction::Load)
        {
            task->project = SegmentationProjectIO::Load(path, task->seriesKey, *task->geometry);
            return;
        }
        if (task->action == ProjectAction::Save)
        {
            SegmentationProjectIO::Save(path, task->seriesKey, task->project);
        }
        else if (!task->cancelled)
        {
            const auto progress = [this, task](int completed, int total) {
                if (completed < total && !task->cancelled)
                {
                    QMetaObject::invokeMethod(
                        this,
                        [this, task, completed, total] {
                            if (exporting_ == task && !task->cancelled)
                            {
                                dentalStatus_ =
                                    tr("Exporting file %1 of %2…").arg(completed + 1).arg(total);
                                emit dentalChanged();
                            }
                        },
                        Qt::QueuedConnection
                    );
                }
                return !task->cancelled;
            };
            task->output = SegmentationExport::Write(path, task->project, task->options, progress);
        }
    }
    catch (const std::exception& e)
    {
        task->error = QString::fromUtf8(e.what());
    }
    task->project = {};
}

void SegmentationAdapter::completeProject(const std::shared_ptr<ProjectTask>& task)
{
    if (task->action == ProjectAction::Export)
    {
        finishProject({}, task->error);
        return;
    }
    if (!task->error.isEmpty() || !mainScene_)
    {
        finishProject({}, task->error.isEmpty() ? tr("The CT view has been closed.") : task->error);
        return;
    }
    Queue([this, task] {
        try
        {
            if (dentalSourceForInput() != task->source)
            {
                throw std::runtime_error("The CT changed during project I/O.");
            }
            if (task->action == ProjectAction::Save)
            {
                QMetaObject::invokeMethod(
                    this,
                    [this, task] {
                        savedState_ = task->stateId;
                        const bool newerEdits =
                            history_.id != savedState_ || labelRevision_ != task->labelRevision;
                        dentalStatus_ = newerEdits ? tr("Project saved. Newer edits are unsaved.")
                                                   : tr("Project saved.");
                        finishProject(task->url, {}, newerEdits);
                    },
                    Qt::QueuedConnection
                );
                return;
            }
            if (manager_->history.GetState().id != task->stateId ||
                labelRevision_ != task->labelRevision)
            {
                throw std::runtime_error("The segmentation changed while loading the project.");
            }
            auto& project = task->project;
            auto labels = project.metadata.labels;
            const auto selected = project.metadata.activeLabel;
            manager_->ClearSurfaces();
            manager_->storage.mask = std::move(project.mask);
            manager_->pulpLayers = std::move(project.pulpLayers);
            manager_->metadata = std::move(project.metadata);
            renderAndPublish(std::move(labels), selected, tr("Project loaded."), task->url);
        }
        catch (const std::exception& e)
        {
            reportProjectError(QString::fromUtf8(e.what()));
        }
    });
}

void SegmentationAdapter::reportProjectError(const QString& error)
{
    QMetaObject::invokeMethod(
        this,
        [this, error] {
            finishProject({}, error);
        },
        Qt::QueuedConnection
    );
}

void SegmentationAdapter::finishProject(const QUrl& file, const QString& error, bool newerEdits)
{
    if (exporting_)
    {
        const auto& output = exporting_->output;
        if (!error.isEmpty())
        {
            dentalStatus_ = tr("Export failed.");
        }
        else if (output.path.isEmpty())
        {
            dentalStatus_ = tr("Export cancelled.");
        }
        else
        {
            const auto path = QDir::toNativeSeparators(output.path);
            dentalStatus_ = output.files == 1
                                ? tr("Exported to %1").arg(path)
                                : tr("Exported %1 files to %2").arg(output.files).arg(path);
        }
        exporting_.reset();
    }
    else if (error.isEmpty())
    {
        setProjectFile(file);
        setModified(newerEdits);
    }
    else
    {
        dentalStatus_ = tr("Project operation failed.");
    }
    projectRunning_ = false;
    busy_ = false;
    emit busyChanged();
    emit dentalChanged();
    if (!error.isEmpty())
    {
        emit errorOccurred(error);
    }
}

void SegmentationAdapter::FinishDental(QString error)
{
    dentalRunning_ = false;
    dentalSource_ = nullptr;
    busy_ = false;
    if (error.isEmpty() == false)
    {
        dentalStatus_ = "Segmentation failed";
    }
    emit busyChanged();
    emit dentalChanged();
    if (error.isEmpty() == false)
    {
        emit errorOccurred(error);
    }
}

void SegmentationAdapter::CancelDentalSegmentation()
{
    if (dentalRunning_ == false)
    {
        return;
    }
    dentalCancelRequested_ = true;
    dentalJob_->cancel();
}

bool SegmentationAdapter::canStartDental() const
{
    return ready_ && !busy_ && mainScene_;
}

void SegmentationAdapter::beginDental(QString status)
{
    setTool(0);
    busy_ = true;
    dentalRunning_ = true;
    dentalCancelRequested_ = false;
    dentalStatus_ = std::move(status);
    emit busyChanged();
    emit dentalChanged();
}

SegmentationAdapter::DentalSource SegmentationAdapter::dentalSourceForInput() const
{
    if (!mainScene_ || !mainScene_->sceneData || !mainScene_->sceneData->vtk2itk)
    {
        throw std::runtime_error("No CT volume is available.");
    }
    return mainScene_->sceneData->vtk2itk;
}

bool SegmentationAdapter::acceptDentalInput(const DentalSource& source, const QString& error)
{
    if (!error.isEmpty())
    {
        FinishDental(error);
        return false;
    }
    if (dentalCancelRequested_)
    {
        dentalStatus_ = "Cancelled";
        FinishDental();
        return false;
    }
    dentalSource_ = source;
    return true;
}

void SegmentationAdapter::RunDentalSegmentation(QString device, bool allStructures)
{
    if (!canStartDental())
    {
        return;
    }
    beginDental("Copying CT...");
    Queue([this, device, allStructures] {
        DentalInferenceJob::Image::Pointer snapshot;
        DentalSource source;
        QString error;
        try
        {
            source = dentalSourceForInput();
            snapshot = CopyCt(*source->GetOutput());
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, snapshot, source, error, device, allStructures] {
                if (acceptDentalInput(source, error))
                {
                    dentalJob_->start(snapshot, {}, device, allStructures);
                }
            },
            Qt::QueuedConnection
        );
    });
}

void SegmentationAdapter::RunToothSeg(QString device)
{
    RunPythonSegmentation(std::move(device), 0);
}

void SegmentationAdapter::RunTeethAndPulp(QString device)
{
    RunPythonSegmentation(std::move(device), 0, true);
}

void SegmentationAdapter::RunPulpSegmentation(QString device)
{
    if (!labels_.activeLabel())
    {
        emit errorOccurred("Select an individual ToothSeg tooth first.");
        return;
    }
    RunPythonSegmentation(std::move(device), static_cast<unsigned short>(labels_.activeLabel()));
}

void SegmentationAdapter::RunPythonSegmentation(
    QString device, unsigned short toothId, bool withPulp
)
{
    if (!canStartDental())
    {
        return;
    }
    beginDental(toothId ? "Cropping the selected tooth..." : "Copying CT...");
    Queue([this, device, toothId, withPulp] {
        PulpInput input;
        DentalSource source;
        QString error;
        try
        {
            source = dentalSourceForInput();
            if (toothId)
            {
                if (!manager_->storage.mask)
                {
                    throw std::runtime_error("Run ToothSeg or import a tooth mask first.");
                }
                input = PreparePulpInput(
                    *source->GetOutput(),
                    *manager_->storage.mask,
                    manager_->metadata.labels,
                    toothId
                );
            }
            else
            {
                input.image = CopyCt(*source->GetOutput());
            }
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, input = std::move(input), source, error, device, toothId, withPulp]() mutable {
                if (!acceptDentalInput(source, error))
                {
                    return;
                }
                if (toothId)
                {
                    dentalJob_->startPulp(std::move(input), device);
                }
                else
                {
                    dentalJob_->startToothSeg(std::move(input.image), device, withPulp);
                }
            },
            Qt::QueuedConnection
        );
    });
}

void SegmentationAdapter::ImportToothSegMask(QString url)
{
    if (!canStartDental())
    {
        return;
    }
    const QString path = QUrl(url).toLocalFile();
    if (path.isEmpty())
    {
        emit errorOccurred("Select a local ToothSeg NIfTI mask.");
        return;
    }
    beginDental("Copying CT geometry...");
    Queue([this, path] {
        DentalInferenceJob::Image::Pointer geometry;
        DentalSource source;
        QString error;
        try
        {
            source = dentalSourceForInput();
            geometry = DentalInferenceJob::copyGeometry(*source->GetOutput());
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, geometry, source, error, path] {
                if (!acceptDentalInput(source, error))
                {
                    return;
                }
                dentalStatus_ = "Importing ToothSeg mask...";
                emit dentalChanged();
                dentalJob_->importToothSegMask(geometry, path);
            },
            Qt::QueuedConnection
        );
    });
}
