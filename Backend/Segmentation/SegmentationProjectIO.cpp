#include "SegmentationProjectIO.hpp"

#include "InferenceMaskReader.hpp"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTemporaryDir>

#include <itkImageFileWriter.h>

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>

namespace
{
    using Mask = SegmentationMask::RLE3Type;
    using Project = SegmentationProjectIO::Project;
    constexpr int MaxHeaderBytes = 1024 * 1024;
    constexpr int DigestBytes = 32;
    constexpr int Version = 1;

    quint64 CheckedVoxelCount(const Mask::SizeType& size)
    {
        // A dense uint16 mask must fit in memory. Allow headroom for gzip and its header.
        constexpr auto MaxVoxels = (std::numeric_limits<std::size_t>::max() - 65536) / 3;
        quint64 count = 1;
        for (unsigned int axis = 0; axis < 3; ++axis)
        {
            if (!size[axis] || size[axis] > MaxVoxels / count)
            {
                throw std::runtime_error("Invalid project dimensions.");
            }
            count *= size[axis];
        }
        return count;
    }

    Mask::Pointer CopyMask(const SegmentationMask& storage)
    {
        const auto& original = storage.mask;
        if (!original || original->GetBufferedRegion() != original->GetLargestPossibleRegion())
        {
            throw std::runtime_error("Incomplete segmentation.");
        }
        auto copy = Mask::New();
        copy->CopyInformation(original);
        copy->SetRegions(original->GetBufferedRegion());
        copy->Allocate(true);
        copy->SetOnTheFlyCleanup(true);
        const auto rows = original->GetBuffer();
        std::copy_n(
            rows->GetBufferPointer(),
            rows->GetBufferedRegion().GetNumberOfPixels(),
            copy->GetBuffer()->GetBufferPointer()
        );
        return copy;
    }

    QByteArray Header(const QByteArray& seriesKey, const LabelMetadataStore& metadata)
    {
        QJsonArray labels;
        for (const auto& item : metadata.labels)
        {
            labels.append(QJsonObject{ { "id", item.label },
                                       { "name", item.name },
                                       { "color", item.color.name(QColor::HexArgb) },
                                       { "visible", item.isVisible },
                                       { "isTooth", item.isTooth },
                                       { "toothClass", item.toothClass },
                                       { "pulpForTooth", item.pulpForTooth } });
        }
        QJsonObject header{ { "format", "ctseg" },
                            { "version", Version },
                            { "series", QString::fromLatin1(seriesKey) },
                            { "activeLabel", metadata.activeLabel },
                            { "labels", labels } };
        return QJsonDocument(header).toJson(QJsonDocument::Compact) + '\n';
    }

    LabelMetadataStore ParseHeader(const QByteArray& bytes, const QByteArray& seriesKey)
    {
        const auto header = QJsonDocument::fromJson(bytes).object();
        if (header["format"] != "ctseg" || header["version"].toInt() != Version ||
            !header["labels"].isArray())
        {
            throw std::runtime_error("Invalid or unsupported CT segmentation project.");
        }
        if (header["series"].toString() != QString::fromLatin1(seriesKey))
        {
            throw std::runtime_error("Open the original DICOM series for this project.");
        }
        LabelMetadataStore result;
        std::set<int> ids, teeth, canals;
        const auto labels = header["labels"].toArray();
        for (const auto& value : labels)
        {
            const auto entry = value.toObject();
            const auto id = entry["id"].toInt(-1);
            const auto tooth = entry["toothClass"].toInt(-1);
            const auto pulp = entry["pulpForTooth"].toInt(-1);
            const auto name = entry["name"].toString();
            const QColor color(entry["color"].toString());
            const auto isTooth = entry["isTooth"].toBool();
            if (id <= 0 || LabelMetaData::EncodeColor(color) != id || !ids.insert(id).second ||
                name.trimmed().isEmpty() || !entry["visible"].isBool() ||
                !entry["isTooth"].isBool() || tooth < 0 || tooth > 32 || pulp < 0 || pulp > 32 ||
                (tooth && (!isTooth || !teeth.insert(tooth).second)) ||
                (pulp && (isTooth || !canals.insert(pulp).second)))
            {
                throw std::runtime_error("Invalid or duplicate project label.");
            }
            result.labels.push_back({ static_cast<unsigned short>(id),
                                      name,
                                      color,
                                      entry["visible"].toBool(),
                                      isTooth,
                                      tooth,
                                      pulp });
        }
        const int active = header["activeLabel"].toInt(-1);
        if (active && !ids.count(active))
        {
            throw std::runtime_error("Invalid active project label.");
        }
        result.activeLabel = static_cast<unsigned short>(active);
        return result;
    }

