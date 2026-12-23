#pragma once
#include "Backend/Segmentation/PulpSegmentation.hpp"

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>
#include <memory>
#include <thread>
#include <vector>

// GUI-thread controller. IO runs in a joined worker. Inference processes only
// see temporary files, never mutable image data or VTK objects.
class DentalInferenceJob final : public QObject
{
    Q_OBJECT
public:
    using Image = SegmentationMask::ImageType3D;
    using Mask = SegmentationMask::RLE3Type;
    explicit DentalInferenceJob(QObject* parent = nullptr);
    ~DentalInferenceJob() override;
    void start(
        Image::Pointer snapshot, QString modelDirectory, QString device, bool allStructures = false
    );
    void startToothSeg(Image::Pointer snapshot, QString device, bool withPulp = false);
    void startPulp(PulpInput input, QString device);
    static Image::Pointer copyGeometry(const Image& source);
    void importToothSegMask(Image::Pointer geometry, QString path);
    void cancel();
    bool isToothSeg() const
    {
        return kind_ == Kind::Teeth || kind_ == Kind::TeethAndPulp;
    }
    bool isPulp() const
    {
        return kind_ == Kind::Pulp;
    }
    static std::vector<LabelMetaData> labels();
    PulpCrops takePulpCrops();
    std::vector<LabelMetaData> resultLabels() const;
    std::function<void(Mask::Pointer, QString, bool)> completed;
    std::function<void(QString)> progress;

private:
    enum class Kind
    {
        WholeCt,
        AllStructures,
        Teeth,
        TeethAndPulp,
        Pulp
    };
    struct PythonRequest
    {
        QString program;
        QStringList arguments;
        QByteArray job;
    };
    void startJob(
        Image::Pointer snapshot,
        Kind kind,
        QString device,
        QString modelDirectory,
        LabelMetaData pulp
    );
    void configureNative(QString modelDirectory, const QString& device);
    void configurePython(const QString& device);
    void submitPython();
    std::vector<LabelMetaData> classLabels() const;
    bool withPulpCrops() const
    {
        return kind_ == Kind::TeethAndPulp || kind_ == Kind::AllStructures;
    }
    void pythonStopped(QProcess* worker, const QString& error);
    void retirePython();
    void finish(Mask::Pointer mask, QString error);
    void loadResult(QString path, bool anatomyStage = false);
    void join();
    void stopProcess(QProcess& process);
    QProcess process_;
    PythonRequest pythonRequest_;
    QProcess* pythonWorker_ = nullptr; // QObject child, retired on idle or failure.
    QTimer pythonIdle_;
    bool pythonPending_ = false;
    std::unique_ptr<QTemporaryDir> directory_;
    Image::ConstPointer geometry_;
    std::thread io_;
    QString processError_;
    bool active_ = false;
    bool cancelled_ = false;
    Kind kind_ = Kind::WholeCt;
    Mask::Pointer anatomy_;
    std::vector<LabelMetaData> mergedLabels_;
    LabelMetaData pulpLabel_;
    PulpCrops pulpCrops_;
};
