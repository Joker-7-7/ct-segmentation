#include "LabelRegistry.hpp"
#include "LabelMeshBuilder.hpp"

#include <vtkCellPicker.h>
#include <vtkCollectionRange.h>
#include <vtkNew.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderWindow.h>
#include <vtkRendererCollection.h>
#include <vtkShaderProperty.h>
#include <vtkUniforms.h>

#include <algorithm>

namespace
{
    // Keep the tooth translucent over visible canals, with an opaque selection rim.
    constexpr auto labelLighting = R"glsl(//VTK::Light::Impl
        if (labelSelected != 0)
        {
            vec3 viewDir = cameraParallel != 0 ? vec3(0.0, 0.0, 1.0) : normalize(-vertexVC.xyz);
            float facing = abs(dot(normalVCVSOutput, viewDir));
            float rim = 1.0 - smoothstep(0.35, 0.70, facing);
            vec3 lit = mix(gl_FragData[0].rgb, vec3(1.0), 0.16);
            gl_FragData[0] = mix(vec4(lit, gl_FragData[0].a), vec4(1.0, 0.96, 0.05, 1.0), rim);
        }
    )glsl";
}

void LabelRegistry::RenderMask(
    SegmentationMask& storage,
    const LabelMetadataStore& metadata,
    std::map<unsigned short, SegmentationMask>& pulpLayers
)
{
    const auto& mask = storage.mask;
    auto& dirtyLabels = storage.dirtyLabels;
    const auto& labels = metadata.labels;
    if (mask == nullptr || sceneRenderer == nullptr)
    {
        return;
    }
    const bool firstSurface = labelActors.empty();
    std::set<unsigned short> requested = dirtyLabels;
    for (const auto& [id, layer] : pulpLayers)
    {
        if (!layer.dirtyLabels.empty())
        {
            requested.insert(id);
        }
    }
    for (const auto& label : labels)
    {
        if (renderedLabels.count(label.label) == 0)
        {
            requested.insert(label.label);
        }
    }
    if (requested.empty())
    {
        UpdateLabelAppearance(metadata);
        return;
    }

    std::set<unsigned short> buildLabels;
    std::set<unsigned short> teeth;
    std::set<unsigned short> tiledLabels;
    for (const auto& label : labels)
    {
        if (requested.count(label.label) && !label.pulpForTooth)
        {
            buildLabels.insert(label.label);
            const auto existing = labelActors.find(label.label);
            if (existing != labelActors.end() && !existing->second.count(LabelMeshBuilder::Whole))
            {
                tiledLabels.insert(label.label);
            }
            if (label.isTooth)
            {
                teeth.insert(label.label);
            }
        }
    }
    auto meshes = LabelMeshBuilder::Build(storage, buildLabels, teeth, false, tiledLabels);
    // Erasing the last smooth piece may leave isolated voxels elsewhere. Only a full
    // contour can decide whether to switch the entire label to the discrete fallback.
    for (const auto label : tiledLabels)
    {
        const auto update = meshes.find(label);
        if (update == meshes.end() || !update->second.pieces.empty() ||
            update->second.replacedTiles.Empty())
        {
            continue;
        }
        const auto& current = labelActors.at(label);
        if (std::all_of(current.begin(), current.end(), [&](const auto& piece) {
                return update->second.Replaces(piece.first);
            }))
        {
            meshes.erase(update);
            meshes.merge(LabelMeshBuilder::Build(storage, { label }, teeth));
        }
    }
    for (const auto& [id, layer] : pulpLayers)
    {
        if (requested.count(id))
        {
            meshes.merge(LabelMeshBuilder::Build(layer, { id }, {}, true));
        }
    }
    std::map<unsigned short, Actors> rebuilt;
    for (const auto& [label, update] : meshes)
    {
        for (const auto& [tile, piece] : update.pieces)
        {
            auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
            mapper->SetInputData(piece);
            mapper->ScalarVisibilityOff();
            auto actor = vtkSmartPointer<vtkActor>::New();
            actor->SetMapper(mapper);
            actor->GetProperty()->SetInterpolationToPhong();
            actor->GetShaderProperty()->AddFragmentShaderReplacement(
                "//VTK::Light::Impl", true, labelLighting, false
            );
            rebuilt[label].emplace(tile, actor);
        }
    }
    for (const auto label : requested)
    {
        auto& current = labelActors[label];
        const auto update = meshes.find(label);
        for (auto it = current.begin(); it != current.end();)
        {
            if (update == meshes.end() || update->second.Replaces(it->first))
            {
                sceneRenderer->RemoveActor(it->second);
                it = current.erase(it);
            }
            else
            {
                ++it;
            }
        }
        const auto next = rebuilt.find(label);
        if (next != rebuilt.end())
        {
            for (const auto& [tile, actor] : next->second)
            {
                sceneRenderer->AddActor(actor);
            }
            current.merge(next->second);
        }
        if (current.empty())
        {
            labelActors.erase(label);
        }
    }
    for (const auto& label : labels)
    {
        if (requested.count(label.label))
        {
            renderedLabels.insert(label.label);
        }
    }
    dirtyLabels.clear();
    storage.dirtyBounds = {};
    for (auto& entry : pulpLayers)
    {
        entry.second.dirtyLabels.clear();
        entry.second.dirtyBounds = {};
    }
    UpdateLabelAppearance(metadata);
    if (firstSurface && labelActors.empty() == false)
    {
        sceneRenderer->ResetCamera();
    }
}

