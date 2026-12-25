#pragma once

#include "UI/Adapters/SegmentationAdapter.hpp"
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMouseEvent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <vtkCamera.h>
#include <vtkDataArray.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

namespace Dicom::Viewer::Slicer
{
    struct SliceTestAccess
    {
        static void checkPosition(
            QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter, int x, int y, int z
        )
        {
            auto* context = QQmlEngine::contextForObject(window);
            const auto check = [context](const char* name, AbstractSliceItem* item, int expected) {
                auto* pane = context->objectForName(name);
                if (!pane || pane->property("slice") != expected)
                {
                    qFatal("Wrong slider position in %s", name);
                }
                // Queue after OnSliderChanged and check the synthetic CT ramp at (0, 0).
                item->dispatch_async([=](vtkRenderWindow*, QQuickVtkItem::vtkUserData) {
                    auto* data = item->GetData();
                    const int axis = static_cast<int>(data->projectionType);
                    const auto voxel = 100 + 2 * (axis + 1) * expected - 1024;
                    auto* image = data->itkToVtkOriginal->GetOutput();
                    if (data->sliceNumber != expected ||
                        image->GetScalarComponentAsDouble(0, 0, 0, 0) != voxel)
                    {
                        qFatal("Wrong CT slice in %s", name);
                    }
                });
            };
            check("axialPane", adapter->axialSlice(), z);
            check("coronalPane", adapter->coronalSlice(), y);
            check("sagittalPane", adapter->sagittalSlice(), x);
        }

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
                !adapter->canRedo() || adapter->canUndo() || adapter->modified() ||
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

inline void checkBrushExport(
    QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter, std::function<void()> resume
)
{
    using UI::Adapters::SegmentationAdapter;
    auto* context = QQmlEngine::contextForObject(window);
    auto* bar = context->objectForName("bar");
    auto* dialog = context->objectForName("exportDialog");
    auto* file = context->objectForName("exportFile");
    const auto temp = std::make_shared<QTemporaryDir>();
    const auto project = adapter->projectFile();
    const auto selected = adapter->labels()->activeLabel();
    const auto cancelled = temp->filePath("cancelled.nii.gz");
    if (!bar || !dialog || !file || !temp->isValid() ||
        !QMetaObject::invokeMethod(bar, "exportSegmentation") ||
        !dialog->property("visible").toBool() || !dialog->property("acceptEnabled").toBool() ||
        dialog->property("scope") != "active" || file->property("defaultSuffix") != "nii.gz" ||
        !QMetaObject::invokeMethod(dialog, "reject"))
    {
        qFatal("QML export dialog is not available for the active label");
    }
    // Exercise the file dialog binding without opening a native file chooser in CI.
    if (!file->setProperty("selectedFile", QUrl::fromLocalFile(cancelled)) ||
        !QMetaObject::invokeMethod(file, "accepted") || !adapter->busy() ||
        !adapter->exportRunning() || adapter->projectRunning() || window->close())
    {
        qFatal("The viewer did not start an export");
    }
    adapter->CancelExport();
    QObject::connect(
        adapter,
        &SegmentationAdapter::busyChanged,
        window,
        [=] {
            if (adapter->busy() || adapter->exportRunning() || QFile::exists(cancelled) ||
                !adapter->modified() || !adapter->canUndo() || adapter->projectFile() != project)
            {
                qFatal("Cancelled export changed the project or published a file");
            }
            auto* form =
                QQmlEngine::contextForObject(dialog->property("contentItem").value<QObject*>());
            auto* format = form ? form->objectForName("format") : nullptr;
            auto* selection = form ? form->objectForName("selection") : nullptr;
            const auto destination = QUrl::fromLocalFile(temp->path());
            // FolderDialog only exposes selectedFolder after opening a platform chooser.
            if (!format || !selection || !QMetaObject::invokeMethod(bar, "exportSegmentation") ||
                !format->setProperty("currentIndex", 3) ||
                !selection->setProperty("currentIndex", 1) ||
                file->property("defaultSuffix") != "ply" ||
                dialog->property("scope") != "visible" || dialog->property("single").toBool() ||
                !QMetaObject::invokeMethod(dialog, "reject") ||
                !QMetaObject::invokeMethod(
                    window, "exportSegmentation", Q_ARG(QUrl, destination)
                ) ||
                !adapter->exportRunning())
            {
                qFatal("QML did not start a batch PLY export");
            }
            const auto path =
                temp->filePath(QString("segmentation-ply/label-%1.ply").arg(selected));
            QObject::connect(
                adapter,
                &SegmentationAdapter::busyChanged,
                window,
                [=] {
                    if (adapter->busy() || adapter->exportRunning() || !temp->isValid() ||
                        QFileInfo(path).size() <= 0 || !adapter->modified() ||
                        !adapter->canUndo() || adapter->canRedo() || adapter->tool() != 1 ||
                        adapter->projectFile() != project ||
                        adapter->labels()->activeLabel() != selected)
                    {
                        qFatal("Brush export lost pending edits, history or project state");
                    }
                    qInfo("Brush export cancelled and retried");
                    resume();
                },
                Qt::SingleShotConnection
            );
        },
        Qt::SingleShotConnection
    );
}

inline void sendViewerMouseEvent(QQuickWindow* window, QPointF pos, QEvent::Type type)
{
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, pos, window->mapToGlobal(pos), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &event);
}

inline void checkToothFocus(
    QQuickWindow* window, UI::Adapters::SegmentationAdapter* adapter, std::function<void()> resume
)
{
    using Dicom::Viewer::Slicer::SliceTestAccess;
    using UI::Adapters::SegmentationAdapter;
    const auto selected = adapter->labels()->activeLabel();
    for (auto* button : window->findChildren<QQuickItem*>())
    {
        if (button->property("toothClass").toInt() != 6)
        {
            continue;
        }
        // Move away from the first brush stroke, then click the deployed tooth delegate.
        if (!QMetaObject::invokeMethod(
                window, "showSlices", Q_ARG(int, 10), Q_ARG(int, 20), Q_ARG(int, 30)
            ))
        {
            qFatal("Unable to set the initial slices");
        }
        adapter->labels()->select(0);
        const auto pos = button->mapToScene(button->boundingRect().center());
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonPress);
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonRelease);
        if (adapter->labels()->activeLabel() != selected)
        {
            qFatal("Single click did not select the tooth");
        }
        SliceTestAccess::checkPosition(window, adapter, 10, 20, 30);
        QObject::connect(
            adapter,
            &SegmentationAdapter::toothFocused,
            window,
            [=](int x, int y, int z) {
                if (z != 225 || x < 250 || y < 250 ||
                    adapter->labels()->activeLabel() != selected || !adapter->canUndo() ||
                    adapter->canRedo())
                {
                    qFatal("Double click did not focus the painted tooth on all three slices");
                }
                SliceTestAccess::checkPosition(window, adapter, x, y, z);
                qInfo("Tooth double click focused all three slices");
                resume();
            },
            Qt::SingleShotConnection
        );
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonPress);
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonDblClick);
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonRelease);
        return;
    }
    qFatal("Missing numbered tooth button");
}

