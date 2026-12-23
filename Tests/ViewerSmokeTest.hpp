#pragma once

#include "UI/Adapters/SegmentationAdapter.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <algorithm>
#include <cmath>
#include <memory>

namespace Dicom::Viewer::Slicer
{
    struct SliceTestAccess
    {
        static bool checkPixels(AbstractSliceData& data, int slice)
        {
            const int axis = static_cast<int>(data.projectionType);
            const int width = 550;
            const int height = axis == 2 ? 550 : 450;
            auto* original = data.itkToVtkOriginal->GetOutput();
            auto* threshold = data.itkToVtkFilter->GetOutput();
            auto* displayed = data.actor->GetInput();
            for (auto* image : { original, threshold, displayed })
            {
                auto* scalars = image ? image->GetPointData()->GetScalars() : nullptr;
                if (!scalars || image->GetDimensions()[0] != width ||
                    image->GetDimensions()[1] != height ||
                    scalars->GetNumberOfTuples() != width * height)
                {
                    qCritical() << "Incomplete slice buffer on axis" << axis << "slice" << slice;
                    return false;
                }
            }

            // Match the ramp in MakeDicomSeries.py after rescaling and windowing.
            for (int v = 0; v < height; ++v)
            {
                for (int u = 0; u < width; ++u)
                {
                    const int x = axis == 0 ? slice : u;
                    const int y = axis == 0 ? u : axis == 1 ? slice : v;
                    const int z = axis == 2 ? slice : v;
                    const int voxel = 100 + 2 * x + 4 * y + 6 * z - 1024;
                    const double gray = (voxel + 1000) * 255.0 / 7000;
                    if (original->GetScalarComponentAsDouble(u, v, 0, 0) != voxel ||
                        std::abs(displayed->GetScalarComponentAsDouble(u, v, 0, 0) - gray) > 1)
                    {
                        qCritical() << "Unexpected pixel on axis" << axis << "slice" << slice
                                    << "at" << u << v;
                        return false;
                    }
                }
            }
            return true;
        }
    };
}

inline void checkRenderedSlices(QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter)
{
    const auto frame = window->grabWindow();
    for (auto* item : { adapter->axialSlice(), adapter->coronalSlice(), adapter->sagittalSlice() })
    {
        // Sample inside the image, away from black margins and the pane controls.
        QList<int> samples;
        for (int i = 5; i <= 15; ++i)
        {
            const auto at = item->mapToScene({ item->width() / 2, item->height() * i / 20 });
            const auto point = (at * frame.devicePixelRatio()).toPoint();
            samples << frame.pixelColor(point).red();
        }
        if (samples.first() - samples.last() < 30 ||
            !std::is_sorted(samples.crbegin(), samples.crend()))
        {
            qCritical() << "Expected a continuous vertical gradient" << item << samples;
            QCoreApplication::exit(1);
            return;
        }
    }
    qInfo("Synthetic DICOM series rendered");
    QCoreApplication::quit();
}

inline void checkSliceNavigation(QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter)
{
    // Queue behind the initial slider events. A fresh import can look correct
    // even when moving to another slice breaks the shared ITK/VTK buffer.
    constexpr int target = 170;
    auto remaining = std::make_shared<int>(3);
    for (auto* item : { adapter->axialSlice(), adapter->coronalSlice(), adapter->sagittalSlice() })
    {
        item->OnSliderChanged(target);
        item->dispatch_async([=](vtkRenderWindow*, QQuickVtkItem::vtkUserData) {
            const bool ok =
                Dicom::Viewer::Slicer::SliceTestAccess::checkPixels(*item->GetData(), target);
            QMetaObject::invokeMethod(
                window,
                [=] {
                    if (!ok)
                    {
                        QCoreApplication::exit(1);
                        return;
                    }
                    if (--*remaining == 0)
                    {
                        QObject::connect(
                            window,
                            &QQuickWindow::frameSwapped,
                            window,
                            [=] {
                                checkRenderedSlices(window, adapter);
                            },
                            Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection)
                        );
                        window->update();
                    }
                },
                Qt::QueuedConnection
            );
        });
    }
}

// Read one file from the same synthetic series through an isolated pipeline.
inline void checkSingleDicomFile(const QString& series)
{
    vtkNew<SceneVtkData> scene;
    const auto url = QUrl::fromLocalFile(QDir(series).filePath("170.dcm"));
    if (!scene->OpenSingleFile(url.toString()) || !scene->vtk2itk)
    {
        qFatal("Could not read the synthetic DICOM file");
    }
    const auto* image = scene->vtk2itk->GetOutput();
    const SceneVtkData::ImageType3D::SizeType size{ { 550, 550, 1 } };
    const SceneVtkData::ImageType3D::PointType expected{ { 10, -22, 215 } };
    if (image->GetLargestPossibleRegion().GetSize() != size ||
        image->GetPixel({ { 1, 2, 0 } }) != 106 ||
        image->TransformIndexToPhysicalPoint<double>({ { 1, 2, 0 } }) != expected)
    {
        qFatal("Unexpected single-file geometry, row order or intensity");
    }
}

