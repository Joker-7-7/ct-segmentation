#include "DentalInferenceJob.hpp"
#include <QCoreApplication>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <itkImageFileWriter.h>
#include <itkImageFileReader.h>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace
{
    QDir applicationResources()
    {
        const QDir application(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
        if (application.path().endsWith("/Contents/MacOS"))
        {
            return QDir(QDir::cleanPath(application.filePath("../Resources")));
        }
#endif
        return application;
    }

    QString dentalModelDirectory()
    {
        const QString bundled = applicationResources().filePath("dental-model");
#ifdef Q_OS_MACOS
        // Model weights are optional and can be added without modifying the signed bundle.
        if (!QFileInfo::exists(QDir(bundled).filePath("dental.onnx")))
        {
            return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                .filePath("dental-model");
        }
#endif
        return bundled;
    }
}

DentalInferenceJob::DentalInferenceJob(QObject* parent) :
    QObject(parent)
{
    pythonIdle_.setSingleShot(true);
    pythonIdle_.setTimerType(Qt::PreciseTimer);
    pythonIdle_.setInterval(std::chrono::minutes{ 2 });
    connect(&pythonIdle_, &QTimer::timeout, this, &DentalInferenceJob::retirePython);
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] {
        while (process_.canReadLine())
        {
            const auto line = process_.readLine().trimmed();
            if (progress && cancelled_ == false && line.isEmpty() == false)
            {
                progress(QString::fromUtf8(line));
            }
        }
    });
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        processError_ += QString::fromUtf8(process_.readAllStandardError());
        processError_ = processError_.right(8192);
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            finish({}, process_.errorString());
        }
    });
    connect(
        &process_,
        qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
        this,
        [this](int code, QProcess::ExitStatus status) {
            if (active_ == false)
            {
                return;
            }
            if (cancelled_)
            {
                finish({}, {});
                return;
            }
            processError_ += QString::fromUtf8(process_.readAllStandardError());
            if (status != QProcess::NormalExit || code != 0)
            {
                finish(
                    {},
                    QString("Segmentation failed (exit %1).\n%2")
                        .arg(code)
                        .arg(processError_.right(8192))
                );
                return;
            }
            loadResult(directory_->filePath("output.nii.gz"));
        }
    );
}

DentalInferenceJob::~DentalInferenceJob()
{
    disconnect(&process_, nullptr, this, nullptr);
    if (process_.state() != QProcess::NotRunning)
    {
        stopProcess(process_);
        process_.waitForFinished(-1);
    }
    if (pythonWorker_)
    {
        disconnect(pythonWorker_, nullptr, this, nullptr);
        stopProcess(*pythonWorker_);
        pythonWorker_->waitForFinished(-1);
    }
    join(); // queued callbacks are discarded when QObject is destroyed
}

void DentalInferenceJob::join()
{
    if (io_.joinable())
    {
        io_.join();
    }
}

void DentalInferenceJob::stopProcess(QProcess& process)
{
    if (process.state() == QProcess::NotRunning)
    {
        return;
    }
#ifdef Q_OS_WIN
    if (&process == pythonWorker_ && process.processId() > 0)
    {
        QProcess::execute(
            "taskkill", { "/PID", QString::number(process.processId()), "/T", "/F" }
        );
    }
#endif
    if (process.state() != QProcess::NotRunning)
    {
        process.kill();
    }
}

std::vector<LabelMetaData> DentalInferenceJob::labels()
{
    // Use existing palette identities so imported structures remain editable.
    const auto makeLabel = [](QRgb rgb, const char* name, bool isTooth = false) {
        const QColor color(rgb);
        return LabelMetaData{
            LabelMetaData::EncodeColor(color), QString::fromLatin1(name), color, true, isTooth
        };
    };
    return { makeLabel(0xF1BFC1, "Upper Skull"),
             makeLabel(0xC4DAF1, "Mandible"),
             makeLabel(0xFEE188, "Upper Teeth", true),
             makeLabel(0xFEF0C0, "Lower Teeth", true),
             makeLabel(0xD26958, "Mandibular canal") };
}