inline void checkSurfacePick(
    QQuickWindow* window,
    UI::Adapters::SegmentationAdapter* adapter,
    std::function<void()> resume,
    int step = 0
)
{
    using UI::Adapters::SegmentationAdapter;
    auto* scene = adapter->mainScene();
    auto* labels = adapter->labels();
    const auto painted = labels->items().front().label;
    const QColor otherColor(0x22FE07);
    const auto center = scene->mapToScene(scene->boundingRect().center());
    const auto click = [window](QPointF pos) {
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonPress);
        sendViewerMouseEvent(window, pos, QEvent::MouseButtonRelease);
    };
    if (step == 0)
    {
        // Keep a different label active while clicking the painted surface with each tool.
        labels->add(otherColor);
    }
    if (step < 5 && labels->activeLabel() != LabelMetaData::EncodeColor(otherColor))
    {
        qFatal("Unexpected selection after a 3D gesture at step %d", step);
    }
    switch (step)
    {
        case 0:
        case 1:
            adapter->setTool(step + 1); // Brush, then eraser.
            if (adapter->tool() != step + 1)
            {
                qFatal("Could not activate editing tool");
            }
            click(center);
            break;
        case 2:
            adapter->setTool(0);
            click(scene->mapToScene({ 3, scene->height() - 3 }));
            break;
        case 3:
            // ResetCamera centers the first surface. End a drag on it.
            sendViewerMouseEvent(window, center - QPointF(40, 0), QEvent::MouseButtonPress);
            sendViewerMouseEvent(window, center, QEvent::MouseMove);
            sendViewerMouseEvent(window, center, QEvent::MouseButtonRelease);
            break;
        case 4:
            click(center);
            break;
        default:
            if (labels->activeLabel() != painted || adapter->tool() != 0)
            {
                qFatal("Navigate click did not select the painted label");
            }
            Dicom::Viewer::Slicer::SliceTestAccess::checkPosition(window, adapter, 275, 275, 225);
            qInfo("3D picking respected brush, eraser, background, camera drag and navigation");
            checkToothFocus(window, adapter, [=] {
                adapter->Undo(); // Remove the extra label before undoing the brush stroke.
                QObject::connect(
                    adapter,
                    &SegmentationAdapter::busyChanged,
                    window,
                    resume,
                    Qt::SingleShotConnection
                );
            });
            return;
    }
    // Drain both the VTK event and its queued selection before checking the result.
    scene->dispatch_async([=](vtkRenderWindow*, QQuickVtkItem::vtkUserData) {
        if (step == 3)
        {
            auto* camera = scene->sceneData->_renderer->GetActiveCamera();
            if (std::abs(camera->GetDirectionOfProjection()[0]) < 0.01)
            {
                qFatal("Dragging did not rotate the 3D camera");
            }
        }
        QMetaObject::invokeMethod(
            window,
            [=] {
                checkSurfacePick(window, adapter, resume, step + 1);
            },
            Qt::QueuedConnection
        );
    });
}

