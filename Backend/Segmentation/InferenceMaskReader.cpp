#include "InferenceMaskReader.hpp"

#include <itkImageFileReader.h>

#include <cmath>
#include <limits>
#include <stdexcept>

namespace
{
    using Image = SegmentationMask::ImageType3D;
    using Mask = SegmentationMask::RLE3Type;
    using LabelImage = itk::Image<unsigned short, 3>;

    Image::PointType ValidateGeometry(const Image& source, const LabelImage& image, bool crop)
    {
        const auto& region = image.GetLargestPossibleRegion();
        auto origin = source.GetOrigin();
        if (crop)
        {
            Image::IndexType first;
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
            if (std::abs(image.GetSpacing()[a] - source.GetSpacing()[a]) > 1e-5 ||
                std::abs(image.GetOrigin()[a] - origin[a]) > 1e-3)
            {
                throw std::runtime_error("Inference mask geometry does not match the CT");
            }
            for (int b = 0; b < 3; ++b)
            {
                if (std::abs(image.GetDirection()[a][b] - source.GetDirection()[a][b]) > 1e-5)
                {
                    throw std::runtime_error("Inference mask orientation does not match the CT");
                }
            }
        }
        return origin;
    }

    Mask::Pointer ReadMask(
        const QString& file,
        const Image& source,
        const std::vector<LabelMetaData>* labels,
        PredictionClasses* classes
    )
    {
        auto reader = itk::ImageFileReader<LabelImage>::New();
        reader->SetFileName(file.toStdString());
        reader->Update();
        const auto* image = reader->GetOutput();
        const bool crop = labels == nullptr;
        const auto origin = ValidateGeometry(source, *image, crop);
        const auto& region = image->GetLargestPossibleRegion();
        const auto& size = region.GetSize();
        const auto& start = region.GetIndex();
        if (size[0] > std::numeric_limits<unsigned short>::max())
        {
            throw std::runtime_error("CT rows exceed the mask format capacity");
        }

        auto mask = Mask::New();
        mask->CopyInformation(&source);
        mask->SetOrigin(origin);
        mask->SetRegions(region);
        mask->Allocate(true);
        mask->SetOnTheFlyCleanup(true);
        const auto* pixels = image->GetBufferPointer();
        const auto maxClass = crop ? 1 : labels->size();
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
                    if (value > maxClass)
                    {
                        throw std::runtime_error("Inference returned an unknown anatomical label");
                    }
                    const auto mapped = crop || !value ? value : (*labels)[value - 1].label;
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
    return ReadMask(file, source, &labels, classes);
}

SegmentationMask::RLE3Type::Pointer ReadPulpCrop(
    const QString& file, const SegmentationMask::ImageType3D& source
)
{
    return ReadMask(file, source, nullptr, nullptr);
}
