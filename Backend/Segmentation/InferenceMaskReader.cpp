#include "InferenceMaskReader.hpp"

#include <itkImageFileReader.h>
#include <itkNiftiImageIO.h>

#include <cmath>
#include <limits>
#include <stdexcept>

namespace
{
    using Image = SegmentationMask::ImageType3D;
    using Mask = SegmentationMask::RLE3Type;
    using LabelImage = itk::Image<unsigned short, 3>;

    enum class MaskKind
    {
        Prediction,
        PredictionCrop,
        Project,
        ProjectCrop
    };

    bool Matches(double actual, double expected, double tolerance)
    {
        return std::abs(actual - expected) <= tolerance;
    }

    Image::IndexType ValidateGeometry(const Image& source, const LabelImage& image, bool crop)
    {
        const auto& region = image.GetLargestPossibleRegion();
        auto first = source.GetLargestPossibleRegion().GetIndex();
        auto origin = source.GetOrigin();
        if (crop)
        {
            if (!source.TransformPhysicalPointToIndex(image.GetOrigin(), first) ||
                !source.GetLargestPossibleRegion().IsInside(
                    Image::RegionType(first, region.GetSize())
                ))
            {
                throw std::runtime_error("EndoPlanner returned a crop outside the CT.");
            }
            source.TransformIndexToPhysicalPoint(first, origin);
        }
        else if (region != source.GetLargestPossibleRegion())
        {
            throw std::runtime_error("Inference mask dimensions do not match the CT");
        }

        // NIfTI stores the spatial transform in single precision.
        for (int a = 0; a < 3; ++a)
        {
            if (!Matches(image.GetSpacing()[a], source.GetSpacing()[a], 1e-5) ||
                !Matches(image.GetOrigin()[a], origin[a], 1e-3))
            {
                throw std::runtime_error("Inference mask geometry does not match the CT");
            }
            for (int b = 0; b < 3; ++b)
            {
                if (!Matches(image.GetDirection()[a][b], source.GetDirection()[a][b], 1e-5))
                {
                    throw std::runtime_error("Inference mask orientation does not match the CT");
                }
            }
        }
        return first;
    }

    Mask::Pointer ReadMask(
        const QString& file,
        const Image& source,
        const std::vector<unsigned short>& ids,
        MaskKind kind,
        PredictionClasses* classes = nullptr
    )
    {
        auto reader = itk::ImageFileReader<LabelImage>::New();
        reader->SetFileName(file.toStdString());
        const bool project = kind == MaskKind::Project || kind == MaskKind::ProjectCrop;
        if (project)
        {
            reader->SetImageIO(itk::NiftiImageIO::New());
        }
        reader->UpdateOutputInformation();
        const auto* image = reader->GetOutput();
        const auto* io = reader->GetImageIO();
        if (project && (io->GetNumberOfDimensions() > 3 || io->GetNumberOfComponents() != 1 ||
                        io->GetComponentType() != itk::IOComponentEnum::USHORT))
        {
            throw std::runtime_error("Invalid project mask type.");
        }
        const bool crop = kind == MaskKind::PredictionCrop || kind == MaskKind::ProjectCrop;
        const auto first = ValidateGeometry(source, *image, crop);
        auto region = image->GetLargestPossibleRegion();
        if (kind == MaskKind::ProjectCrop)
        {
            region.SetIndex(first);
        }
        const auto& size = region.GetSize();
        const auto& start = region.GetIndex();
        if (size[0] > std::numeric_limits<unsigned short>::max())
        {
            throw std::runtime_error("CT rows exceed the mask format capacity");
        }

        reader->Update();
        auto mask = Mask::New();
        mask->CopyInformation(&source);
        if (kind == MaskKind::PredictionCrop)
        {
            mask->SetOrigin(source.TransformIndexToPhysicalPoint<double>(first));
        }
        mask->SetRegions(region);
        mask->Allocate(true);
        mask->SetOnTheFlyCleanup(true);
        const auto* pixels = image->GetBufferPointer();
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
                    if (value >= ids.size() || (value && !ids[value]))
                    {
                        throw std::runtime_error("Mask contains an unknown anatomical label");
                    }
                    const auto mapped = ids[value];
                    if (!line.empty() && line.back().second == mapped)
                    {
                        ++line.back().first;
                        continue;
                    }
                    line.emplace_back(1, mapped);
                    if (classes && value)
                    {
                        classes->set(value);
                    }
                }
            }
        }
        return mask;
    }
}

SegmentationMask::RLE3Type::Pointer ReadInferenceMask(
    const QString& file,
    const SegmentationMask::ImageType3D& source,
    const std::vector<LabelMetaData>& labels,
    PredictionClasses* classes
)
{
    std::vector<unsigned short> ids{ 0 };
    for (const auto& label : labels)
    {
        ids.push_back(label.label);
    }
    return ReadMask(file, source, ids, MaskKind::Prediction, classes);
}

SegmentationMask::RLE3Type::Pointer ReadPulpCrop(
    const QString& file, const SegmentationMask::ImageType3D& source
)
{
    return ReadMask(file, source, { 0, 1 }, MaskKind::PredictionCrop);
}

SegmentationMask::RLE3Type::Pointer ReadProjectMask(
    const QString& file,
    const SegmentationMask::ImageType3D& source,
    const std::vector<LabelMetaData>& labels,
    unsigned short layer
)
{
    if (layer)
    {
        return ReadMask(file, source, { 0, layer }, MaskKind::ProjectCrop);
    }
    std::vector<unsigned short> ids(LabelMetaData::Palette().size() + 1);
    for (const auto& label : labels)
    {
        if (!label.pulpForTooth)
        {
            ids.at(label.label) = label.label;
        }
    }
    return ReadMask(file, source, ids, MaskKind::Project);
}
