#include "Backend/Segmentation/SegmentationProjectIO.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

namespace
{
    using Image = SegmentationMask::ImageType3D;
    using Mask = SegmentationMask::RLE3Type;
    namespace IO = SegmentationProjectIO;

    void Check(bool success, const char* message)
    {
        if (!success)
        {
            throw std::runtime_error(message);
        }
    }

    template <class Action> void MustFail(Action action, const char* message)
    {
        try
        {
            action();
        }
        catch (const std::exception&)
        {
            return;
        }
        throw std::runtime_error(message);
    }

    Mask::Pointer EmptyMask(const Image& image, const Image::RegionType& region)
    {
        auto mask = Mask::New();
        mask->CopyInformation(&image);
        mask->SetRegions(region);
        mask->Allocate(true);
        return mask;
    }

    void CheckMask(const Mask& actual, const Mask& expected)
    {
        Check(
            actual.GetBufferedRegion() == expected.GetBufferedRegion() &&
                actual.GetSpacing() == expected.GetSpacing() &&
                actual.GetOrigin() == expected.GetOrigin() &&
                actual.GetDirection() == expected.GetDirection(),
            "Restored mask geometry differs"
        );
        const auto count = expected.GetBuffer()->GetBufferedRegion().GetNumberOfPixels();
        for (std::size_t row = 0; row < count; ++row)
        {
            Check(
                actual.GetBuffer()->GetBufferPointer()[row] ==
                    expected.GetBuffer()->GetBufferPointer()[row],
                "Restored mask voxels differ"
            );
        }
    }

    void CheckSingleSlice(const QString& path)
    {
        auto ct = Image::New();
        ct->SetRegions(Image::SizeType{ { 10, 8, 1 } });
        ct->SetOrigin(Image::PointType{ { 12, -23, 45 } });
        auto direction = ct->GetDirection();
        direction[0][0] = direction[1][1] = 0;
        direction[0][1] = -1;
        direction[1][0] = 1;
        ct->SetDirection(direction);
        SegmentationMask blank;
        blank.mask = EmptyMask(*ct, ct->GetLargestPossibleRegion());
        const auto snapshot = IO::Snapshot({}, blank, {});
        IO::Save(path, "slice", snapshot);
        const auto loaded = IO::Load(path, "slice", *ct);
        Check(
            loaded.metadata.labels.empty() && !loaded.metadata.activeLabel &&
                loaded.pulpLayers.empty(),
            "Empty project acquired labels"
        );
        CheckMask(*loaded.mask, *blank.mask);
    }