inline void checkBrushHistory(
    QQuickWindow* window,
    UI::Adapters::SegmentationAdapter* adapter,
    const QString& series,
    int shape = 0
)
{
    using UI::Adapters::SegmentationAdapter;
    if (adapter->modified() || adapter->canUndo() || (shape && !adapter->canRedo()))
    {
        qFatal("One undo did not restore the clean project after a brush stroke");
    }
    if (shape == static_cast<int>(Backend::Overlay::PaintbrushSettings::BrushMode::COUNT))
    {
        qInfo("All brush modes restored the saved state");
        checkImportCancellation(window, adapter, series);
        return;
    }
    adapter->setBrushShape(shape);
    adapter->setBrushRadius(4);
    adapter->setTool(1);
    // Let the main scene configure the interactor before sending events to the slice.
    QObject::connect(
        window,
        &QQuickWindow::frameSwapped,
        window,
        [=] {
            auto* item = adapter->axialSlice();
            item->dispatch_async([=](vtkRenderWindow* view, QQuickVtkItem::vtkUserData) {
                const auto style = item->GetData()->GetPaintStyle();
                const auto* size = view->GetSize();
                const int x = size[0] / 2;
                const int y = size[1] / 2;
                view->GetInteractor()->SetEventPosition(x, y);
                style->OnLeftButtonDown();
                // On small displays a five-pixel jump leaves a gap at the 3D pick target.
                for (int dx = 1; dx <= 5; ++dx)
                {
                    view->GetInteractor()->SetEventPosition(x + dx, y);
                    style->OnMouseMove();
                }
                style->OnLeftButtonUp();
                QMetaObject::invokeMethod(
                    window,
                    [=] {
                        if (!adapter->modified() || !adapter->canUndo() || adapter->canRedo() ||
                            !window->property("historyShortcutsEnabled").toBool())
                        {
                            qFatal("Brush %d did not enable undo", shape);
                        }
                        const auto undo = [=] {
                            adapter->Undo();
                            QObject::connect(
                                adapter,
                                &SegmentationAdapter::busyChanged,
                                window,
                                [=] {
                                    checkBrushHistory(window, adapter, series, shape + 1);
                                },
                                Qt::SingleShotConnection
                            );
                        };
                        if (shape == 0)
                        {
                            checkBrushExport(window, adapter, [=] {
                                checkSurfacePick(window, adapter, undo);
                            });
                        }
                        else
                        {
                            undo();
                        }
                    },
                    Qt::QueuedConnection
                );
            });
        },
        Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection)
    );
    window->update();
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
            if (adapter->modified() || adapter->busy() || !adapter->ready() || adapter->canUndo() ||
                adapter->canRedo() || adapter->labels()->activeLabel() != selected ||
                adapter->labels()->activeItem().value("caption") != "Saved label")
            {
                qFatal("Project load did not restore the selected label");
            }
            qInfo("Synthetic segmentation project restored");
            QObject::connect(
                adapter,
                &SegmentationAdapter::toothEmpty,
                window,
                [=] {
                    Dicom::Viewer::Slicer::SliceTestAccess::checkPosition(
                        window, adapter, 275, 275, 225
                    );
                    checkBrushHistory(window, adapter, series);
                },
                Qt::SingleShotConnection
            );
            adapter->FocusTooth(selected);
        },
        Qt::SingleShotConnection
    );
}

