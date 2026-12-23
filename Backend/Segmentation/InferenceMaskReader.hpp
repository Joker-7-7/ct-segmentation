#pragma once

#include "LabelMetaData.hpp"
#include "SegmentationMask.hpp"

#include <QString>

#include <bitset>
#include <vector>

// Class indices refer to the prediction file, before mapping them to palette IDs.
using PredictionClasses = std::bitset<33>;

// The caller keeps the CT geometry stable during the read. Invalid grids and classes throw.
// When provided, classes accumulates non-background indices for the combined inference stages.
[[nodiscard]] SegmentationMask::RLE3Type::Pointer ReadInferenceMask(
    const QString& file,
    const SegmentationMask::ImageType3D& source,
    const std::vector<LabelMetaData>& labels,
    PredictionClasses* classes = nullptr
);

// Binary crops retain their local indices. Their physical origin is snapped to the CT grid.
[[nodiscard]] SegmentationMask::RLE3Type::Pointer ReadPulpCrop(
    const QString& file, const SegmentationMask::ImageType3D& source
);

// Project volumes use palette IDs. Binary layers return to their original CT indices
// without reapplying prediction filtering to manual edits.
[[nodiscard]] SegmentationMask::RLE3Type::Pointer ReadProjectMask(
    const QString& file,
    const SegmentationMask::ImageType3D& source,
    const std::vector<LabelMetaData>& labels,
    unsigned short layer = 0
);
