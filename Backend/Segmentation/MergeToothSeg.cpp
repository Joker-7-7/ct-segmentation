#include "MergeToothSeg.hpp"
#include <itkImageRegionConstIterator.h>
#include <algorithm>
#include <stdexcept>

namespace
{
    // An ID can mean different things in the two masks before the merge.
    struct LabelMapping
    {
        bool preserveCurrent = false;
        LabelMetaData::LabelType toothId = 0;
    };

    std::vector<LabelMapping> MergeLabels(
        const std::vector<LabelMetaData>& current, std::vector<LabelMetaData>& pending
    )
    {
        const auto& palette = LabelMetaData::Palette();
        std::vector<LabelMapping> mapping(palette.size() + 1);
        std::vector<bool> used(mapping.size(), false);
        used[0] = true;
        const auto toothCount = pending.size();
        for (const auto& tooth : pending)
        {
            used.at(tooth.label) = true;
        }
        for (const auto& item : current)
        {
            if (!item.isTooth && !item.pulpForTooth)
            {
                mapping.at(item.label).preserveCurrent = true;
                used[item.label] = true;
                pending.push_back(item);
            }
        }

        // Keep the normal ToothSeg colors wherever possible. EncodeColor also handles
        // duplicate palette entries, so a palette index alone is not a unique ID.
        auto color = palette.rbegin();
        for (std::size_t i = 0; i < toothCount; ++i)
        {
            auto& tooth = pending[i];
            auto& entry = mapping.at(tooth.label);
            if (entry.preserveCurrent)
            {
                while (color != palette.rend() && used.at(LabelMetaData::EncodeColor(*color)))
                {
                    ++color;
                }
                if (color == palette.rend())
                {
                    throw std::runtime_error("Not enough free label colors for ToothSeg");
                }
                tooth.color = *color++;
                tooth.label = LabelMetaData::EncodeColor(tooth.color);
                used[tooth.label] = true;
            }
            entry.toothId = tooth.label;
        }
        return mapping;
    }
}

void MergeToothSeg(
    const SegmentationMask::RLE3Type& current,
    const std::vector<LabelMetaData>& currentLabels,
    SegmentationMask::RLE3Type& pending,
    std::vector<LabelMetaData>& pendingLabels
)
{
    const auto region = current.GetBufferedRegion();
    if (region != pending.GetBufferedRegion() || region != current.GetLargestPossibleRegion() ||
        region != pending.GetLargestPossibleRegion() ||
        current.GetSpacing() != pending.GetSpacing() ||
        current.GetOrigin() != pending.GetOrigin() ||
        current.GetDirection() != pending.GetDirection())
    {
        throw std::runtime_error("ToothSeg and current mask geometry differ");
    }

    // Intersect runs along X. Background and old teeth take the new prediction, including
    // zero where an old tooth disappeared. Other labels always keep their voxels.
    const auto mapping = MergeLabels(currentLabels, pendingLabels);
    const auto source = current.GetBuffer();
    auto target = pending.GetBuffer();
    itk::ImageRegionConstIterator<SegmentationMask::Buffer2D> it(
        source, source->GetBufferedRegion()
    );
    SegmentationMask::RLLine merged;
    bool hasTeeth = false;
    for (it.GoToBegin(); it.IsAtEnd() == false; ++it)
    {
        const auto& original = it.Value();
        auto& prediction = target->GetPixel(it.GetIndex());
        merged.clear();
        auto next = prediction.begin();
        for (const auto& [length, label] : original)
        {
            const bool preserve = mapping.at(label).preserveCurrent;
            auto left = length;
            while (left > 0)
            {
                if (next == prediction.end() || next->first == 0)
                {
                    throw std::runtime_error("Invalid ToothSeg mask row");
                }
                const auto count = std::min(left, next->first);
                const auto value = preserve ? label : mapping.at(next->second).toothId;
                hasTeeth = hasTeeth || (!preserve && value != 0);
                if (merged.empty() == false && merged.back().second == value)
                {
                    merged.back().first += count;
                }
                else
                {
                    merged.emplace_back(count, value);
                }
                left -= count;
                next->first -= count;
                if (next->first == 0)
                {
                    ++next;
                }
            }
        }
        if (next != prediction.end())
        {
            throw std::runtime_error("Mask row lengths differ");
        }
        prediction.swap(merged);
    }
    if (hasTeeth == false)
    {
        throw std::runtime_error("No tooth voxels outside the preserved labels. Mask unchanged.");
    }
    pending.Modified();
}