std::vector<LabelMetaData> DentalInferenceJob::resultLabels() const
{
    if (isPulp())
    {
        return { pulpLabel_ };
    }
    if (!isToothSeg())
    {
        return labels();
    }
    std::vector<LabelMetaData> result;
    std::set<unsigned short> used;
    const auto& palette = LabelMetaData::Palette();
    for (std::size_t i = 10; i < palette.size() && result.size() < 32; ++i)
    {
        const auto id = LabelMetaData::EncodeColor(palette[i]);
        if (id != 0 && used.insert(id).second)
        {
            const int toothClass = static_cast<int>(result.size()) + 1;
            result.push_back(
                { id,
                  QString("%1 tooth class %2")
                      .arg(toothClass <= 16 ? QStringLiteral("Upper") : QStringLiteral("Lower"))
                      .arg(toothClass),
                  palette[i],
                  true,
                  true,
                  toothClass }
            );
        }
    }
    if (result.size() != 32)
    {
        throw std::runtime_error("The label palette cannot represent 32 teeth");
    }
    return result;
}

DentalInferenceJob::Image::Pointer DentalInferenceJob::copyGeometry(const Image& source)
{
    // CopyInformation includes the largest region without sharing the pixel buffer or pipeline.
    auto geometry = Image::New();
    geometry->CopyInformation(&source);
    return geometry;
}

void DentalInferenceJob::importToothSegMask(Image::Pointer geometry, QString path)
{
    if (active_)
    {
        return;
    }
    active_ = true;
    cancelled_ = false;
    kind_ = Kind::Teeth;
    processError_.clear();
    if (geometry == nullptr || QFileInfo::exists(path) == false)
    {
        finish({}, "ToothSeg mask file is missing.");
        return;
    }
    geometry_ = std::move(geometry);
    loadResult(std::move(path));
}

void DentalInferenceJob::start(Image::Pointer snapshot, QString modelDirectory, QString device)
{
    if (active_)
    {
        return;
    }
    active_ = true;
    cancelled_ = false;
    kind_ = Kind::WholeCt;
    retirePython();
    processError_.clear();
    try
    {
        QString program = QCoreApplication::applicationDirPath() + "/DentalInference";
#ifdef Q_OS_WIN
        program += ".exe";
#endif
        if (modelDirectory.isEmpty())
        {
            modelDirectory = dentalModelDirectory();
        }
        if (snapshot == nullptr)
        {
            finish({}, "No CT volume is available.");
            return;
        }
        if (!QFileInfo(program).isExecutable())
        {
            finish(
                {},
                "DentalInference is missing. Build with SEGMENTATION_BUILD_DENTAL_INFERENCE=ON."
            );
            return;
        }
        for (const auto* file : { "dental.onnx", "plans.json", "dataset.json", "gaussian.bin" })
        {
            if (QFileInfo::exists(QDir(modelDirectory).filePath(file)) == false)
            {
                finish(
                    {}, QString("Missing model file: %1").arg(QDir(modelDirectory).filePath(file))
                );
                return;
            }
        }
        directory_ =
            std::make_unique<QTemporaryDir>(QDir::tempPath() + "/DentalSegmentator-XXXXXX");
        if (directory_->isValid() == false)
        {
            finish({}, "Cannot create a temporary inference directory.");
            return;
        }
        if (progress)
        {
            progress("Preparing CT...");
        }
        geometry_ = copyGeometry(*snapshot);
        const auto input = directory_->filePath("input.nii"),
                   output = directory_->filePath("output.nii.gz");
        join();
        io_ = std::thread([this, snapshot, input, output, program, modelDirectory, device] {
            QString error;
            try
            {
                auto writer = itk::ImageFileWriter<Image>::New();
                writer->SetFileName(input.toStdString());
                writer->SetInput(snapshot);
                writer->Update();
            }
            catch (const std::exception& e)
            {
                error = QString::fromUtf8(e.what());
            }
            QMetaObject::invokeMethod(
                this,
                [this, error, input, output, program, modelDirectory, device] {
                    join();
                    if (cancelled_ || error.isEmpty() == false)
                    {
                        finish({}, error);
                        return;
                    }
                    process_.start(program, { input, output, modelDirectory, device });
                },
                Qt::QueuedConnection
            );
        });
    }
    catch (const std::exception& e)
    {
        finish({}, QString::fromUtf8(e.what()));
    }
}

