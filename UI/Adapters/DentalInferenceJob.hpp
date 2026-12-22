#pragma once
#include "Backend/Segmentation/ManualSegmentationManager.hpp"
#include "Backend/Segmentation/PulpSegmentation.hpp"
#include <QObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <thread>
#include <functional>

// GUI-thread controller. IO runs in a joined worker; inference is a killable
// native process. No mutable image data or VTK objects are shared with it.
class DentalInferenceJob final : public QObject
{
    Q_OBJECT
public:
    using Image = SegmentationMask::ImageType3D;
    using Mask = SegmentationMask::RLE3Type;
    explicit DentalInferenceJob(QObject* parent = nullptr);
    ~DentalInferenceJob() override;
    void start(Image::Pointer snapshot, QString modelDirectory, QString device);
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
        Teeth,
        TeethAndPulp,
        Pulp
    };
    void startPython(Image::Pointer snapshot, QString device, Kind kind, LabelMetaData pulp);
    void submitPython(const QString& program, const QStringList& arguments, const QByteArray& job);
    void pythonStopped(QProcess* worker, const QString& error);
    void retirePython();
    void finish(Mask::Pointer mask, QString error);
    void loadResult(QString path);
    void join();
    void stopProcess(QProcess& process);
    QProcess process_;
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
    LabelMetaData pulpLabel_;
    PulpCrops pulpCrops_;
};
