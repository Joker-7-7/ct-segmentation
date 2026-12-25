#pragma once
#include "DentalInferenceJob.hpp"
#include "LabelListModel.hpp"
#include "Backend/Layering/AbstractSliceItem.hpp"
#include "Backend/SceneVtkItem.hpp"
#include "Backend/Segmentation/ManualSegmentationManager.hpp"
#include "Backend/Segmentation/SegmentationExport.hpp"
#include "UI/AsyncQueue.hpp"

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>
#include <QVariantList>

#include <boost/signals2/connection.hpp>

#include <array>
#include <memory>
#include <vector>

namespace UI::Adapters
{
    class SegmentationAdapter : public QObject, public Viewer::UI::Adapters::AsyncQueue
    {
        Q_OBJECT
        Q_PROPERTY(Dicom::Viewer::Slicer::AbstractSliceItem* axialSlice READ axialSlice WRITE
                       setAxialSlice)
        Q_PROPERTY(Dicom::Viewer::Slicer::AbstractSliceItem* coronalSlice READ coronalSlice WRITE
                       setCoronalSlice)
        Q_PROPERTY(Dicom::Viewer::Slicer::AbstractSliceItem* sagittalSlice READ sagittalSlice WRITE
                       setSagittalSlice)
        Q_PROPERTY(SceneVtkItem* mainScene READ mainScene WRITE setMainScene)
        Q_PROPERTY(LabelListModel* labels READ labels CONSTANT)
        Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
        Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
        Q_PROPERTY(bool projectRunning READ projectRunning NOTIFY busyChanged)
        Q_PROPERTY(bool exportRunning READ exportRunning NOTIFY busyChanged)
        Q_PROPERTY(bool modified READ modified NOTIFY modifiedChanged)
        Q_PROPERTY(bool canUndo READ canUndo NOTIFY historyChanged)
        Q_PROPERTY(bool canRedo READ canRedo NOTIFY historyChanged)
        Q_PROPERTY(QUrl projectFile READ projectFile NOTIFY projectFileChanged)
        Q_PROPERTY(bool dentalRunning READ dentalRunning NOTIFY dentalChanged)
        Q_PROPERTY(QString dentalStatus READ dentalStatus NOTIFY dentalChanged)
        Q_PROPERTY(int tool READ tool WRITE setTool NOTIFY brushChanged)
        Q_PROPERTY(int brushShape READ brushShape WRITE setBrushShape NOTIFY brushChanged)
        Q_PROPERTY(int brushRadius READ brushRadius WRITE setBrushRadius NOTIFY brushChanged)

    signals:
        void dentalChanged();
        void readyChanged();
        void busyChanged();
        void modifiedChanged();
        void historyChanged();
        void projectFileChanged();
        void brushChanged();
        void volumeOpened(QVariantList dimensions);
        void toothFocused(int x, int y, int z);
        void toothEmpty();
        void errorOccurred(QString message);

    public:
        SegmentationAdapter();
        ~SegmentationAdapter() override;
        bool dentalRunning() const;
        QString dentalStatus() const;
        Q_INVOKABLE void RunDentalSegmentation(QString device, bool allStructures = false);
        Q_INVOKABLE void RunToothSeg(QString device);
        Q_INVOKABLE void RunTeethAndPulp(QString device);
        Q_INVOKABLE void RunPulpSegmentation(QString device);
        Q_INVOKABLE void FocusTooth(int label);
        Q_INVOKABLE void PickLabel(QPointF position);
        Q_INVOKABLE void ImportToothSegMask(QString url);
        Q_INVOKABLE void CancelDentalSegmentation();
        void setAxialSlice(Dicom::Viewer::Slicer::AbstractSliceItem* item);
        void setCoronalSlice(Dicom::Viewer::Slicer::AbstractSliceItem* item);
        void setSagittalSlice(Dicom::Viewer::Slicer::AbstractSliceItem* item);
        void setMainScene(SceneVtkItem* item);
        Dicom::Viewer::Slicer::AbstractSliceItem* axialSlice() const;
        Dicom::Viewer::Slicer::AbstractSliceItem* coronalSlice() const;
        Dicom::Viewer::Slicer::AbstractSliceItem* sagittalSlice() const;
        SceneVtkItem* mainScene() const;
        LabelListModel* labels();
        bool ready() const;
        bool busy() const;
        bool projectRunning() const;
        bool exportRunning() const;
        bool modified() const;
        bool canUndo() const;
        bool canRedo() const;
        Q_INVOKABLE void Undo();
        Q_INVOKABLE void Redo();
        QUrl projectFile() const;
        Q_INVOKABLE void SaveProject(QUrl url);
        Q_INVOKABLE void LoadProject(QUrl url);
        Q_INVOKABLE void ExportSegmentation(QUrl destination, QString suffix, QString scope);
        Q_INVOKABLE void CancelExport();
        int tool() const;
        int brushShape() const;
        int brushRadius() const;
        void setTool(int value);
        void setBrushShape(int value);
        void setBrushRadius(int value);
        Q_INVOKABLE void OpenDicom(QString url, bool directory);

