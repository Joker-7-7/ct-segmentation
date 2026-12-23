#pragma once
#include "SegmentationMask.hpp"
#include "LabelMeshBuilder.hpp"
#include "LabelMetadataStore.hpp"
#include <vtkRenderer.h>
#include <vtkActor.h>
#include <vtkSmartPointer.h>
#include <map>
#include <set>

// Owns scene actors. All methods run on the render thread.
class LabelRegistry
{
public:
    void RenderMask(
        SegmentationMask& storage,
        const LabelMetadataStore& metadata,
        std::map<unsigned short, SegmentationMask>& pulpLayers
    );
    void ClearSurfaces();
    void RemoveLabel(unsigned short label);
    void UpdateLabelAppearance(const LabelMetadataStore& metadata);
    vtkSmartPointer<vtkRenderer> sceneRenderer;
    using Actors = std::map<LabelMeshBuilder::Tile, vtkSmartPointer<vtkActor>>;
    std::map<unsigned short, Actors> labelActors;
    std::set<unsigned short> renderedLabels;
};
