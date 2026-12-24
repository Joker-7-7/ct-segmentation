#pragma once

#include "LabelMetadataStore.hpp"
#include "SegmentationMask.hpp"

#include <QByteArray>
#include <QString>

#include <map>
#include <vector>

namespace SegmentationProjectIO
{
    struct Project
    {
        LabelMetadataStore metadata;
        SegmentationMask::RLE3Type::Pointer mask;
        std::map<unsigned short, SegmentationMask> pulpLayers;

        // Throws if the crop is missing or misregistered with the main mask.
        const SegmentationMask::RLE3Type& CanalMask(unsigned short label) const;
    };

    // Take a detached snapshot on the render thread. No reader, actors or shared RLE rows.
    [[nodiscard]] Project Snapshot(
        const LabelMetadataStore& metadata,
        const SegmentationMask& storage,
        const std::map<unsigned short, SegmentationMask>& layers
    );

    std::vector<int> BinaryLayer(unsigned short label);

    // Write to a staging file. Map label IDs to uint16 values (-1 rejects an unknown ID).
    // A crop is zero-padded to the supplied CT grid for standalone export.
    void WriteNiftiMask(
        const QString& path,
        const SegmentationMask::RLE3Type& grid,
        const SegmentationMask::RLE3Type& source,
        const std::vector<int>& values
    );

    // File operations run on a worker. Errors throw before replacing the destination.
    void Save(const QString& path, const QByteArray& seriesKey, const Project& project);
    [[nodiscard]] Project Load(
        const QString& path, const QByteArray& seriesKey, const SegmentationMask::ImageType3D& ct
    );
}