    void WriteNifti(
        const QString& path,
        const Mask& mask,
        unsigned short layer,
        const std::vector<bool>& mainIds
    )
    {
        using Image = itk::Image<unsigned short, 3>;
        const auto& region = mask.GetBufferedRegion();
        const auto size = region.GetSize();
        CheckedVoxelCount(size);
        auto image = Image::New();
        image->CopyInformation(&mask);
        image->SetOrigin(mask.TransformIndexToPhysicalPoint<double>(region.GetIndex()));
        image->SetRegions(size);
        image->Allocate();
        auto* pixel = image->GetBufferPointer();
        const auto rows = mask.GetBuffer();
        const auto count = rows->GetBufferedRegion().GetNumberOfPixels();
        for (std::size_t row = 0; row < count; ++row)
        {
            auto remaining = size[0];
            for (const auto& [length, id] : rows->GetBufferPointer()[row])
            {
                const bool validId = layer ? id == layer : id < mainIds.size() && mainIds[id];
                if (!length || length > remaining || (id && !validId))
                {
                    throw std::runtime_error("Invalid segmentation row.");
                }
                pixel = std::fill_n(pixel, length, layer && id ? 1 : id);
                remaining -= length;
            }
            if (remaining)
            {
                throw std::runtime_error("Incomplete segmentation row.");
            }
        }
        auto writer = itk::ImageFileWriter<Image>::New();
        writer->SetFileName(path.toStdString());
        writer->SetInput(image);
        writer->Update();
    }

    void Write(QIODevice& file, const QByteArray& bytes)
    {
        if (file.write(bytes) != bytes.size())
        {
            throw std::runtime_error("Cannot write project data. Check free disk space.");
        }
    }

    // Each NIfTI member is length-prefixed. Hash the manifest and all preceding
    // members as well, so swapping two valid canal masks cannot change their owner.
    void CopyMember(QIODevice& from, QIODevice& to, qint64 size, QCryptographicHash& hash)
    {
        while (size > 0)
        {
            const auto chunk = from.read(std::min<qint64>(size, 65536));
            if (chunk.isEmpty())
            {
                throw std::runtime_error("Truncated project data.");
            }
            hash.addData(chunk);
            Write(to, chunk);
            size -= chunk.size();
        }
    }

    void CheckSource(const QByteArray& seriesKey, const QTemporaryDir& temporary)
    {
        if (seriesKey.isEmpty())
        {
            throw std::runtime_error("The CT is missing DICOM identifiers required for a project.");
        }
        if (!temporary.isValid())
        {
            throw std::runtime_error("Cannot create a temporary folder for the project.");
        }
    }
}

SegmentationProjectIO::Project SegmentationProjectIO::Snapshot(
    const LabelMetadataStore& metadata,
    const SegmentationMask& storage,
    const std::map<unsigned short, SegmentationMask>& layers
)
{
    Project project;
    project.metadata = metadata;
    project.mask = CopyMask(storage);
    for (const auto& [id, layer] : layers)
    {
        project.pulpLayers[id].mask = CopyMask(layer);
    }
    return project;
}

