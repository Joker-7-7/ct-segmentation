#include "PulpSegmentation.hpp"
#include <itkImageRegionConstIterator.h>
#include <itkImageAlgorithm.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
    using Image = SegmentationMask::ImageType3D;
    using Mask = SegmentationMask::RLE3Type;

    LabelMetaData PulpLabel(const std::vector<LabelMetaData>& labels, int toothClass)
    {
        const auto& palette = LabelMetaData::Palette();
        std::vector<bool> used(palette.size() + 1);
        for (const auto& item : labels)
        {
            if (item.pulpForTooth == toothClass)
            {
                return item;
            }
            used.at(item.label) = true;
        }
        // Prefer bright colors but allow the neutral palette when many labels are in use.
        for (std::size_t i = 0; i < palette.size(); ++i)
        {
            const auto& color = palette[(i + 10) % palette.size()];
            const auto id = LabelMetaData::EncodeColor(color);
            if (id && !used.at(id))
            {
                return { id,        QString("Pulp & canals · tooth %1").arg(toothClass),
                         color,     true,
                         false,     0,
                         toothClass };
            }
        }
        throw std::runtime_error("No free label color for the root canals.");
    }

    Mask::RegionType ToothRegion(const Mask& teeth, unsigned short selected)
    {
        const auto full = teeth.GetBufferedRegion();
        auto low = full.GetUpperIndex();
        auto high = full.GetIndex();
        const auto buffer = teeth.GetBuffer();
        itk::ImageRegionConstIterator<Mask::BufferType> row(buffer, buffer->GetBufferedRegion());
        bool found = false;
        for (row.GoToBegin(); !row.IsAtEnd(); ++row)
        {
            auto x = full.GetIndex()[0];
            for (const auto& [count, id] : row.Value())
            {
                if (id == selected)
                {
                    found = true;
                    low[0] = std::min(low[0], x);
                    high[0] = std::max(high[0], x + count - 1);
                    for (int a = 1; a < 3; ++a)
                    {
                        low[a] = std::min(low[a], row.GetIndex()[a - 1]);
                        high[a] = std::max(high[a], row.GetIndex()[a - 1]);
                    }
                }
                x += count;
            }
        }
        if (!found)
        {
            throw std::runtime_error("The selected tooth class is empty. Select a visible tooth.");
        }
        // Include 1 mm of context where available, without resampling the CT.
        for (int a = 0; a < 3; ++a)
        {
            const double spacing = teeth.GetSpacing()[a];
            if (!std::isfinite(spacing) || spacing <= 0)
            {
                throw std::runtime_error("Invalid CT spacing.");
            }
            const auto pad = static_cast<Mask::IndexValueType>(
                std::min<double>(full.GetSize()[a], std::ceil(1.0 / spacing))
            );
            low[a] = std::max(full.GetIndex()[a], low[a] - pad);
            high[a] = std::min(full.GetUpperIndex()[a], high[a] + pad);
        }
        Mask::RegionType region;
        region.SetIndex(low);
        region.SetUpperIndex(high);
        return region;
    }
}

PulpInput PreparePulpInput(
    const Image& ct,
    const Mask& teeth,
    const std::vector<LabelMetaData>& labels,
    unsigned short selected
)
{
    const auto tooth = std::find_if(labels.begin(), labels.end(), [selected](const auto& item) {
        return item.label == selected && item.isTooth && item.toothClass > 0 &&
               item.toothClass <= 32;
    });
    if (tooth == labels.end())
    {
        throw std::runtime_error("Select an individual ToothSeg tooth first.");
    }
    if (ct.GetBufferedRegion() != teeth.GetBufferedRegion() ||
        ct.GetSpacing() != teeth.GetSpacing() || ct.GetDirection() != teeth.GetDirection() ||
        ct.GetOrigin() != teeth.GetOrigin())
    {
        throw std::runtime_error("The selected tooth and CT geometry differ.");
    }
    const auto label = PulpLabel(labels, tooth->toothClass);
    const auto region = ToothRegion(teeth, selected);
    // Copy directly from the buffered CT without changing the VTK reader's requested region.
    Image::PointType origin;
    ct.TransformIndexToPhysicalPoint(region.GetIndex(), origin);
    auto image = Image::New();
    image->CopyInformation(&ct);
    image->SetOrigin(origin);
    image->SetRegions(region.GetSize());
    image->Allocate();
    itk::ImageAlgorithm::Copy(&ct, image.GetPointer(), region, image->GetBufferedRegion());
    return { image, label };
}

