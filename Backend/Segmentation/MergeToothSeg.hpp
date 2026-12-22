#pragma once

#include "LabelMetaData.hpp"
#include "SegmentationMask.hpp"

// The caller owns the pending result and keeps the source mask stable during the merge.
// On failure discard the pending mask and labels. The source remains unchanged.
void MergeToothSeg(
    const SegmentationMask::RLE3Type& current,
    const std::vector<LabelMetaData>& currentLabels,
    SegmentationMask::RLE3Type& pending,
    std::vector<LabelMetaData>& pendingLabels
);