void SegmentationProjectIO::Save(
    const QString& path, const QByteArray& seriesKey, const Project& project
)
{
    QTemporaryDir temporary;
    CheckSource(seriesKey, temporary);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        throw std::runtime_error("Cannot open the project for writing.");
    }
    const auto header = Header(seriesKey, project.metadata);
    if (header.size() > MaxHeaderBytes)
    {
        throw std::runtime_error("Project label metadata is too large.");
    }
    // Validate the same invariants as the reader before replacing an existing project.
    const auto metadata = ParseHeader(header, seriesKey);
    std::vector<bool> mainIds(LabelMetaData::Palette().size() + 1);
    std::size_t layerCount = 0;
    for (const auto& item : metadata.labels)
    {
        if (item.pulpForTooth)
        {
            ++layerCount;
        }
        else
        {
            mainIds.at(item.label) = true;
        }
    }
    if (!project.mask || layerCount != project.pulpLayers.size())
    {
        throw std::runtime_error("Incomplete project mask or canal layers.");
    }
    Write(file, header);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(header);
    const auto append = [&](const Mask& mask, unsigned short layer) {
        QFile member(temporary.filePath("mask.nii.gz"));
        WriteNifti(member.fileName(), mask, layer, mainIds);
        if (!member.open(QIODevice::ReadOnly) || member.size() <= 0)
        {
            throw std::runtime_error("Cannot read the temporary segmentation mask.");
        }
        const auto length = QByteArray::number(member.size()) + '\n';
        Write(file, length);
        hash.addData(length);
        CopyMember(member, file, member.size(), hash);
        Write(file, hash.result());
    };
    append(*project.mask, 0);
    for (const auto& item : project.metadata.labels)
    {
        if (item.pulpForTooth)
        {
            const auto& layer = project.pulpLayers.at(item.label).mask;
            if (!layer || !project.mask->GetBufferedRegion().IsInside(layer->GetBufferedRegion()) ||
                layer->GetOrigin() != project.mask->GetOrigin() ||
                layer->GetSpacing() != project.mask->GetSpacing() ||
                layer->GetDirection() != project.mask->GetDirection())
            {
                throw std::runtime_error("Canal layer does not match the project grid.");
            }
            append(*layer, item.label);
        }
    }
    if (!file.commit())
    {
        throw std::runtime_error("Could not commit the saved project.");
    }
}

SegmentationProjectIO::Project SegmentationProjectIO::Load(
    const QString& path, const QByteArray& seriesKey, const SegmentationMask::ImageType3D& ct
)
{
    QTemporaryDir temporary;
    CheckSource(seriesKey, temporary);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        throw std::runtime_error("Cannot open the project for reading.");
    }
    const auto header = file.readLine(MaxHeaderBytes + 1);
    if (!header.endsWith('\n'))
    {
        throw std::runtime_error("Invalid project header.");
    }
    Project project;
    project.metadata = ParseHeader(header, seriesKey);
    const auto voxels = CheckedVoxelCount(ct.GetLargestPossibleRegion().GetSize());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(header);
    const auto read = [&](unsigned short layer) {
        const auto length = file.readLine(24);
        const qint64 size = length.toLongLong();
        if (!length.endsWith('\n') || size <= 0 || size > file.bytesAvailable() - DigestBytes ||
            static_cast<quint64>(size) > 3 * voxels + 65536)
        {
            throw std::runtime_error("Invalid or incomplete project mask.");
        }
        QFile member(temporary.filePath("mask.nii.gz"));
        if (!member.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            throw std::runtime_error("Cannot create a temporary project mask.");
        }
        hash.addData(length);
        CopyMember(file, member, size, hash);
        if (!member.flush() || file.read(DigestBytes) != hash.result())
        {
            throw std::runtime_error("Project mask failed its integrity check.");
        }
        member.close();
        return ReadProjectMask(member.fileName(), ct, project.metadata.labels, layer);
    };
    project.mask = read(0);
    for (const auto& item : project.metadata.labels)
    {
        if (item.pulpForTooth)
        {
            project.pulpLayers[item.label].mask = read(item.label);
        }
    }
    if (!file.atEnd())
    {
        throw std::runtime_error("Unexpected extra project data.");
    }
    return project;
}
