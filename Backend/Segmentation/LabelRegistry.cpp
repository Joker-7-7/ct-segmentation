#include "LabelRegistry.hpp"
#include "LabelMeshBuilder.hpp"
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkShaderProperty.h>
#include <vtkUniforms.h>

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
        return;
    }

    std::set<unsigned short> buildLabels;
    std::set<unsigned short> teeth;
    for (const auto& label : labels)
    {
        if (requested.count(label.label) && !label.pulpForTooth)
        {
            buildLabels.insert(label.label);
            if (label.isTooth)
            {
                teeth.insert(label.label);
            }
        }
    }
    auto meshes = LabelMeshBuilder::Build(storage, buildLabels, teeth);
    for (const auto& [id, layer] : pulpLayers)
    {
        if (requested.count(id))
        {
            meshes.merge(LabelMeshBuilder::Build(layer, { id }, {}, true));
        }
    }
    std::map<unsigned short, vtkSmartPointer<vtkActor>> rebuilt;
    for (const auto& entry : meshes)
    {
        auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
        mapper->SetInputData(entry.second);
        mapper->ScalarVisibilityOff();
        auto actor = vtkSmartPointer<vtkActor>::New();
        actor->SetMapper(mapper);
        actor->GetProperty()->SetInterpolationToPhong();
        actor->GetShaderProperty()->AddFragmentShaderReplacement(
            "//VTK::Light::Impl", true, labelLighting, false
        );
        rebuilt.emplace(entry.first, actor);
    }
    for (const auto label : requested)
    {
        const auto old = labelActors.find(label);
        if (old != labelActors.end())
        {
            sceneRenderer->RemoveActor(old->second);
            labelActors.erase(old);
        }
        const auto next = rebuilt.find(label);
        if (next != rebuilt.end())
        {
            sceneRenderer->AddActor(next->second);
            labelActors.emplace(label, next->second);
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
    for (auto& entry : pulpLayers)
    {
        entry.second.dirtyLabels.clear();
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
            sceneRenderer->RemoveActor(entry.second);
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
            actor->second->GetProperty()->SetOpacity(
                visiblePulp.count(item.toothClass) ? 0.2 : 1.0
            );
        }
    }
    for (const auto& entry : labelActors)
    {
        const auto color = metadata.ColorFor(entry.first);
        entry.second->SetVisibility(color.a != 0);
        entry.second->GetProperty()->SetColor(color.r / 255.0, color.g / 255.0, color.b / 255.0);
        auto* uniforms = entry.second->GetShaderProperty()->GetFragmentCustomUniforms();
        uniforms->SetUniformi("labelSelected", color.a != 0 && entry.first == metadata.activeLabel);
    }
}

void LabelRegistry::RemoveLabel(unsigned short label)
{
    const auto it = labelActors.find(label);
    if (it != labelActors.end())
    {
        if (sceneRenderer)
        {
            sceneRenderer->RemoveActor(it->second);
        }
        labelActors.erase(it);
    }
    renderedLabels.erase(label);
}
