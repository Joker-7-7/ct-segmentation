#include "Backend/SceneVtkItem.hpp"
#include "Backend/Layering/AxialSliceItem.hpp"

#include "Backend/Layering/CoronalSliceItem.hpp"
#include "Backend/Layering/SagittalSliceItem.hpp"

#include "UI/Adapters/SegmentationAdapter.hpp"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSurfaceFormat>

#include <QVTKRenderWindowAdapter.h>

#ifdef SEGMENTATION_BUILD_TESTS
#include "Tests/ViewerSmokeTest.hpp"
#endif

#ifdef Q_OS_WIN
extern "C"
{
    __declspec(dllexport) int NvOptimusEnablement = 1;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

using namespace Dicom::Viewer::Slicer;

int main(int argc, char* argv[])
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGLRhi);
    auto format = QVTKRenderWindowAdapter::defaultFormat();
#ifdef Q_OS_MACOS
    format.setVersion(4, 1); // Highest OpenGL version supported by macOS.
#else
    format.setVersion(4, 6);
#endif
    QSurfaceFormat::setDefaultFormat(format);

    QGuiApplication app(argc, argv);

    qmlRegisterType<SceneVtkItem>("Vtk", 1, 0, "SceneVtkItem");
    qmlRegisterType<AxialSliceItem>("Vtk", 1, 0, "AxialSliceItem");
    qmlRegisterType<CoronalSliceItem>("Vtk", 1, 0, "CoronalSliceItem");
    qmlRegisterType<SagittalSliceItem>("Vtk", 1, 0, "SagittalSliceItem");

    qmlRegisterUncreatableType<LabelListModel>(
        "Vtk", 1, 0, "LabelListModel", "Owned by SegmentationAdapter"
    );
    qmlRegisterType<UI::Adapters::SegmentationAdapter>("Vtk", 1, 0, "SegmentationAdapter");

    QQmlApplicationEngine engine;
    const QUrl url(QStringLiteral("qrc:/Gui/Main.qml"));
    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreated,
        &app,
        [url](QObject* obj, const QUrl& objUrl) {
            if (obj == nullptr && url == objUrl)
            {
                QCoreApplication::exit(-1);
            }
        },
        Qt::QueuedConnection
    );
    engine.load(url);
#ifdef SEGMENTATION_BUILD_TESTS
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == "--smoke-test" && !engine.rootObjects().isEmpty())
    {
        runViewerSmokeTest(engine.rootObjects().first(), args[2]);
    }
#endif

    return app.exec();
}
