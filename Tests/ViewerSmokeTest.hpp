#pragma once

#include "UI/Adapters/SegmentationAdapter.hpp"
#include <QCoreApplication>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>
#include <QImage>
#include <vtkImageData.h>
#include <cmath>

namespace Dicom::Viewer::Slicer
{
    struct SliceTestAccess
    {
        static bool check(AbstractSliceData& data)
        {
            const int axis = static_cast<int>(data.projectionType);
            const int slice = data.sliceNumber;
            auto* volume = data.vtk2itk->GetOutput();
            auto* extracted = data.extractFilter->GetOutput();
            auto* original = data.itkToVtkOriginal->GetOutput();
            auto* displayed = data.actor->GetInput();
            int width = 550, height = axis == 2 ? 550 : 450;
            int errors[4] = {};
            QList<int> samples;
            for (int v = 0; v < height; ++v)
            {
                for (int u = 0; u < width; ++u)
                {
                    int x = axis == 0 ? slice : u;
                    int y = axis == 0 ? u : axis == 1 ? slice : v;
                    int z = axis == 2 ? slice : v;
                    float voxel = volume->GetPixel({ { x, y, z } });
                    float pixel = extracted->GetPixel({ { u, v } });
                    double value = original->GetScalarComponentAsDouble(u, v, 0, 0);
                    int gray = displayed->GetScalarComponentAsDouble(u, v, 0, 0);
                    errors[0] += voxel != x + 5 * (y + z) - 924;
                    errors[1] += pixel != voxel;
                    errors[2] += value != pixel;
                    errors[3] += std::abs(gray - (value + 1000) * 255 / 7000) > 1;
                    if (u == width / 2 && v % 48 == 0)
                    {
                        samples << voxel << pixel << gray;
                    }
                }
            }
            qInfo() << "axis" << axis << "slice" << slice << "ITK/VTK threads"
                    << data.extractFilter->GetNumberOfWorkUnits() << data.imgToColors_->GetNumberOfThreads()
                    << "errors volume/extract/bridge/actor" << errors[0] << errors[1] << errors[2] << errors[3]
                    << "samples" << samples;
            return !(errors[0] || errors[1] || errors[2] || errors[3]);
        }

        static bool compare(AbstractSliceData& data)
        {
            bool ok = check(data);
            data.SetSliceNumber(170);
            ok &= check(data);
            if (!ok)
            {
                data.imgToColors_->SetEnableSMP(false);
                data.imgToColors_->SetNumberOfThreads(1);
                data.SetSliceNumber(171);
                check(data);
                data.extractFilter->SetNumberOfWorkUnits(1);
                data.SetSliceNumber(172);
                check(data);
            }
            return ok;
        }
    };
}

// Exercise the deployed QML, OpenGL context, vtk-dicom and all three slice pipelines.
inline void runViewerSmokeTest(QObject* root, const QString& series)
{
    using UI::Adapters::SegmentationAdapter;
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* adapter = root->findChild<SegmentationAdapter*>();
    if (!window || !adapter)
    {
        qFatal("Viewer window or segmentation adapter was not created");
    }

    QTimer::singleShot(30000, window, [] {
        qCritical("Timed out waiting for the synthetic CT to render");
        QCoreApplication::exit(1);
    });
    QObject::connect(adapter, &SegmentationAdapter::errorOccurred, window, [](const QString& error) {
        qCritical() << error;
        QCoreApplication::exit(1);
    });
    QObject::connect(
        adapter, &SegmentationAdapter::volumeOpened, window, [window, adapter](const QVariantList& size) {
            if (size != QVariantList{ 550, 550, 450 })
            {
                qCritical() << "Unexpected synthetic CT dimensions" << size;
                QCoreApplication::exit(1);
                return;
            }
            adapter->mainScene()->dispatch_async([adapter, window](vtkRenderWindow*, QQuickVtkItem::vtkUserData) {
                bool ok = true;
                for (auto* item : {adapter->axialSlice(), adapter->coronalSlice(), adapter->sagittalSlice()})
                {
                    ok &= Dicom::Viewer::Slicer::SliceTestAccess::compare(*item->GetData());
                }
                QMetaObject::invokeMethod(window, [window, adapter, ok] {
                    QObject::connect(window, &QQuickWindow::frameSwapped, window, [window, adapter, ok] {
                        auto frame = window->grabWindow();
                        bool valid = ok;
                        for (auto* item : {adapter->axialSlice(), adapter->coronalSlice(), adapter->sagittalSlice()})
                        {
                            QList<int> samples;
                            for (int i = 5; i <= 15; ++i)
                            {
                                auto at = item->mapToScene({item->width()/2, item->height()*i/20});
                                auto p = (at * frame.devicePixelRatio()).toPoint();
                                samples << frame.pixelColor(p).red();
                            }
                            qInfo() << "displayed" << samples;
                            valid &= std::abs(samples.first() - samples.last()) > 30;
                        }
                        if (valid)
                            qInfo("Synthetic DICOM series rendered");
                        QCoreApplication::exit(valid ? 0 : 1);
                    }, Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
                    window->update();
                }, Qt::QueuedConnection);
            });
        }
    );
    // Wait until all four VTK items have initialized on the render thread.
    QObject::connect(
        window, &QQuickWindow::frameSwapped, adapter,
        [adapter, series] { adapter->OpenDicom(QUrl::fromLocalFile(series).toString(), true); },
        Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection)
    );
    window->update();
}