PulpCrops DentalInferenceJob::takePulpCrops()
{
    PulpCrops crops;
    crops.swap(pulpCrops_);
    return crops;
}

void DentalInferenceJob::startToothSeg(Image::Pointer snapshot, QString device, bool withPulp)
{
    startPython(
        std::move(snapshot), std::move(device), withPulp ? Kind::TeethAndPulp : Kind::Teeth, {}
    );
}

void DentalInferenceJob::startPulp(PulpInput input, QString device)
{
    startPython(std::move(input.image), std::move(device), Kind::Pulp, std::move(input.label));
}

void DentalInferenceJob::startPython(
    Image::Pointer snapshot, QString device, Kind kind, LabelMetaData pulp
)
{
    if (active_)
    {
        return;
    }
    active_ = true;
    cancelled_ = false;
    kind_ = kind;
    pulpLabel_ = std::move(pulp);
    processError_.clear();
    try
    {
        const QString sourceDirectory = applicationResources().filePath("toothseg-source");
        const QString script = QDir(sourceDirectory).filePath("scripts/toothseg_bootstrap.py");
        const QString appData =
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const QString cache = QDir(appData).filePath("ToothSeg");
        QStringList arguments;
#ifdef Q_OS_WIN
        QString python = QStandardPaths::findExecutable("python");
        if (python.isEmpty())
        {
            python = QStandardPaths::findExecutable("py");
            arguments << "-3";
        }
#elif defined(Q_OS_MACOS)
        // Finder has a minimal PATH. Only run an explicitly provisioned environment.
        const QString python = QDir(cache).filePath("python/bin/python");
        if (!QFileInfo(python).isExecutable())
        {
            finish({}, QString("ToothSeg needs an optional Python environment at %1. See README.")
                           .arg(python));
            return;
        }
#else
        const QString python = QStandardPaths::findExecutable("python3");
#endif
        if (snapshot == nullptr || python.isEmpty() || QFileInfo::exists(script) == false ||
            appData.isEmpty())
        {
            finish({}, "ToothSeg source or Python is missing. Check the application deployment.");
            return;
        }
        directory_ = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/ToothSeg-XXXXXX");
        if (directory_->isValid() == false)
        {
            finish({}, "Cannot create a temporary inference directory.");
            return;
        }
        geometry_ = copyGeometry(*snapshot);
        const QString input = directory_->filePath("input.nii");
        arguments << "-B" << "-u" << script << "--serve" << "--source" << sourceDirectory << "--cache"
                  << cache;
        const auto mode = isPulp() ? "pulp" : (kind == Kind::TeethAndPulp ? "combined" : "teeth");
        const QJsonObject request{ { "directory", directory_->path() },
                                   { "mode", mode },
                                   { "device", device } };
        const auto job = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
        if (progress)
        {
            progress(
                isPulp() ? "Writing tooth crop for EndoPlanner..." : "Writing CT for ToothSeg..."
            );
        }
        join();
        io_ = std::thread([this, snapshot, input, python, arguments, job] {
            QString error;
            try
            {
                auto writer = itk::ImageFileWriter<Image>::New();
                writer->SetFileName(input.toStdString());
                writer->SetInput(snapshot);
                writer->Update();
            }
            catch (const std::exception& e)
            {
                error = QString::fromUtf8(e.what());
            }
            QMetaObject::invokeMethod(
                this,
                [this, error, python, arguments, job] {
                    join();
                    if (cancelled_ || error.isEmpty() == false)
                    {
                        finish({}, error);
                        return;
                    }
                    submitPython(python, arguments, job);
                },
                Qt::QueuedConnection
            );
        });
    }
    catch (const std::exception& e)
    {
        finish({}, QString::fromUtf8(e.what()));
    }
}