    void CheckProject(const QString& path)
    {
        const QByteArray seriesKey("synthetic-series");
        auto ct = Image::New();
        ct->SetRegions(Image::SizeType{ { 10, 8, 5 } });
        ct->SetOrigin(Image::PointType{ { 12, -23, 45 } });
        const double spacing[] = { 0.3, 0.4, 1.5 };
        ct->SetSpacing(spacing);
        auto direction = ct->GetDirection();
        direction[0][0] = direction[1][1] = 0;
        direction[0][1] = -1;
        direction[1][0] = 1;
        ct->SetDirection(direction);

        SegmentationMask storage;
        storage.mask = EmptyMask(*ct, ct->GetLargestPossibleRegion());
        std::map<unsigned short, SegmentationMask> layers;
        layers[14].mask = EmptyMask(*ct, Image::RegionType({ { 2, 1, 1 } }, { { 6, 4, 3 } }));
        const auto& palette = LabelMetaData::Palette();
        LabelMetadataStore metadata;
        metadata.labels = {
            { 12, "Upper tooth", palette.at(11), true, true, 6 },
            { 14, QString::fromUtf8("Canal · 6"), palette.at(13), false, false, 0, 6 },
            { 19, "Hand drawn", palette.at(18) }
        };
        metadata.activeLabel = 14;
        storage.PaintSegment(2, 1, 1, 5, 12);
        storage.PaintSegment(2, 1, 7, 9, 19);
        // A manual stroke extends beyond the tooth. Loading must not intersect it again.
        layers.at(14).PaintSegment(2, 1, 3, 6, 14);
        const auto snapshot = IO::Snapshot(metadata, storage, layers);
        storage.PaintSegment(2, 1, 1, 5, 0);
        layers.at(14).PaintSegment(2, 1, 3, 6, 0);
        metadata.labels.clear();
        IO::Save(path, seriesKey, snapshot);

        auto loaded = IO::Load(path, seriesKey, *ct);
        CheckMask(*loaded.mask, *snapshot.mask);
        CheckMask(*loaded.pulpLayers.at(14).mask, *snapshot.pulpLayers.at(14).mask);
        const auto& labels = loaded.metadata.labels;
        Check(
            labels.size() == 3 && labels[0].isTooth && labels[0].toothClass == 6 &&
                labels[1].pulpForTooth == 6 && labels[1].label == 14 && !labels[1].isVisible &&
                labels[1].name == snapshot.metadata.labels[1].name &&
                labels[1].color == palette.at(13) && loaded.metadata.activeLabel == 14,
            "Label metadata or selected layer changed"
        );
        storage.mask = loaded.mask;
        auto& layer = loaded.pulpLayers.at(14);
        Check(
            storage.IsPixelSet(4, 2, 1, 12) && storage.IsPixelSet(9, 2, 1, 19) &&
                layer.IsPixelSet(4, 2, 1, 14) && layer.IsPixelSet(6, 2, 1, 14),
            "Snapshot shared live edits or lost overlapping voxels"
        );
        Check(
            layer.PaintSegment(2, 1, 3, 6, 0) && storage.IsPixelSet(4, 2, 1, 12),
            "Canal edit affected its tooth"
        );
        MustFail(
            [&] {
                (void)IO::Load(path, "different-series", *ct);
            },
            "Accepted a different CT with the same geometry"
        );
        ct->SetOrigin(Image::PointType{ { 13, -23, 45 } });
        MustFail(
            [&] {
                (void)IO::Load(path, seriesKey, *ct);
            },
            "Accepted shifted CT"
        );
        ct->SetOrigin(Image::PointType{ { 12, -23, 45 } });

        auto invalid = snapshot;
        invalid.pulpLayers.at(14).mask =
            EmptyMask(*ct, Image::RegionType({ { 9, 0, 0 } }, { { 2, 1, 1 } }));
        MustFail(
            [&] {
                IO::Save(path, seriesKey, invalid);
            },
            "Saved an incomplete project"
        );
        invalid = snapshot;
        invalid.metadata.labels.pop_back();
        MustFail(
            [&] {
                IO::Save(path, seriesKey, invalid);
            },
            "Saved unregistered voxel IDs"
        );
        invalid = snapshot;
        invalid.metadata.labels.push_back(invalid.metadata.labels.front());
        MustFail(
            [&] {
                IO::Save(path, seriesKey, invalid);
            },
            "Saved duplicate labels"
        );
        CheckMask(*IO::Load(path, seriesKey, *ct).mask, *snapshot.mask);
        QFile corrupt(path);
        Check(
            corrupt.open(QIODevice::ReadWrite) && corrupt.seek(corrupt.size() - 1),
            "Cannot seek to test project checksum"
        );
        const auto offset = corrupt.pos();
        char last = 0;
        Check(
            corrupt.getChar(&last) && corrupt.seek(offset) && corrupt.putChar(last ^ 1),
            "Cannot modify test project checksum"
        );
        corrupt.close();
        MustFail(
            [&] {
                (void)IO::Load(path, seriesKey, *ct);
            },
            "Accepted corrupt canal layer"
        );
        Check(
            corrupt.open(QIODevice::ReadWrite) && corrupt.resize(corrupt.size() - 3),
            "Cannot truncate test project"
        );
        corrupt.close();
        MustFail(
            [&] {
                (void)IO::Load(path, seriesKey, *ct);
            },
            "Accepted truncated project"
        );
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        QTemporaryDir directory;
        Check(directory.isValid(), "Cannot create test directory");
        CheckProject(directory.filePath("test.ctseg"));
        CheckSingleSlice(directory.filePath("single.ctseg"));
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
