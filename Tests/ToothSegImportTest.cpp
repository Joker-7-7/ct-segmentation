#include "UI/Adapters/DentalInferenceJob.hpp"
#include "Backend/Segmentation/InferenceMaskReader.hpp"
#include "Backend/Segmentation/MergeToothSeg.hpp"
#include "Backend/Segmentation/PulpSegmentation.hpp"
#include <QCoreApplication>
#include <QEventLoop>
#include <QPointer>
#include <QTemporaryDir>
#include <QTimer>
#include <itkImageFileReader.h>
#include <itkImageFileWriter.h>
#include <itkImageRegionConstIterator.h>
#include <array>
#include <iostream>
#include <set>
#include <stdexcept>

namespace
{
    using Image = DentalInferenceJob::Image;
    using Mask = DentalInferenceJob::Mask;
    using LabelImage = itk::Image<unsigned short, 3>;

    void Check(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    Mask::Pointer MakeMask()
    {
        auto mask = Mask::New();
        Mask::RegionType region;
        region.SetIndex({ { 1, 2, 3 } });
        region.SetSize({ { 10, 2, 1 } });
        mask->SetRegions(region);
        mask->Allocate(true);
        return mask;
    }

    void CheckMerge(const std::vector<LabelMetaData>& teeth)
    {
        auto labels = DentalInferenceJob::labels();
        const auto skull = labels[0].label;
        const auto mandible = labels[1].label;
        const auto canal = labels[4].label;
        const auto manual = teeth.front().label;
        labels[0].name = "Edited skull";
        labels[0].isVisible = false;
        labels[2].name = "Renamed group";
        labels.push_back({ manual, "Upper Teeth", teeth.front().color, false });
        labels.push_back({ teeth[2].label, "Old canals", teeth[2].color, true, false, 0, 3 });

        const Mask::BufferType::IndexType row{ { 2, 3 } }, other{ { 3, 3 } };
        auto current = MakeMask();
        const Mask::RLLine anatomy{ { 2, skull },    { 2, labels[2].label },
                                    { 1, mandible }, { 2, labels[3].label },
                                    { 1, canal },    { 1, manual },
                                    { 1, 0 } };
        current->GetBuffer()->GetPixel(row) = anatomy;
        auto pending = MakeMask();
        auto merged = teeth;
        const Mask::RLLine predicted{
            { 1, manual }, { 2, teeth[1].label }, { 3, 0 }, { 4, manual }
        };
        pending->GetBuffer()->GetPixel(row) = predicted;
        pending->GetBuffer()->GetPixel(other) = { { 10, teeth.back().label } };
        MergeToothSeg(*current, labels, *pending, merged);

        Check(merged.size() == 36, "Expected 32 teeth, two jaws, canal and manual label");
        Check(
            merged.front().label != manual && merged.front().toothClass == 1 &&
                merged.back().toothClass == 0,
            "Palette collision changed the ToothSeg class"
        );
        std::set<unsigned short> ids;
        for (const auto& item : merged)
        {
            Check(item.label && ids.insert(item.label).second, "Colliding merged labels");
            Check(item.label == LabelMetaData::EncodeColor(item.color), "Color and ID differ");
        }
        Check(
            merged[32].label == skull && merged[32].name == "Edited skull" &&
                !merged[32].isVisible && merged[33].label == mandible &&
                merged[34].label == canal && merged[35].label == manual &&
                merged[35].name == "Upper Teeth" && !merged[35].isVisible,
            "Preserved metadata changed"
        );
        const Mask::RLLine expected{ { 2, skull },
                                     { 1, merged[1].label },
                                     { 1, 0 },
                                     { 1, mandible },
                                     { 1, 0 },
                                     { 1, merged[0].label },
                                     { 1, canal },
                                     { 1, manual },
                                     { 1, merged[0].label } };
        Check(current->GetBuffer()->GetPixel(row) == anatomy, "Active mask changed");
        Check(pending->GetBuffer()->GetPixel(row) == expected, "Wrong overlap or tooth remapping");
        Check(
            pending->GetBuffer()->GetPixel(other) == Mask::RLLine{ { 10, merged[31].label } },
            "Missed tooth on background"
        );

        // Class 1 changed palette ID during the merge. Its pulp overlaps the mandibular
        // canal at offset 7 and must follow only the two remaining tooth voxels.
        auto crop = Mask::New();
        Mask::PointType cropOrigin;
        pending->TransformIndexToPhysicalPoint(pending->GetBufferedRegion().GetIndex(), cropOrigin);
        crop->SetOrigin(cropOrigin);
        crop->SetRegions(pending->GetBufferedRegion().GetSize());
        crop->Allocate(true);
        crop->GetBuffer()->GetPixel({ { 0, 0 } }) = { { 6, 0 }, { 2, 1 }, { 1, 0 }, { 1, 1 } };
        auto withPulp = merged;
        const auto layers = PreparePulpLayers(*pending, { { 1, crop } }, withPulp);
        const auto pulp = withPulp.back().label;
        Check(
            layers.size() == 1 && withPulp.back().pulpForTooth == 1 &&
                layers.at(pulp).mask->GetBuffer()->GetPixel(row) ==
                    Mask::RLLine{ { 6, 0 }, { 1, pulp }, { 2, 0 }, { 1, pulp } } &&
                pending->GetBuffer()->GetPixel(row) == expected,
            "Pulp did not follow the remapped tooth or changed the merged anatomy"
        );

        auto repeated = MakeMask();
        auto replacement = teeth;
        repeated->GetBuffer()->GetPixel(row) = { { 10, teeth[2].label } };
        MergeToothSeg(*pending, merged, *repeated, replacement);
        Check(replacement.size() == merged.size(), "Repeated import duplicated labels");
        Check(
            repeated->GetBuffer()->GetPixel(other) == Mask::RLLine{ { 10, 0 } },
            "Repeated import left stale tooth voxels"
        );
        const auto tooth = replacement[2].label;
        const Mask::RLLine refreshed{ { 2, skull }, { 2, tooth },  { 1, mandible }, { 2, tooth },
                                      { 1, canal }, { 1, manual }, { 1, tooth } };
        Check(
            repeated->GetBuffer()->GetPixel(row) == refreshed,
            "Repeated import changed preserved voxels or failed to compact runs"
        );

        auto expectFailure = [&](Mask::Pointer result) {
            auto candidates = teeth;
            try
            {
                MergeToothSeg(*current, labels, *result, candidates);
            }
            catch (const std::runtime_error&)
            {
                Check(current->GetBuffer()->GetPixel(row) == anatomy, "Failed merge changed mask");
                return;
            }
            throw std::runtime_error("Invalid merge succeeded");
        };
        expectFailure(MakeMask());
        auto blocked = MakeMask();
        blocked->GetBuffer()->GetPixel(row) = { { 2, manual }, { 8, 0 } };
        expectFailure(blocked);
        auto mismatch = MakeMask();
        mismatch->FillBuffer(manual);
        auto origin = mismatch->GetOrigin();
        origin[0] += 1;
        mismatch->SetOrigin(origin);
        expectFailure(mismatch);
        for (const auto& color : LabelMetaData::Palette())
        {
            const auto id = LabelMetaData::EncodeColor(color);
            if (id && ids.insert(id).second)
            {
                labels.push_back({ id, "Manual", color });
            }
        }
        labels.push_back({ merged[0].label, "Last free color", merged[0].color });
        auto crowded = MakeMask();
        crowded->FillBuffer(manual);
        expectFailure(crowded);
    }

    void CheckPulpCrop()
    {
        auto ct = Image::New();
        ct->SetRegions(Image::RegionType({ { 5, 6, 7 } }, { { 20, 14, 9 } }));
        const double spacing[] = { 0.5, 1, 1.5 };
        ct->SetSpacing(spacing);
        auto direction = ct->GetDirection();
        direction[0][0] = direction[1][1] = 0;
        direction[0][1] = -1;
        direction[1][0] = 1;
        ct->SetDirection(direction);
        ct->Allocate(true);
        ct->SetPixel({ { 11, 12, 11 } }, 1300);
        auto teeth = Mask::New();
        teeth->CopyInformation(ct);
        teeth->SetRegions(ct->GetBufferedRegion());
        teeth->Allocate(true);
        const Mask::BufferType::IndexType row{ { 12, 11 } };
        const Mask::RLLine anatomy{ { 6, 0 }, { 4, 12 }, { 10, 15 } };
        teeth->GetBuffer()->GetPixel(row) = anatomy;
        std::vector<LabelMetaData> labels{ { 12, "Edited", QColor(0xFD0007), true, true, 6 },
                                           { 15, "Other", QColor(0x22FE07), true, true, 7 },
                                           { 11, "Manual", QColor(0x850000) },
                                           { 13, "Missing", QColor(0xFD8707), true, true, 8 } };
        auto crop = PreparePulpInput(*ct, *teeth, labels, 12);
        const auto id = crop.label.label;
        Check(crop.label.pulpForTooth == 6 && id == 14, "Invalid pulp label or color collision");
        Check(
            crop.image->GetBufferedRegion().GetSize() == Image::SizeType{ { 8, 3, 3 } },
            "Incorrect physical crop margin"
        );
        ct->FillBuffer(0);
        Check(crop.image->GetPixel({ { 2, 1, 1 } }) == 1300, "Incorrect or shared CT crop");
        crop.label.name = "Renamed";
        crop.label.isVisible = false;
        labels.push_back(crop.label);
        const auto repeat = PreparePulpInput(*ct, *teeth, labels, 12);
        Check(
            repeat.label.label == id && repeat.label.name == "Renamed" && !repeat.label.isVisible,
            "Repeated inference lost the label identity or edits"
        );
        auto prediction = Mask::New();
        prediction->CopyInformation(crop.image);
        prediction->SetRegions(crop.image->GetBufferedRegion());
        prediction->Allocate(true);
        auto& line = prediction->GetBuffer()->GetPixel({ { 1, 1 } });
        line = { { 2, 0 }, { 5, id }, { 1, 0 } };
        auto layer = PlacePulpMask(*teeth, *prediction, 12, id);
        Check(
            layer->GetBufferedRegion().GetIndex() == Mask::IndexType{ { 9, 11, 10 } } &&
                layer->GetDirection() == direction && layer->GetOrigin() == ct->GetOrigin(),
            "Pulp is misplaced in CT coordinates"
        );
        Check(
            layer->GetBuffer()->GetPixel(row) == Mask::RLLine{ { 2, 0 }, { 4, id }, { 2, 0 } },
            "Prediction extended into the other tooth"
        );
        auto pending = labels;
        pending.pop_back();
        const auto single = PreparePulpLayer(*teeth, *prediction, crop.label, pending);
        Check(
            single.mask->GetBuffer()->GetPixel(row) == layer->GetBuffer()->GetPixel(row) &&
                single.dirtyLabels == std::set<unsigned short>{ id } &&
                pending.size() == labels.size() && pending.back().label == id,
            "Single tooth inference did not prepare the new canal layer"
        );
        pending.back().name = "Edited during review";
        const auto repeated = PreparePulpLayer(*teeth, *prediction, crop.label, pending);
        Check(
            repeated.mask && pending.size() == labels.size() &&
                pending.back().name == "Edited during review" && !pending.back().isVisible,
            "Repeated inference overwrote existing canal metadata"
        );
        pending.pop_back();
        auto second = Mask::New();
        second->CopyInformation(crop.image);
        second->SetRegions(crop.image->GetBufferedRegion());
        second->Allocate(true);
        second->GetBuffer()->GetPixel({ { 1, 1 } }) = { { 6, 0 }, { 2, 1 } };
        line = { { 2, 0 }, { 5, 1 }, { 1, 0 } };
        const auto batch = PreparePulpLayers(
            *teeth, { { 6, prediction }, { 7, second }, { 8, prediction } }, pending
        );
        Check(
            batch.size() == 2 && pending.size() == 6 && pending[4].pulpForTooth == 6 &&
                pending[5].pulpForTooth == 7 && pending[4].label != pending[5].label,
            "Incorrect batch mapping or unexpected layer for missing tooth"
        );
        const auto other = pending[5].label;
        Check(
            batch.at(id).mask->GetBuffer()->GetPixel(row) == layer->GetBuffer()->GetPixel(row) &&
                batch.at(other).mask->GetBuffer()->GetPixel(row) ==
                    Mask::RLLine{ { 6, 0 }, { 2, other } },
            "Batch layers did not follow the merged tooth labels"
        );
        auto mustFail = [](auto action) {
            try
            {
                action();
            }
            catch (const std::runtime_error&)
            {
                return;
            }
            throw std::runtime_error("Invalid pulp input or result accepted");
        };
        mustFail([&] {
            PreparePulpInput(*ct, *teeth, labels, 13);
        });
        mustFail([&] {
            PreparePulpInput(*ct, *teeth, labels, 11);
        });
        mustFail([&] {
            PreparePulpLayers(*teeth, { { 32, prediction } }, pending);
        });
        line = { { 2, 0 }, { 5, id }, { 1, 0 } };
        auto stale = labels;
        stale.back().pulpForTooth = 7;
        mustFail([&] {
            (void)PreparePulpLayer(*teeth, *prediction, crop.label, stale);
        });
        stale.erase(stale.begin());
        mustFail([&] {
            (void)PreparePulpLayer(*teeth, *prediction, crop.label, stale);
        });
        line = { { 8, 0 } };
        mustFail([&] {
            PlacePulpMask(*teeth, *prediction, 12, id);
        });
        line = { { 5, 0 }, { 3, id } };
        mustFail([&] {
            PlacePulpMask(*teeth, *prediction, 12, id);
        });
        auto origin = prediction->GetOrigin();
        origin[0] += 0.1;
        prediction->SetOrigin(origin);
        mustFail([&] {
            PlacePulpMask(*teeth, *prediction, 12, id);
        });
        Check(teeth->GetBuffer()->GetPixel(row) == anatomy, "Pulp processing modified the tooth");
    }

    void CheckCropReader(const Image& source, const QString& path)
    {
        auto crop = LabelImage::New();
        crop->CopyInformation(&source);
        crop->SetRegions(LabelImage::SizeType{ { 3, 1, 1 } });
        const auto origin = source.TransformIndexToPhysicalPoint<double>({ { 2, 0, 0 } });
        crop->SetOrigin(origin);
        crop->Allocate(true);
        crop->GetBufferPointer()[1] = 1;
        auto writer = itk::ImageFileWriter<LabelImage>::New();
        writer->SetFileName(path.toStdString());
        writer->SetInput(crop);
        writer->Update();
        const auto decoded = ReadPulpCrop(path, source);
        Check(
            decoded->GetOrigin() == origin && decoded->GetDirection() == source.GetDirection() &&
                decoded->GetBuffer()->GetPixel({ { 0, 0 } }) ==
                    Mask::RLLine{ { 1, 0 }, { 1, 1 }, { 1, 0 } },
            "Binary crop did not retain the CT grid and local indices"
        );

        // The first voxel is inside the CT, but the last one would be beyond its edge.
        crop->SetOrigin(source.TransformIndexToPhysicalPoint<double>({ { 3, 0, 0 } }));
        writer->Update();
        try
        {
            (void)ReadPulpCrop(path, source);
        }
        catch (const std::runtime_error& error)
        {
            Check(
                QString::fromUtf8(error.what()) == "EndoPlanner returned a crop outside the CT.",
                "Unexpected crop rejection"
            );
            return;
        }
        throw std::runtime_error("Accepted a partially out-of-bounds canal crop");
    }

    void CheckImportRetry(const Image& source, const QString& path)
    {
        QEventLoop loop;
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
        DentalInferenceJob job;
        int completions = 0;
        bool cancelled = false;
        bool succeeded = false;
        job.completed = [&](Mask::Pointer result, QString error, bool wasCancelled) {
            ++completions;
            cancelled = wasCancelled;
            succeeded = result && error.isEmpty();
            loop.quit();
        };
        deadline.start(30000);
        job.importToothSegMask(DentalInferenceJob::copyGeometry(source), path);
        // The worker can finish reading, but delivery waits for this thread's event loop.
        job.cancel();
        loop.exec();
        Check(completions == 1 && cancelled && !succeeded, "Cancelled import published a mask");
        job.importToothSegMask(DentalInferenceJob::copyGeometry(source), path);
        loop.exec();
        Check(completions == 2 && !cancelled && succeeded, "Could not retry the cancelled import");
    }

    Mask::Pointer Import(Image::Pointer source, const QString& path, bool expectSuccess)
    {
        DentalInferenceJob job;
        QEventLoop loop;
        QTimer deadline;
        deadline.setSingleShot(true);
        bool done = false;
        bool wasCancelled = false;
        QString error;
        DentalInferenceJob::Mask::Pointer mask;
        job.completed = [&](auto result, auto message, bool cancelled) {
            wasCancelled = cancelled;
            mask = result;
            error = message;
            done = true;
            loop.quit();
        };
        QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
        deadline.start(30000);
        const auto geometry = DentalInferenceJob::copyGeometry(*source);
        Check(geometry->GetBufferPointer() == nullptr, "Import copied CT voxels");
        job.importToothSegMask(geometry, path);
        if (done == false)
        {
            loop.exec();
        }
        Check(done, "Import timed out");
        Check(wasCancelled == false, "Import was cancelled");
        Check((mask != nullptr) == expectSuccess, "Unexpected import result");
        Check(error.isEmpty() == expectSuccess, "Unexpected import error");
        if (expectSuccess)
        {
            Check(
                mask->GetLargestPossibleRegion() == source->GetLargestPossibleRegion() &&
                    mask->GetSpacing() == source->GetSpacing() &&
                    mask->GetOrigin() == source->GetOrigin() &&
                    mask->GetDirection() == source->GetDirection(),
                "Import changed CT geometry"
            );
            const auto metadata = job.resultLabels();
            Check(job.isToothSeg(), "Imported mask must follow the tooth merge path");
            Check(metadata.size() == 32, "Missing tooth metadata");
            PredictionClasses classes;
            const auto decoded = ReadInferenceMask(path, *source, metadata, &classes);
            Check(
                decoded && classes.count() == 4 && classes[1] && classes[16] && classes[17] &&
                    classes[32],
                "File class tracking must precede palette mapping"
            );
            std::set<unsigned short> ids;
            int toothClass = 1;
            for (const auto& item : metadata)
            {
                Check(item.label != 0 && ids.insert(item.label).second, "Duplicate label ID");
                Check(item.isTooth, "Individual tooth is not replaceable");
                Check(item.toothClass == toothClass, "Wrong ToothSeg class");
                ++toothClass;
            }
            DentalInferenceJob::Mask::BufferType::IndexType row;
            row[0] = 0;
            row[1] = 0;
            const std::array<unsigned short, 5> input{ 0, 1, 16, 17, 32 };
            std::size_t x = 0;
            for (const auto& run : mask->GetBuffer()->GetPixel(row))
            {
                for (int n = 0; n < run.first; ++n, ++x)
                {
                    Check(x < input.size(), "RLE row exceeds image width");
                    const auto expected = input[x] ? metadata[input[x] - 1].label : 0;
                    Check(run.second == expected, "Tooth class was mapped incorrectly");
                }
            }
            Check(x == input.size(), "Incomplete RLE row");
            CheckMerge(metadata);
        }
        return mask;
    }

    void CheckPulpInference(const QStringList& args)
    {
        QCoreApplication::setApplicationName("Segmentation");
        auto reader = itk::ImageFileReader<Image>::New();
        reader->SetFileName(args[2].toStdString());
        reader->Update();
        Image::Pointer ct = reader->GetOutput();
        ct->DisconnectPipeline();
        DentalInferenceJob job;
        QEventLoop loop;
        Mask::Pointer result;
        bool done = false, cancelled = false;
        QString error;
        job.progress = [](const QString& message) {
            std::cout << message.toStdString() << std::endl;
        };
        job.completed = [&](auto mask, auto message, bool stopped) {
            result = mask;
            error = message;
            cancelled = stopped;
            done = true;
            loop.quit();
        };
        auto wait = [&] {
            QTimer deadline;
            deadline.setSingleShot(true);
            QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
            deadline.start(120000);
            if (!done)
            {
                loop.exec();
            }
            Check(done, "Pulp job timed out");
            done = false;
            if (!error.isEmpty())
            {
                throw std::runtime_error(error.toStdString());
            }
        };
        job.importToothSegMask(DentalInferenceJob::copyGeometry(*ct), args[3]);
        wait();
        Check(result && !cancelled && job.isToothSeg(), "Missing tooth mask");
        auto teeth = result;
        const auto labels = job.resultLabels();
        const auto toothClass = args[4].toInt();
        Check(toothClass >= 1 && toothClass <= 32, "Invalid tooth class");
        const auto tooth = labels.at(toothClass - 1).label;
        const auto input = PreparePulpInput(*ct, *teeth, labels, tooth);
        job.startPulp(input, args[5]);
        job.cancel();
        wait();
        Check(cancelled && !result, "Cancelled pulp job returned a result");
        job.startPulp(input, args[5]);
        wait();
        Check(
            result && !cancelled && job.isPulp() && job.resultLabels().size() == 1,
            "Unexpected EndoPlanner result"
        );
        const auto layer = PlacePulpMask(*teeth, *result, tooth, input.label.label);
        Check(
            layer->GetBufferedRegion().GetSize() == input.image->GetBufferedRegion().GetSize(),
            "Wrong EndoPlanner output dimensions"
        );
        QPointer<QProcess> worker = job.findChild<QProcess*>();
        Check(worker && worker->state() == QProcess::Running, "Python worker was not retained");
        const auto pid = worker->processId();
        job.startPulp(input, args[5]);
        wait();
        Check(
            result && !cancelled && worker && worker->processId() == pid,
            "Repeated pulp inference did not reuse the worker"
        );
        PlacePulpMask(*teeth, *result, tooth, input.label.label);

        job.progress = [&](const QString& message) {
            if (message.startsWith("Verifying and loading EndoPlanner"))
            {
                job.cancel();
            }
        };
        job.startPulp(input, args[5]);
        wait();
        Check(
            cancelled && !result && (!worker || worker->state() == QProcess::NotRunning),
            "Cancelling active inference left a running worker or returned a mask"
        );
        job.progress = {};
        job.startPulp(input, args[5]);
        wait();
        Check(result && !cancelled, "Pulp inference did not recover after cancellation");
        PlacePulpMask(*teeth, *result, tooth, input.label.label);
        std::cout << "Pulp inference passed for tooth class " << toothClass << '\n';
    }

    // Optional integration check with a local CT and the application's deployed models.
    void CheckInference(const QStringList& args)
    {
        const bool full = args[1] == "--full";
        const bool withPulp = full || args[1] == "--combined";
        const auto device = args[3];
        QCoreApplication::setApplicationName("Segmentation");
        auto reader = itk::ImageFileReader<Image>::New();
        reader->SetFileName(args[2].toStdString());
        reader->Update();
        Image::Pointer source = reader->GetOutput();
        source->DisconnectPipeline();
        const auto region = source->GetLargestPossibleRegion();

        DentalInferenceJob job;
        QEventLoop loop;
        Mask::Pointer result;
        QString error;
        bool done = false, cancelled = false, boundaries = false, classes = false;
        bool cancelAfterAnatomy = full;
        job.progress = [&](const QString& message) {
            std::cout << message.toStdString() << std::endl;
            if (cancelAfterAnatomy && message.startsWith("Starting ToothSeg and EndoPlanner"))
            {
                job.cancel();
            }
            if (message.contains("tiles"))
            {
                boundaries |= message.startsWith("1/2");
                classes |= message.startsWith("2/2");
            }
        };
        job.completed = [&](auto mask, auto message, bool stopped) {
            result = mask;
            error = message;
            cancelled = stopped;
            done = true;
            loop.quit();
        };
        auto wait = [&] {
            QTimer deadline;
            deadline.setSingleShot(true);
            QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
            deadline.start(900000);
            if (!done)
            {
                loop.exec();
            }
            Check(done, "Inference timed out");
            done = false;
            if (!error.isEmpty())
            {
                throw std::runtime_error(error.toStdString());
            }
        };
        if (full)
        {
            job.start(source, args.value(4), device, true);
            wait();
            Check(
                cancelled && !result && job.resultLabels().empty() && job.takePulpCrops().empty(),
                "Cancelled full segmentation published an intermediate result"
            );
            cancelAfterAnatomy = false;
            job.start(std::move(source), args.value(4), device, true);
        }
        else
        {
            job.startToothSeg(std::move(source), device, withPulp);
        }
        wait();
        Check(!cancelled, "Unexpected cancellation");
        Check(boundaries && classes, "Missing tile progress from one of the models");
        Check(result && result->GetBufferedRegion() == region, "Incorrect inference geometry");
        std::set<unsigned short> ids;
        auto buffer = result->GetBuffer();
        itk::ImageRegionConstIterator<Mask::BufferType> row(buffer, buffer->GetBufferedRegion());
        for (row.GoToBegin(); !row.IsAtEnd(); ++row)
        {
            std::size_t width = 0;
            for (const auto& [length, label] : row.Value())
            {
                width += length;
                if (label)
                {
                    ids.insert(label);
                }
            }
            Check(width == region.GetSize()[0], "Incomplete inference row");
        }
        auto labels = job.resultLabels();
        if (full)
        {
            Check(!job.isToothSeg() && !job.isPulp(), "Full result would overwrite only teeth");
            const auto anatomy = DentalInferenceJob::labels();
            Check(
                labels.size() == 35 && labels[32].label == anatomy[0].label &&
                    labels[33].label == anatomy[1].label && labels[34].label == anatomy[4].label,
                "Expected 32 teeth, two jaws and the mandibular canal"
            );
            for (std::size_t i = 32; i < labels.size(); ++i)
            {
                ids.erase(labels[i].label);
            }
        }
        Check(!ids.empty() && ids.size() <= 32, "Unexpected number of tooth classes");
        const auto crops = job.takePulpCrops();
        if (withPulp)
        {
            // An entire tooth can be occluded by protected anatomy during the merge.
            Check(full || crops.size() == ids.size(), "Missing or unexpected EndoPlanner crops");
            for (const auto& tooth : labels)
            {
                if (tooth.isTooth && ids.count(tooth.label))
                {
                    Check(crops.count(tooth.toothClass) == 1, "Missing tooth crop");
                }
            }
            const auto count = labels.size();
            auto layers = PreparePulpLayers(*result, crops, labels);
            Check(
                !layers.empty() && labels.size() == count + layers.size(), "Missing canal layers"
            );
            std::cout << "Root canal layers: " << layers.size() << "/" << crops.size() << '\n';
        }
        else
        {
            Check(crops.empty(), "Unexpected canal predictions in teeth-only mode");
        }
        std::cout << "ToothSeg inference passed. Nonempty labels: " << ids.size() << '\n';
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        const auto args = app.arguments();
        if ((args.size() == 4 && (args[1] == "--infer" || args[1] == "--combined")) ||
            ((args.size() == 4 || args.size() == 5) && args[1] == "--full"))
        {
            CheckInference(args);
            return 0;
        }
        if (args.size() == 6 && args[1] == "--pulp")
        {
            CheckPulpInference(args);
            return 0;
        }
        Check(
            args.size() == 1,
            "Usage: ToothSegImportTest [--infer|--combined input.nii.gz cpu|cuda | "
            "--full input.nii.gz cpu|cuda [dental-model] | --pulp input.nii.gz "
            "teeth.nii.gz class cpu|cuda]"
        );
        CheckPulpCrop();
        QTemporaryDir temporary;
        Check(temporary.isValid(), "Cannot create temporary directory");
        Image::RegionType region;
        Image::SizeType size;
        size[0] = 5;
        size[1] = 1;
        size[2] = 1;
        region.SetSize(size);
        auto source = Image::New();
        source->SetRegions(region);
        const double ctSpacing[] = { 0.3, 0.4, 0.5 };
        const double origin[] = { 12, -23, 45 };
        source->SetSpacing(ctSpacing);
        source->SetOrigin(origin);
        auto direction = source->GetDirection();
        direction[0][0] = direction[1][1] = 0;
        direction[0][1] = -1;
        direction[1][0] = 1;
        source->SetDirection(direction);
        source->Allocate(true);
        CheckCropReader(*source, temporary.filePath("crop.nii.gz"));
        auto labels = LabelImage::New();
        labels->CopyInformation(source);
        labels->SetRegions(region);
        labels->Allocate(true);
        const std::array<unsigned short, 5> values{ 0, 1, 16, 17, 32 };
        for (std::size_t i = 0; i < values.size(); ++i)
        {
            labels->GetBufferPointer()[i] = values[i];
        }
        auto writer = itk::ImageFileWriter<LabelImage>::New();
        const auto path = temporary.filePath("teeth.nii.gz");
        writer->SetFileName(path.toStdString());
        writer->SetInput(labels);
        writer->Update();
        Import(source, path, true);
        CheckImportRetry(*source, path);
        labels->GetBufferPointer()[4] = 33;
        writer->SetFileName(temporary.filePath("invalid.nii.gz").toStdString());
        writer->Update();
        Import(source, temporary.filePath("invalid.nii.gz"), false);
        labels->GetBufferPointer()[4] = 32;
        LabelImage::SpacingType spacing = labels->GetSpacing();
        spacing[0] *= 2;
        labels->SetSpacing(spacing);
        writer->SetFileName(temporary.filePath("wrong-geometry.nii.gz").toStdString());
        writer->Update();
        Import(source, temporary.filePath("wrong-geometry.nii.gz"), false);
        std::cout << "ToothSeg import tests passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
