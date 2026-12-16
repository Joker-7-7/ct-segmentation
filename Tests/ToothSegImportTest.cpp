#include "UI/Adapters/DentalInferenceJob.hpp"
#include "Backend/Segmentation/MergeToothSeg.hpp"
#include <QCoreApplication>
#include <QEventLoop>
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

        const Mask::BufferType::IndexType row{ { 2, 3 } }, other{ { 3, 3 } };
        auto current = MakeMask();
        const Mask::RLLine anatomy{ { 2, skull },    { 2, labels[2].label },
                                    { 1, mandible }, { 2, labels[3].label },
                                    { 1, canal },    { 1, manual },
                                    { 1, 0 } };
        current->GetBuffer()->GetPixel(row) = anatomy;
        auto pending = MakeMask();
        auto merged = teeth;
        const Mask::RLLine predicted{ { 1, manual }, { 2, teeth[1].label }, { 3, 0 }, { 4, manual } };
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
        const Mask::RLLine refreshed{ { 2, skull }, { 2, tooth }, { 1, mandible }, { 2, tooth },
                                      { 1, canal }, { 1, manual }, { 1, tooth } };
        Check(repeated->GetBuffer()->GetPixel(row) == refreshed,
              "Repeated import changed preserved voxels or failed to compact runs");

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
        job.importToothSegMask(source, path);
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
            const auto metadata = job.resultLabels();
            Check(job.isToothSeg(), "Imported mask must follow the tooth merge path");
            Check(metadata.size() == 32, "Missing tooth metadata");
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

    // Optional integration check with a local CT and the application's deployed models.
    void CheckInference(const QString& path, const QString& device)
    {
        QCoreApplication::setApplicationName("Segmentation");
        auto reader = itk::ImageFileReader<Image>::New();
        reader->SetFileName(path.toStdString());
        reader->Update();
        Image::Pointer source = reader->GetOutput();
        source->DisconnectPipeline();
        const auto region = source->GetLargestPossibleRegion();

        DentalInferenceJob job;
        QEventLoop loop;
        Mask::Pointer result;
        QString error;
        bool done = false, boundaries = false, classes = false;
        job.progress = [&](const QString& message) {
            std::cout << message.toStdString() << std::endl;
            if (message.contains("tiles"))
            {
                boundaries |= message.startsWith("1/2");
                classes |= message.startsWith("2/2");
            }
        };
        job.completed = [&](auto mask, auto message, bool cancelled) {
            result = mask;
            error = cancelled ? QStringLiteral("Unexpected cancellation") : message;
            done = true;
            loop.quit();
        };
        QTimer::singleShot(900000, &loop, &QEventLoop::quit);
        job.startToothSeg(std::move(source), device);
        if (!done)
        {
            loop.exec();
        }
        Check(done, "Inference timed out");
        if (!error.isEmpty())
        {
            throw std::runtime_error(error.toStdString());
        }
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
        Check(!ids.empty() && ids.size() <= 32, "Unexpected number of tooth classes");
        std::cout << "ToothSeg inference passed. Nonempty labels: " << ids.size() << '\n';
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        if (app.arguments().size() == 4 && app.arguments()[1] == "--infer")
        {
            CheckInference(app.arguments()[2], app.arguments()[3]);
            return 0;
        }
        Check(app.arguments().size() == 1, "Usage: ToothSegImportTest [--infer input.nii.gz cpu|cuda]");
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
        source->Allocate(true);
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
