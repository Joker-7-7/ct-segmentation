#include "ManualSegmentationManager.hpp"

ManualSegmentationManager::ManualSegmentationManager(std::size_t historyBytes) :
    history(*this, historyBytes)
{
}

void ManualSegmentationManager::TransformFromProjectionTo3D(
    const int projectionIJK[3], int* ijk3D, ManualSegmentationManager::ProjectionType projectionType
)
{
    if (projectionType == ManualSegmentationManager::ProjectionType::Sagittal)
    {
        ijk3D[0] = projectionIJK[2];
        ijk3D[1] = projectionIJK[0];
        ijk3D[2] = projectionIJK[1];
    }
    else if (projectionType == ManualSegmentationManager::ProjectionType::Coronal)
    {
        ijk3D[0] = projectionIJK[0];
        ijk3D[1] = projectionIJK[2];
        ijk3D[2] = projectionIJK[1];
    }
    else
    {
        ijk3D[0] = projectionIJK[0];
        ijk3D[1] = projectionIJK[1];
        ijk3D[2] = projectionIJK[2];
    }
}

void ManualSegmentationManager::CreateEmptyMask(SegmentationMask::VTK2ITKFilterType::Pointer reader)
{
    history.Reset();
    ClearSurfaces();
    pulpLayers.clear();
    storage.CreateEmptyMask(reader);
}

void ManualSegmentationManager::ClearSurfaces()
{
    scene.ClearSurfaces();
    storage.dirtyLabels.clear();
    storage.dirtyBounds = {};
}

void ManualSegmentationManager::ClearToothSurfaces()
{
    for (const auto& item : metadata.labels)
    {
        if (item.isTooth || item.pulpForTooth)
        {
            scene.RemoveLabel(item.label);
            storage.dirtyLabels.erase(item.label);
        }
    }
}

void ManualSegmentationManager::RenderMask()
{
    scene.RenderMask(storage, metadata, pulpLayers);
}

void ManualSegmentationManager::UpdateLabelAppearance()
{
    scene.UpdateLabelAppearance(metadata);
}

ManualSegmentationManager::PulpLayers::node_type ManualSegmentationManager::RemoveLabel(
    unsigned short label, SegmentationMask::Changes* changes
)
{
    auto crop = pulpLayers.extract(label);
    if (crop.empty())
    {
        storage.RemoveLabel(label, changes);
    }
    scene.RemoveLabel(label);
    return crop;
}

SegmentationMask& ManualSegmentationManager::ActiveStorage()
{
    const auto layer = pulpLayers.find(metadata.activeLabel);
    return layer == pulpLayers.end() ? storage : layer->second;
}

ManualSegmentationManager::PixelData ManualSegmentationManager::ColorFor(unsigned short label) const
{
    return metadata.ColorFor(label);
}

bool ManualSegmentationManager::CanPaint() const
{
    return storage.mask && metadata.activeLabel != 0 && ColorFor(metadata.activeLabel).a != 0;
}

bool ManualSegmentationManager::IsPixelSet(int x, int y, int z, unsigned short expectedValue)
{
    return ActiveStorage().IsPixelSet(x, y, z, expectedValue);
}

bool ManualSegmentationManager::IsSegmentSet(
    int x1, int x2, int y, int z, unsigned short expectedValue
)
{
    return ActiveStorage().IsSegmentSet(x1, x2, y, z, expectedValue);
}

bool ManualSegmentationManager::PaintSegment(int y, int z, int x1, int x2, unsigned short value)
{
    return ActiveStorage().PaintSegment(y, z, x1, x2, value, history.StrokeChanges());
}

std::vector<std::pair<int, int>> ManualSegmentationManager::FindUncoveredIntervalsInLine(
    int x1, int x2, int y, int z, unsigned short expectedValue
)
{
    return ActiveStorage().FindUncoveredIntervalsInLine(x1, x2, y, z, expectedValue);
}

std::vector<std::pair<int, int>> ManualSegmentationManager::FindIntervalsWithValue(
    int x1, int x2, int y, int z, unsigned short targetValue
)
{
    return ActiveStorage().FindIntervalsWithValue(x1, x2, y, z, targetValue);
}