void DentalInferenceJob::retirePython()
{
    pythonIdle_.stop();
    if (pythonWorker_)
    {
        // EOF releases the interpreter. A new job can start while this one shuts down.
        pythonWorker_->closeWriteChannel();
        pythonWorker_ = nullptr;
    }
}

void DentalInferenceJob::pythonStopped(QProcess* worker, const QString& error)
{
    worker->deleteLater();
    if (worker != pythonWorker_)
    {
        return;
    }
    pythonWorker_ = nullptr;
    pythonIdle_.stop();
    if (pythonPending_)
    {
        pythonPending_ = false;
        processError_ += QString::fromUtf8(worker->readAllStandardError());
        finish({}, cancelled_ ? QString{} : error + "\n" + processError_.right(8192));
    }
}

void DentalInferenceJob::submitPython(
    const QString& program, const QStringList& arguments, const QByteArray& job
)
{
    pythonIdle_.stop();
    pythonPending_ = true;
    if (!pythonWorker_)
    {
        auto* worker = new QProcess(this);
        pythonWorker_ = worker;
        connect(worker, &QProcess::readyReadStandardOutput, this, [this, worker] {
            const auto prefix = QByteArrayLiteral("TOOTHSEG_PROGRESS ");
            while (worker->canReadLine())
            {
                const auto line = worker->readLine().trimmed();
                if (worker != pythonWorker_ || !pythonPending_ || cancelled_)
                {
                    continue;
                }
                if (line == "TOOTHSEG_DONE")
                {
                    pythonPending_ = false;
                    pythonIdle_.start();
                    loadResult(directory_->filePath("output.nii.gz"));
                }
                else if (progress && line.startsWith(prefix))
                {
                    progress(QString::fromUtf8(line.mid(prefix.size())));
                }
            }
        });
        connect(worker, &QProcess::readyReadStandardError, this, [this, worker] {
            const auto message = QString::fromUtf8(worker->readAllStandardError());
            if (worker == pythonWorker_ && pythonPending_)
            {
                processError_ = (processError_ + message).right(8192);
            }
        });
        connect(worker, &QProcess::errorOccurred, this, [this, worker](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
            {
                pythonStopped(worker, worker->errorString());
            }
            else if (error == QProcess::WriteError && worker == pythonWorker_)
            {
                stopProcess(*worker);
            }
        });
        connect(worker, &QProcess::finished, this, [this, worker](int code) {
            pythonStopped(worker, QString("Segmentation worker stopped (exit %1).").arg(code));
        });
        worker->start(program, arguments);
    }
    auto* worker = pythonWorker_;
    if (worker && worker->write(job) != job.size() && pythonWorker_ == worker)
    {
        stopProcess(*worker);
    }
}

void DentalInferenceJob::cancel()
{
    if (active_ == false)
    {
        return;
    }
    cancelled_ = true;
    if (process_.state() != QProcess::NotRunning)
    {
        stopProcess(process_);
    }
    if (pythonPending_ && pythonWorker_)
    {
        stopProcess(*pythonWorker_);
    }
    if (progress)
    {
        progress("Cancelling...");
    }
}

void DentalInferenceJob::finish(Mask::Pointer mask, QString error)
{
    if (active_ == false)
    {
        return;
    }
    join();
    active_ = false;
    if (kind_ != Kind::TeethAndPulp || !mask || cancelled_)
    {
        pulpCrops_.clear();
    }
    geometry_ = nullptr;
    directory_.reset();
    if (completed)
    {
        completed(mask, std::move(error), cancelled_);
    }
}