    private:
        using DentalSource = SegmentationMask::VTK2ITKFilterType::Pointer;
        using SliceItem = Dicom::Viewer::Slicer::AbstractSliceItem;
        struct DentalResult;
        struct ProjectTask;
        enum class ProjectAction
        {
            Save,
            Load,
            Export
        };

        std::array<SliceItem*, 3> sliceItems() const;
        void setModified(bool modified);
        void updateHistory(SegmentationHistory::State state);
        void replayHistory(bool undo);
        void finishStrokes();     // Render thread only.
        void postEdit();          // Render thread only.
        QString refreshDisplay(); // Render thread only.
        void publishLabels(std::vector<LabelMetaData> labels, unsigned short selected);
        void setProjectFile(const QUrl& url);
        void startProject(QUrl url, ProjectAction action, SegmentationExport::Options options = {});
        void runProjectIO(const std::shared_ptr<ProjectTask>& task); // I/O worker only.
        void completeProject(const std::shared_ptr<ProjectTask>& task);
        void reportProjectError(const QString& error);
        void finishProject(const QUrl& file, const QString& error, bool newerEdits = false);
        void renderAndPublish(
            std::vector<LabelMetaData> labels,
            unsigned short selected,
            QString summary,
            QUrl projectFile = {}
        );
        QVariantList loadStudy(const QString& url, bool directory); // Render thread only.
        void finishOpen(
            const QVariantList& dimensions, const QString& error, SegmentationHistory::State state
        );
        bool canStartDental() const;
        void beginDental(QString status);
        DentalSource dentalSourceForInput() const; // Render thread only.
        bool acceptDentalInput(const DentalSource& source, const QString& error);
        void onDentalCompleted(
            DentalInferenceJob::Mask::Pointer mask, QString error, bool cancelled
        );
        void applyDentalResult(DentalResult result); // Render thread only.
        void RunPythonSegmentation(QString device, unsigned short toothId, bool withPulp = false);
        void FinishDental(QString error = {});
        void Queue(Task task);
        void ApplyBrush();
        void SyncLabels(int removedLabel);
        void RefreshSlices(); // Render thread only.
        QPointer<SliceItem> axialSlice_, coronalSlice_, sagittalSlice_;
        QPointer<SceneVtkItem> mainScene_;
        LabelListModel labels_;
        // Styles retain the manager until their VTK scene is destroyed.
        std::shared_ptr<ManualSegmentationManager> manager_;
        std::vector<boost::signals2::scoped_connection> connections_;
        QThreadPool projectIO_;
        std::shared_ptr<ProjectTask> exporting_;
        QUrl projectFile_;
        SegmentationHistory::State history_;
        quint64 savedState_ = 0;
        quint64 labelRevision_ = 0;
        quint64 pickRequest_ = 0;
        bool modified_ = false;
        bool projectRunning_ = false;
        bool publishingLabels_ = false;
        std::unique_ptr<DentalInferenceJob> dentalJob_;
        DentalSource dentalSource_;
        bool dentalRunning_ = false;
        bool dentalCancelRequested_ = false;
        QString dentalStatus_;
        bool ready_ = false;
        bool busy_ = false;
        int tool_ = 0; // Navigate, paint, erase.
        int brushShape_ = 0;
        int brushRadius_ = 16;
    };
}