void LabelRegistry::ClearSurfaces()
{
    if (sceneRenderer)
    {
        for (const auto& entry : labelActors)
        {
            for (const auto& [tile, actor] : entry.second)
            {
                sceneRenderer->RemoveActor(actor);
            }
        }
    }
    labelActors.clear();
    renderedLabels.clear();
}

void LabelRegistry::UpdateLabelAppearance(const LabelMetadataStore& metadata)
{
    std::set<int> visiblePulp;
    for (const auto& item : metadata.labels)
    {
        if (item.pulpForTooth && item.isVisible && labelActors.count(item.label))
        {
            visiblePulp.insert(item.pulpForTooth);
        }
    }
    for (const auto& item : metadata.labels)
    {
        const auto actor = labelActors.find(item.label);
        if (actor != labelActors.end() && item.toothClass)
        {
            for (const auto& [tile, piece] : actor->second)
            {
                piece->GetProperty()->SetOpacity(visiblePulp.count(item.toothClass) ? 0.2 : 1.0);
            }
        }
    }
    for (const auto& entry : labelActors)
    {
        const auto color = metadata.ColorFor(entry.first);
        for (const auto& [tile, actor] : entry.second)
        {
            actor->SetVisibility(color.a != 0);
            actor->GetProperty()->SetColor(color.r / 255.0, color.g / 255.0, color.b / 255.0);
            auto* uniforms = actor->GetShaderProperty()->GetFragmentCustomUniforms();
            uniforms->SetUniformi(
                "labelSelected", color.a != 0 && entry.first == metadata.activeLabel
            );
        }
    }
}

unsigned short LabelRegistry::PickLabel(double u, double v) const
{
    auto* window = sceneRenderer ? sceneRenderer->GetRenderWindow() : nullptr;
    if (!window || labelActors.empty() || !(u >= 0 && u < 1 && v >= 0 && v < 1))
    {
        return 0;
    }

    // VTK uses physical pixels and a bottom-left origin.
    const auto* size = window->GetSize();
    if (size[0] <= 0 || size[1] <= 0)
    {
        return 0;
    }
    const int x = static_cast<int>(u * size[0]);
    const int y = size[1] - 1 - static_cast<int>(v * size[1]);
    // The camera orientation widget handles clicks in its own viewport.
    for (auto* layer : vtk::Range(window->GetRenderers()))
    {
        if (layer->GetLayer() > sceneRenderer->GetLayer() && layer->GetDraw() &&
            layer->IsInViewport(x, y))
        {
            return 0;
        }
    }

    // A brush edit can replace individual tiles. Use only the current actors for this click.
    vtkNew<vtkCellPicker> picker;
    picker->PickFromListOn();
    for (const auto& [label, pieces] : labelActors)
    {
        for (const auto& [tile, actor] : pieces)
        {
            if (actor->GetVisibility())
            {
                picker->AddPickList(actor);
            }
        }
    }
    if (!picker->Pick(x, y, 0, sceneRenderer))
    {
        return 0;
    }
    const auto* hit = picker->GetActor();
    for (const auto& [label, pieces] : labelActors)
    {
        for (const auto& [tile, actor] : pieces)
        {
            if (actor.GetPointer() == hit)
            {
                return label;
            }
        }
    }
    return 0;
}

void LabelRegistry::RemoveLabel(unsigned short label)
{
    const auto it = labelActors.find(label);
    if (it != labelActors.end())
    {
        if (sceneRenderer)
        {
            for (const auto& [tile, actor] : it->second)
            {
                sceneRenderer->RemoveActor(actor);
            }
        }
        labelActors.erase(it);
    }
    renderedLabels.erase(label);
}
