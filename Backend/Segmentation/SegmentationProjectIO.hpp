#pragma once

#include "LabelMetadataStore.hpp"
#include "SegmentationMask.hpp"

#include <QByteArray>
#include <QString>

#include <map>

namespace SegmentationProjectIO
{
    struct Project
    {
        LabelMetadataStore metadata;
        SegmentationMask::RLE3Type::Pointer mask;
        std::map<unsigned short, SegmentationMask> pulpLayers;
    };

    // Take a detached snapshot on the render thread. No reader, actors or shared RLE rows.
    [[nodiscard]] Project Snapshot(
        const LabelMetadataStore& metadata,
        const SegmentationMask& storage,
        const std::map<unsigned short, SegmentationMask>& layers
    );

    // File operations run on a worker. Errors throw before replacing the destination.
    void Save(const QString& path, const QByteArray& seriesKey, const Project& project);
    [[nodiscard]] Project Load(
        const QString& path, const QByteArray& seriesKey, const SegmentationMask::ImageType3D& ct
    );
}
