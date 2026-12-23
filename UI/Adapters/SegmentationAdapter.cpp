#include "SegmentationAdapter.hpp"

#include "Backend/Segmentation/MergeToothSeg.hpp"
#include "Backend/Segmentation/PulpSegmentation.hpp"

#include <QMetaObject>
#include <QStringList>
#include <QUrl>

#include <itkImageDuplicator.h>

#include <algorithm>
#include <exception>
#include <map>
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
    connect(&labels_, &LabelListModel::activeLabelChanged, this, [this] {
        const auto label = labels_.activeLabel();
        Queue([this, label] {
            manager_->metadata.activeLabel = static_cast<unsigned short>(label);
            manager_->UpdateLabelAppearance();
        });
        if (label == 0)
        {
            setTool(0);
        }
    });
    connect(&labels_, &LabelListModel::labelRemoved, this, [this](int label) {
        Queue([this, label] {
            manager_->RemoveLabel(static_cast<unsigned short>(label));
            RefreshSlices();
        });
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

    // From here the mask is committed even if the 3D surface cannot be rebuilt.
    QString surfaceError;
    try
    {
        manager_->RenderMask();
    }
    catch (const std::exception& e)
    {
        surfaceError = QString::fromUtf8(e.what());
    }
    RefreshSlices();
    QMetaObject::invokeMethod(
        this,
        [this, metadata = std::move(guiMetadata), surfaceError, selected, summary]() mutable {
            labels_.replace(std::move(metadata), selected);
            dentalStatus_ =
                surfaceError.isEmpty() ? summary : "Segmentation applied; 3D surface failed.";
            FinishDental();
            if (!surfaceError.isEmpty())
            {
                emit errorOccurred(surfaceError);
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

void SegmentationAdapter::SyncLabels()
{
    auto snapshot = labels_.items();
    Queue([this, snapshot = std::move(snapshot)]() mutable {
        manager_->metadata.labels = std::move(snapshot);
        manager_->UpdateLabelAppearance();
        RefreshSlices();
    });
}

void SegmentationAdapter::setTool(int value)
{
    if (value < 0 || value > 2 || (value != 0 && (ready_ == false || labels_.activeLabel() == 0)))
    {
        return;
    }
    if (tool_ == value)
    {
        return;
    }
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
            [this, dimensions, error] {
                finishOpen(dimensions, error);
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
        try
        {
            manager_->RenderMask();
        }
        catch (const std::exception& e)
        {
            const QString error = QString::fromUtf8(e.what());
            QMetaObject::invokeMethod(
                this,
                [this, error] {
                    emit errorOccurred(error);
                },
                Qt::QueuedConnection
            );
        }
        RefreshSlices();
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

void SegmentationAdapter::finishOpen(const QVariantList& dimensions, const QString& error)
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
    labels_.clear();
    labels_.add(QColor(0xFD0007));
    emit volumeOpened(dimensions);
    ApplyBrush();
}

SegmentationAdapter::~SegmentationAdapter()
{
    dentalJob_.reset();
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