// The failed load must leave the deletion undoable. Cross the saved state in both directions.
inline void checkProjectHistory(
    QQuickWindow* window,
    UI::Adapters::SegmentationAdapter* adapter,
    const QString& series,
    const std::shared_ptr<QTemporaryDir>& temp,
    int selected,
    int step = 0
)
{
    using UI::Adapters::SegmentationAdapter;
    const bool restored = step % 2 != 0;
    if (adapter->busy() || !adapter->canUndo() || adapter->canRedo() != restored ||
        adapter->modified() == restored ||
        adapter->labels()->activeLabel() != (restored ? selected : 0) ||
        (restored && adapter->labels()->activeItem().value("caption") != "Saved label"))
    {
        qFatal("Incorrect undo/redo or saved state at step %d", step);
    }
    if (step == 3)
    {
        qInfo("Undo and redo crossed the saved project state");
        adapter->labels()->rename(selected, "Unsaved branch");
        checkProjectReload(window, adapter, series, temp, selected);
        return;
    }
    auto* context = QQmlEngine::contextForObject(window);
    auto* shortcut = context->objectForName(restored ? "redoShortcut" : "undoShortcut");
    if (!shortcut || !shortcut->property("enabled").toBool() ||
        !QMetaObject::invokeMethod(shortcut, "activated"))
    {
        qFatal("QML history shortcut unavailable at step %d", step);
    }
    if (!adapter->busy() || window->close())
    {
        qFatal("The viewer allowed closing during a history command");
    }
    QObject::connect(
        adapter,
        &SegmentationAdapter::busyChanged,
        window,
        [window, adapter, series, temp, selected, step] {
            checkProjectHistory(window, adapter, series, temp, selected, step + 1);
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
    if (!temp->isValid() || adapter->modified() || !selected || adapter->canUndo() ||
        adapter->canRedo())
    {
        qFatal("Invalid initial project state");
    }
    // Give the brush fixture a tooth class distinct from its palette ID.
    auto labels = adapter->labels()->items();
    labels.front().isTooth = true;
    labels.front().toothClass = 6;
    adapter->labels()->replace(std::move(labels), selected);
    adapter->labels()->rename(selected, "Saved label");
    auto* context = QQmlEngine::contextForObject(window);
    auto* discard = context ? context->objectForName("discardDialog") : nullptr;
    if (window->close() || !discard || !discard->property("visible").toBool() ||
        window->property("historyShortcutsEnabled").toBool() ||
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
            if (adapter->modified() || adapter->busy() || adapter->projectFile() != url ||
                !adapter->canUndo() || adapter->canRedo())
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
                    checkProjectHistory(window, adapter, series, temp, selected);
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

    QTimer::singleShot(45000, window, [adapter] {
        qCritical() << "Timed out waiting for the synthetic CT to render. Ready" << adapter->ready()
                    << "busy" << adapter->busy() << adapter->dentalStatus();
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