static Mask::Pointer IntersectPulp(
    const Mask& teeth,
    const Mask& prediction,
    unsigned short tooth,
    unsigned short pulp,
    unsigned short inputLabel
)
{
    // The job has already checked the NIfTI header against the detached crop.
    // Use that crop's exact physical origin, including rotated/nonzero-index CTs.
    Mask::IndexType start;
    if (!tooth || !pulp || tooth == pulp || prediction.GetSpacing() != teeth.GetSpacing() ||
        prediction.GetDirection() != teeth.GetDirection() ||
        !teeth.TransformPhysicalPointToIndex(prediction.GetOrigin(), start))
    {
        throw std::runtime_error("Invalid EndoPlanner crop geometry.");
    }
    Mask::PointType origin;
    teeth.TransformIndexToPhysicalPoint(start, origin);
    const auto size = prediction.GetBufferedRegion().GetSize();
    const Mask::RegionType region(start, size);
    if (origin.EuclideanDistanceTo(prediction.GetOrigin()) > 1e-5 ||
        !teeth.GetBufferedRegion().IsInside(region))
    {
        throw std::runtime_error("The EndoPlanner crop is outside the CT grid.");
    }

    auto layer = Mask::New();
    layer->CopyInformation(&teeth);
    layer->SetRegions(region);
    layer->Allocate(true);
    layer->SetOnTheFlyCleanup(true);
    std::size_t foreground = 0, inside = 0;
    const auto input = prediction.GetBuffer();
    const auto anatomy = teeth.GetBuffer();
    const auto output = layer->GetBuffer();
    itk::ImageRegionConstIterator<Mask::BufferType> row(input, input->GetBufferedRegion());
    for (row.GoToBegin(); !row.IsAtEnd(); ++row)
    {
        const auto offset = row.GetIndex() - input->GetBufferedRegion().GetIndex();
        const Mask::BufferType::IndexType index{ { start[1] + offset[0], start[2] + offset[1] } };
        auto& line = output->GetPixel(index);
        line.clear();
        const auto& original = anatomy->GetPixel(index);
        auto parent = original.begin();
        bool inTooth = false;
        auto end = teeth.GetBufferedRegion().GetIndex()[0];
        auto x = start[0];
        for (const auto& [count, id] : row.Value())
        {
            if (!count || (id != 0 && id != inputLabel) ||
                x + count - 1 > region.GetUpperIndex()[0])
            {
                throw std::runtime_error("Unexpected label in EndoPlanner mask.");
            }
            if (id)
            {
                foreground += count;
            }
            // Intersect runs in global X coordinates. Neighboring labels remain untouched.
            const auto stop = x + count;
            while (x < stop)
            {
                while (end <= x)
                {
                    if (parent == original.end())
                    {
                        throw std::runtime_error("Incomplete tooth mask.");
                    }
                    end += parent->first;
                    inTooth = parent->second == tooth;
                    ++parent;
                }
                const auto length = static_cast<unsigned short>(std::min(stop, end) - x);
                const unsigned short value = id && inTooth ? pulp : 0;
                if (value)
                {
                    inside += length;
                }
                if (!line.empty() && line.back().second == value)
                {
                    line.back().first += length;
                }
                else
                {
                    line.emplace_back(length, value);
                }
                x += length;
            }
        }
        if (x != start[0] + static_cast<Mask::IndexValueType>(size[0]))
        {
            throw std::runtime_error("Incomplete EndoPlanner mask.");
        }
    }
    if (!inside || inside <= foreground / 2)
    {
        return {};
    }
    return layer;
}

Mask::Pointer PlacePulpMask(
    const Mask& teeth, const Mask& prediction, unsigned short tooth, unsigned short pulp
)
{
    auto layer = IntersectPulp(teeth, prediction, tooth, pulp, pulp);
    if (!layer)
    {
        throw std::runtime_error(
            "The predicted pulp is empty or mostly outside the selected tooth. "
            "Check the tooth mask. Segmentation unchanged."
        );
    }
    return layer;
}

SegmentationMask PreparePulpLayer(
    const Mask& teeth,
    const Mask& prediction,
    const LabelMetaData& label,
    std::vector<LabelMetaData>& pendingLabels
)
{
    const auto parent =
        std::find_if(pendingLabels.begin(), pendingLabels.end(), [&label](const auto& item) {
            return item.isTooth && item.toothClass == label.pulpForTooth;
        });
    if (parent == pendingLabels.end())
    {
        throw std::runtime_error("The selected tooth is no longer available.");
    }

    SegmentationMask layer;
    layer.mask = PlacePulpMask(teeth, prediction, parent->label, label.label);
    layer.dirtyLabels.insert(label.label);
    const auto previous =
        std::find_if(pendingLabels.begin(), pendingLabels.end(), [&label](const auto& item) {
            return item.label == label.label;
        });
    if (previous == pendingLabels.end())
    {
        pendingLabels.push_back(label);
    }
    else if (previous->pulpForTooth != label.pulpForTooth)
    {
        throw std::runtime_error("The root canal label is no longer available.");
    }
    return layer;
}

std::map<unsigned short, SegmentationMask> PreparePulpLayers(
    const Mask& mergedTeeth, const PulpCrops& crops, std::vector<LabelMetaData>& pendingLabels
)
{
    std::map<unsigned short, SegmentationMask> layers;
    for (const auto& [toothClass, crop] : crops)
    {
        const auto parent = std::find_if(
            pendingLabels.begin(),
            pendingLabels.end(),
            [toothClass](const auto& item) {
                return item.isTooth && item.toothClass == toothClass;
            }
        );
        if (!crop || toothClass < 1 || toothClass > 32 || parent == pendingLabels.end())
        {
            throw std::runtime_error("Invalid tooth class in EndoPlanner results.");
        }
        const auto label = PulpLabel(pendingLabels, toothClass);
        auto layer = IntersectPulp(mergedTeeth, *crop, parent->label, label.label, 1);
        if (layer)
        {
            layers[label.label].mask = std::move(layer);
            pendingLabels.push_back(label);
        }
    }
    return layers;
}