inline void checkImportCancellation(
    QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter, const QString& series
)
{
    const auto selected = adapter->labels()->activeLabel();
    const auto missingFile = QDir(series).filePath("cancelled.nii.gz");
    adapter->ImportToothSegMask(QUrl::fromLocalFile(missingFile).toString());
    if (!adapter->busy() || !adapter->dentalRunning())
    {
        qCritical("The viewer did not start preparing a mask import");
        QCoreApplication::exit(1);
        return;
    }

    // Cancel before the geometry copy reaches the GUI. Opening the missing file would fail.
    QObject::connect(
        adapter,
        &UI::Adapters::SegmentationAdapter::busyChanged,
        window,
        [window, adapter, selected] {
            if (adapter->busy() || adapter->dentalRunning() || !adapter->ready() ||
                adapter->dentalStatus() != "Cancelled" ||
                adapter->labels()->activeLabel() != selected)
            {
                qCritical("Cancelled import did not restore the viewer");
                QCoreApplication::exit(1);
                return;
            }
            checkSliceNavigation(window, adapter);
        },
        Qt::SingleShotConnection
    );
    adapter->CancelDentalSegmentation();
}

inline void checkProjectReload(
    QQuickWindow* window,
    UI::Adapters::SegmentationAdapter* adapter,
    const QString& series,
    const std::shared_ptr<QTemporaryDir>& temp,
    int selected
)
{
    using UI::Adapters::SegmentationAdapter;
    adapter->LoadProject(adapter->projectFile());
    if (!adapter->modified() || !adapter->projectRunning())
    {
        qFatal("Project load did not start");
    }
    QObject::connect(
        adapter,
        &SegmentationAdapter::busyChanged,
        window,
        [window, adapter, series, selected, temp] {
            if (adapter->modified() || adapter->busy() || !adapter->ready() ||
                adapter->labels()->activeLabel() != selected ||
                adapter->labels()->activeItem().value("caption") != "Saved label")
            {
                qFatal("Project load did not restore the selected label");
            }
            qInfo("Synthetic segmentation project restored");
            checkImportCancellation(window, adapter, series);
        },
        Qt::SingleShotConnection
    );
}

inline void checkProjectRoundTrip(
    QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter, const QString& series
)
{
    using UI::Adapters::SegmentationAdapter;
    const auto temp = std::make_shared<QTemporaryDir>();
    const auto url = QUrl::fromLocalFile(temp->filePath("synthetic.ctseg"));
    const auto selected = adapter->labels()->activeLabel();
    if (!temp->isValid() || adapter->modified() || !selected)
    {
        qFatal("Invalid initial project state");
    }
    adapter->labels()->rename(selected, "Saved label");
    auto* context = QQmlEngine::contextForObject(window);
    auto* discard = context ? context->objectForName("discardDialog") : nullptr;
    if (window->close() || !discard || !discard->property("visible").toBool() ||
        !QMetaObject::invokeMethod(discard, "reject") || !adapter->modified())
    {
        qFatal("Cancelling window close did not protect unsaved edits");
    }
    adapter->SaveProject(url);
    if (!adapter->modified() || !adapter->busy() || !adapter->projectRunning())
    {
        qFatal("Project save did not start");
    }
    QObject::connect(
        adapter,
        &SegmentationAdapter::busyChanged,
        window,
        [window, adapter, series, selected, url, temp] {
            if (adapter->modified() || adapter->busy() || adapter->projectFile() != url)
            {
                qFatal("Project save did not finish");
            }
            adapter->labels()->remove(selected);
            QFile corrupt(temp->filePath("truncated.ctseg"));
            if (!corrupt.open(QIODevice::WriteOnly) || corrupt.write("truncated") != 9)
            {
                qFatal("Cannot create invalid project fixture");
            }
            corrupt.close();
            window->setProperty("expectProjectError", true);
            QObject::connect(
                adapter,
                &SegmentationAdapter::errorOccurred,
                window,
                [window, adapter, series, selected, url, temp] {
                    window->setProperty("expectProjectError", false);
                    auto* dialog =
                        QQmlEngine::contextForObject(window)->objectForName("errorDialog");
                    if (adapter->busy() || !adapter->modified() || adapter->projectFile() != url ||
                        adapter->labels()->rowCount() != 0 || !dialog ||
                        !QMetaObject::invokeMethod(dialog, "accept"))
                    {
                        qFatal("Failed load lost pending edits or project path");
                    }
                    checkProjectReload(window, adapter, series, temp, selected);
                },
                Qt::SingleShotConnection
            );
            adapter->LoadProject(QUrl::fromLocalFile(corrupt.fileName()));
        },
        Qt::SingleShotConnection
    );
}

// Exercise the deployed QML, OpenGL context, vtk-dicom and all three slice pipelines.
inline void runViewerSmokeTest(QObject* root, const QString& series)
{
    checkSingleDicomFile(series);
    using UI::Adapters::SegmentationAdapter;
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* adapter = root->findChild<SegmentationAdapter*>();
    if (!window || !adapter)
    {
        qFatal("Viewer window or segmentation adapter was not created");
    }

    QTimer::singleShot(45000, window, [] {
        qCritical("Timed out waiting for the synthetic CT to render");
        QCoreApplication::exit(1);
    });
    QObject::connect(
        adapter,
        &SegmentationAdapter::errorOccurred,
        window,
        [window](const QString& error) {
            if (window->property("expectProjectError").toBool())
            {
                return;
            }
            qCritical() << error;
            QCoreApplication::exit(1);
        }
    );
    QObject::connect(
        adapter,
        &SegmentationAdapter::volumeOpened,
        window,
        [window, adapter, series](const QVariantList& size) {
            if (size != QVariantList{ 550, 550, 450 })
            {
                qCritical() << "Unexpected synthetic CT dimensions" << size;
                QCoreApplication::exit(1);
                return;
            }
            checkProjectRoundTrip(window, adapter, series);
        }
    );
    // Wait until all four VTK items have initialized on the render thread.
    QObject::connect(
        window,
        &QQuickWindow::frameSwapped,
        adapter,
        [adapter, series] {
            adapter->OpenDicom(QUrl::fromLocalFile(series).toString(), true);
        },
        Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection)
    );
    window->update();
}
