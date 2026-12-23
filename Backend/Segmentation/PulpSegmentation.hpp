#pragma once
#include "LabelMetaData.hpp"
#include "SegmentationMask.hpp"
#include <map>
#include <vector>

// Detached CT crop with a zero-based grid for NIfTI exchange.
struct PulpInput
{
    SegmentationMask::ImageType3D::Pointer image;
    LabelMetaData label;
};

PulpInput PreparePulpInput(
    const SegmentationMask::ImageType3D& ct,
    const SegmentationMask::RLE3Type& teeth,
    const std::vector<LabelMetaData>& labels,
    unsigned short selected
);

// Return a separate, cropped RLE layer indexed in the original CT grid.
SegmentationMask::RLE3Type::Pointer PlacePulpMask(
    const SegmentationMask::RLE3Type& teeth,
    const SegmentationMask::RLE3Type& prediction,
    unsigned short tooth,
    unsigned short pulp
);

// Prepare a single editable canal layer against a copy of the current labels. Keep edits
// to an existing label and reject a stale tooth or a reassigned palette ID.
[[nodiscard]] SegmentationMask PreparePulpLayer(
    const SegmentationMask::RLE3Type& teeth,
    const SegmentationMask::RLE3Type& prediction,
    const LabelMetaData& label,
    std::vector<LabelMetaData>& pendingLabels
);

// Binary crops keyed by ToothSeg class, before palette collisions have been resolved.
using PulpCrops = std::map<int, SegmentationMask::RLE3Type::Pointer>;
std::map<unsigned short, SegmentationMask> PreparePulpLayers(
    const SegmentationMask::RLE3Type& mergedTeeth,
    const PulpCrops& crops,
    std::vector<LabelMetaData>& pendingLabels
);
