#pragma once

#include "UI/Adapters/SegmentationAdapter.hpp"
#include <QCoreApplication>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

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
        adapter, &SegmentationAdapter::volumeOpened, window, [window](const QVariantList& size) {
            if (size != QVariantList{ 32, 24, 8 })
            {
                qCritical() << "Unexpected synthetic CT dimensions" << size;
                QCoreApplication::exit(1);
                return;
            }
            QObject::connect(window, &QQuickWindow::frameSwapped, window, [] {
                qInfo("Synthetic DICOM series rendered");
                QCoreApplication::quit();
            }, Qt::QueuedConnection);
            window->update();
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
