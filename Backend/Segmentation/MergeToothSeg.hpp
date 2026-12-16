#pragma once

#include "LabelMetaData.hpp"
#include "SegmentationMask.hpp"

// Prepare the unpublished ToothSeg result on the render thread. On failure discard the
// pending mask and labels. The active segmentation is never modified here.
void MergeToothSeg(
    const SegmentationMask::RLE3Type& current,
    const std::vector<LabelMetaData>& currentLabels,
    SegmentationMask::RLE3Type& pending,
    std::vector<LabelMetaData>& pendingLabels
);