void DentalInferenceJob::loadResult(QString path)
{
    if (progress)
    {
        progress("Loading segmentation...");
    }
    const auto source = geometry_;
    std::vector<LabelMetaData> metadata;
    try
    {
        metadata = resultLabels();
    }
    catch (const std::exception& e)
    {
        finish({}, QString::fromUtf8(e.what()));
        return;
    }
    join();
    const bool withPulp = kind_ == Kind::TeethAndPulp;
    io_ = std::thread([this,
                       path = std::move(path),
                       source,
                       metadata = std::move(metadata),
                       withPulp] {
        QString error;
        Mask::Pointer result;
        PulpCrops crops;
        std::array<bool, 33> found{};
        auto readMask = [&](const QString& file, bool crop) {
            using LabelImage = itk::Image<unsigned short, 3>;
            auto reader = itk::ImageFileReader<LabelImage>::New();
            reader->SetFileName(file.toStdString());
            reader->Update();
            const auto image = reader->GetOutput();
            const auto region = image->GetLargestPossibleRegion();
            auto origin = source->GetOrigin();
            if (crop)
            {
                // Snap NIfTI float coordinates to the original CT grid after validating them.
                Image::IndexType first;
                if (!source->TransformPhysicalPointToIndex(image->GetOrigin(), first) ||
                    !source->GetLargestPossibleRegion().IsInside(
                        Image::RegionType(first, region.GetSize())
                    ))
                {
                    throw std::runtime_error("EndoPlanner returned a crop outside the CT.");
                }
                source->TransformIndexToPhysicalPoint(first, origin);
            }
            else if (region != source->GetLargestPossibleRegion())
            {
                throw std::runtime_error("Inference mask dimensions do not match the CT");
            }
            for (int a = 0; a < 3; ++a)
            {
                if (std::abs(image->GetSpacing()[a] - source->GetSpacing()[a]) > 1e-5 ||
                    std::abs(image->GetOrigin()[a] - origin[a]) > 1e-3)
                {
                    throw std::runtime_error("Inference mask geometry does not match the CT");
                }
                for (int b = 0; b < 3; ++b)
                {
                    if (std::abs(image->GetDirection()[a][b] - source->GetDirection()[a][b]) > 1e-5)
                    {
                        throw std::runtime_error("Inference mask orientation does not match the CT"
                        );
                    }
                }
            }
            const auto size = region.GetSize();
            const auto start = region.GetIndex();
            if (size[0] > std::numeric_limits<unsigned short>::max())
            {
                throw std::runtime_error("CT rows exceed the mask format capacity");
            }
            auto mask = Mask::New();
            mask->CopyInformation(source);
            mask->SetOrigin(origin);
            mask->SetRegions(region);
            mask->Allocate(true);
            mask->SetOnTheFlyCleanup(true);
            const auto pixels = image->GetBufferPointer();
            for (std::size_t z = 0; z < size[2]; ++z)
            {
                for (std::size_t y = 0; y < size[1]; ++y)
                {
                    Mask::BufferType::IndexType index;
                    index[0] = start[1] + y;
                    index[1] = start[2] + z;
                    auto& line = mask->GetBuffer()->GetPixel(index);
                    line.clear();
                    for (std::size_t x = 0; x < size[0]; ++x)
                    {
                        const auto value = pixels[(z * size[1] + y) * size[0] + x];
                        if (value > (crop ? 1 : metadata.size()))
                        {
                            throw std::runtime_error(
                                "Inference returned an unknown anatomical label"
                            );
                        }
                        const unsigned short mapped =
                            crop || !value ? value : metadata[value - 1].label;
                        if (line.empty() == false && line.back().second == mapped)
                        {
                            ++line.back().first;
                        }
                        else
                        {
                            line.emplace_back(1, mapped);
                            if (withPulp && !crop)
                            {
                                found[value] = true;
                            }
                        }
                    }
                }
            }
            return mask;
        };
        try
        {
            result = readMask(path, false);
            if (withPulp)
            {
                const auto directory = QFileInfo(path).dir();
                for (int toothClass = 1; toothClass <= 32; ++toothClass)
                {
                    if (found[toothClass])
                    {
                        const auto file =
                            directory.filePath(QString("pulp-%1.nii.gz").arg(toothClass));
                        crops.emplace(toothClass, readMask(file, true));
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            error = QString::fromUtf8(e.what());
            result = nullptr;
        }
        QMetaObject::invokeMethod(
            this,
            [this, result, error, crops = std::move(crops)]() mutable {
                pulpCrops_ = std::move(crops);
                finish(cancelled_ ? Mask::Pointer{} : result, error);
            },
            Qt::QueuedConnection
        );
    });
}
